// (SMRPG) The setup window: a double click on Linux, with the game not set up yet, opens this instead of a message
// about an installer (runtime/main.c). It asks for the player's own extracted copy of the game (the folder with exefs
// and romfs), checks it in full, copies it into the data folder and builds the game code for this PC (prepare_run,
// runtime/prepare.h), then starts the game in this same process, in the window it already has. With a copy already in
// the data folder (a setup cancelled or cut short, or a new version of the program, whose game code is built again) it
// goes on from that copy at once.
// No console and no terminal: a window, a folder button (or the path typed in, or the folder dropped on the window), a
// bar with the step and the minutes gone by, a Cancel, and the reason in the player's words when something fails.
// Controllers: the d-pad (or the left stick) moves and the confirm button presses, by runtime/ui/pad_nav.h. The folder
// window is SDL's (the desktop's own file chooser: xdg-desktop-portal or zenity); a desktop with neither gets a line
// saying so, and the path can still be typed in.
// When the game is ready, a button adds it to the desktop's applications menu (the player's own menu, nothing
// system-wide), and setup_linux_menu_refresh keeps that entry on the AppImage the game was last started from.
// Linux only (its window and its Dear ImGui drawing are the Vulkan ones of the game, runtime/nvn/vulkan): Windows sets
// the game up with the installer.
#if defined(__linux__)
#include <SDL3/SDL.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "log_redact.h"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_vulkan.h"
#include "pad_nav.h"

extern "C" {
#include "../app_name.h"
#include "paths.h"
#include "platform.h"
#include "prepare.h"
#include "tr.h"
// runtime/nvn/vulkan (device.c, imgui_glue.cpp): the window, and one frame of Dear ImGui in it
bool vk_frame_begin(const float clear[4]);
void vk_frame_end(const char *shot_path);
void *vk_frame_cmd(void);
bool vk_imgui_backend_init(void);
void vk_imgui_backend_shutdown(void);
void ui_window_init(void);
SDL_Window *ui_window(void);
void menu_apply_window_mode_now(void *win);  // (runtime/ui/menu.mm: the game's own window, as it was before this)
}

// The window's own size, in points (before the desktop's scale): what the layout below is written for
#define SETUP_W 720
#define SETUP_H 420
#define BUILD_FROM 0.299f  // (prepare_run's fraction once the copy is in place and the build starts: 0.30)
#define COUNTDOWN 10  // (seconds on the "ready" page before the game starts on its own, unless the player does something)

// ------------------------------------------------------------------ the setup, on its own thread
enum Page { CHOOSE, WORKING, READY, FAILED, CANCELLED };

static std::mutex g_lock;      // the setup thread's numbers, and this thread's drawing of them
static float g_frac;           // how far the setup is (0..1)
static std::string g_step;     // what it is doing, in prepare_run's words
static std::string g_why;      // a failure's reason
static int g_result = -1;      // prepare_run's return code: -1 while it runs
static bool g_running;         // a setup is under way
static volatile int g_cancel;  // what prepare_run polls (the Cancel button, the window's close)
static double g_t0;            // when the setup started (the "N min M s" line)
static std::string g_folder;   // the folder it ran on ("": the copy kept in the data folder): Try again and Go on

static double now_s(void) { return plat_now_ns() / 1e9; }

static void on_progress(void *, double f, const char *text, int) {
    std::lock_guard<std::mutex> l(g_lock);
    g_frac = (float)f;
    g_step = text;
}

static void *setup_thread(void *arg) {
    std::string *folder = (std::string *)arg;
    PrepareCb cb = {on_progress, 1};
    char why[1024] = "";
    int r = prepare_run(folder->empty() ? NULL : folder->c_str(), &cb, NULL, &g_cancel, why, sizeof why);
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_result = r;
        g_why = why;
        g_running = false;
    }
    delete folder;
    return NULL;
}

static void start_setup(const std::string &folder) {
    std::lock_guard<std::mutex> l(g_lock);
    g_frac = 0, g_step.clear(), g_why.clear();
    g_result = -1, g_running = true, g_cancel = 0;
    g_folder = folder;
    g_t0 = now_s();
    rt_logf("[setup] setting up from %s\n", folder.empty() ? "the copy kept in the data folder" : folder.c_str());
    pthread_t th;
    std::string *arg = new std::string(folder);
    if (pthread_create(&th, NULL, setup_thread, arg) == 0) {
        pthread_detach(th);
        return;
    }
    delete arg;
    g_running = false, g_result = 1, g_why = tr("The setup could not start.");
}

// ------------------------------------------------------------------ the folder the player gives
// In the folder window (SDL calls back on any thread), typed in, or dropped on the window: the setup starts on it
static std::mutex g_pick_lock;
static std::string g_picked;
static std::string g_pick_error;  // (no folder window on this desktop)
static bool g_pick_open;           // a folder window is up: "Choose folder..." waits for it (one at a time)
static char g_path[PATH_MAX];      // (the field: the folder's path, typed or pasted)

static int hex_digit(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// A folder as the player gave it: the blanks and quotes around it gone (a path copied from a file manager or a
// terminal), a file:// address decoded, ~ for the home folder, and a relative path taken from the home folder (the
// working directory is the data folder by now)
static std::string clean_path(std::string p) {
    auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!p.empty() && blank(p.back())) p.pop_back();
    size_t i = 0;
    while (i < p.size() && blank(p[i])) i++;
    p.erase(0, i);
    if (p.size() >= 2 && (p[0] == '"' || p[0] == '\'') && p.back() == p[0]) p = p.substr(1, p.size() - 2);
    if (!p.compare(0, 7, "file://")) {  // (file:///path or file://host/path: the host is this PC)
        size_t k = p.find('/', 7);
        std::string d;
        for (k = k == std::string::npos ? p.size() : k; k < p.size(); k++) {
            int hi, lo;
            if (p[k] == '%' && k + 2 < p.size() && (hi = hex_digit(p[k + 1])) >= 0 && (lo = hex_digit(p[k + 2])) >= 0)
                d += (char)(hi * 16 + lo), k += 2;
            else
                d += p[k];
        }
        p = d;
    }
    const char *home = getenv("HOME");
    if (home && *home && !p.empty()) {
        if (p == "~") p = home;
        else if (!p.compare(0, 2, "~/")) p = std::string(home) + p.substr(1);
        else if (p[0] != '/') p = std::string(home) + "/" + p;
    }
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

static void pick(const std::string &folder) {
    std::string p = clean_path(folder);
    if (p.empty()) return;
    std::lock_guard<std::mutex> l(g_pick_lock);
    g_picked = p, g_pick_error.clear();
}

static void SDLCALL on_pick(void *, const char *const *files, int) {
    {
        std::lock_guard<std::mutex> l(g_pick_lock);
        g_pick_open = false;
    }
    if (!files) {  // (no folder window at all: neither xdg-desktop-portal nor zenity on this desktop)
        rt_logf("[setup] no folder window: %s\n", SDL_GetError());
        std::lock_guard<std::mutex> l(g_pick_lock);
        g_pick_error = tr("A folder window couldn't be opened: your desktop needs its file chooser "
                          "(xdg-desktop-portal) or zenity for that. Type the folder's path instead.");
        return;
    }
    if (files[0]) pick(files[0]);  // (none: the player cancelled it)
}

// ------------------------------------------------------------------ the applications menu
// The player's own menu entry, and only when they ask for it: <XDG_DATA_HOME or ~/.local/share>/applications/
// smrpg-recomp.desktop runs the AppImage (or the folder's AppRun) this was started from, and the icon goes where the
// menu looks for it. Nothing is installed system-wide. The entry carries ENTRY_MARK, so the program knows it is its own.
#define ENTRY_MARK "X-SMRPG-Recomp-Entry=1"

static bool mkdir_p(const std::string &dir) {  // (each of its folders; true when all are there)
    for (size_t i = 1; i <= dir.size(); i++)
        if (i == dir.size() || dir[i] == '/') {
            std::string part = dir.substr(0, i);
            if (mkdir(part.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
    return true;
}

// What the menu's entry runs: the AppImage this is, or else the AppRun of the folder this program is in (the
// tarball's: <folder>/usr/bin/smrpg-recomp), which is the same program. "" for anything else (a build of the sources):
// no entry then.
// The AppImage's runtime sets APPIMAGE and APPDIR for what it starts, and what that starts inherits them: the tarball
// started from a terminal or a launcher that is an AppImage itself sees that one's. So APPIMAGE is this program's only
// when this program runs from inside APPDIR. Inside it with no AppImage file to be found (the AppImage moved while the
// game code was built), "": an entry for the AppImage's temporary folder would start nothing once the game is closed.
static std::string app_entry(void) {
    char exe[PATH_MAX], dir[PATH_MAX];
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (k <= 0) return std::string();
    exe[k] = 0;
    const char *d = getenv("APPDIR");
    if (d && *d && realpath(d, dir)) {
        size_t n = strlen(dir);
        if (n > 1 && !strncmp(exe, dir, n) && exe[n] == '/') {
            const char *a = getenv("APPIMAGE");
            return a && *a == '/' && access(a, X_OK) == 0 ? std::string(a) : std::string();
        }
    }
    std::string app = exe;
    for (int i = 0; i < 3; i++) {  // <folder>/usr/bin/smrpg-recomp -> <folder>
        size_t s = app.rfind('/');
        if (s == std::string::npos || s == 0) return std::string();
        app.erase(s);
    }
    std::string run = app + "/AppRun";
    return access(run.c_str(), X_OK) == 0 ? run : std::string();
}

// The Exec key's value for a program's path, as the desktop entry specification has it: in double quotes, where " ` $
// and \ take a backslash - written twice, since the file's own escapes are read first (the spec's "\\\\" for a
// backslash) - and % doubled (a field code otherwise)
static std::string desktop_exec(const std::string &path) {
    std::string q = "\"";
    for (char c : path) {
        if (c == '"' || c == '`' || c == '$') q += "\\\\";
        else if (c == '\\') q += "\\\\\\";
        else if (c == '%') q += '%';
        q += c;
    }
    return q + "\"";
}

// A string key's value (TryExec, Path): only the backslash is escaped
static std::string desktop_string(const std::string &s) {
    std::string t;
    for (char c : s) t += c == '\\' ? std::string("\\\\") : std::string(1, c);
    return t;
}

static std::string dir_of(const std::string &path) {
    size_t s = path.rfind('/');
    return s == std::string::npos ? std::string() : s == 0 ? std::string("/") : path.substr(0, s);
}

static std::string menu_data_dir(void) {
    const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (xdg && *xdg == '/') return xdg;
    return home && *home ? std::string(home) + "/.local/share" : std::string();
}

static std::string menu_entry_text(const std::string &run) {
    std::string t = "[Desktop Entry]\n"
                    "Type=Application\n"
                    "Version=1.0\n"
                    "Name=" APP_NAME "\n"
                    "Comment=Super Mario RPG (Nintendo Switch) recompiled for PC (bring your own copy of the game)\n";
    t += "Exec=" + desktop_exec(run) + "\n";
    t += "TryExec=" + desktop_string(run) + "\n";  // (the menu hides the entry if the file goes)
    // started in the program's own folder, as a double click on it in the file manager: without Path the menu starts
    // it in the home folder
    t += "Path=" + desktop_string(dir_of(run)) + "\n";
    t += "Icon=smrpg-recomp\n"
         "Terminal=false\n"
         "Categories=Game;\n"
         "StartupWMClass=smrpg-recomp\n" ENTRY_MARK "\n";
    return t;
}

static bool copy_bytes(const std::string &from, const std::string &to) {
    std::string tmp = to + ".part";
    FILE *in = fopen(from.c_str(), "rb"), *out = in ? fopen(tmp.c_str(), "wb") : NULL;
    bool ok = in && out;
    static char buf[1 << 16];
    while (ok) {
        size_t n = fread(buf, 1, sizeof buf, in);
        if (!n) { ok = !ferror(in); break; }
        if (fwrite(buf, 1, n, out) != n) ok = false;
    }
    if (in) fclose(in);
    if (out && fclose(out) != 0) ok = false;
    if (ok && rename(tmp.c_str(), to.c_str()) != 0) ok = false;
    if (!ok) {
        int e = errno;  // (the failure's, for the message: not remove's)
        remove(tmp.c_str());
        errno = e;
    }
    return ok;
}

static bool write_file(const std::string &path, const std::string &text) {
    std::string tmp = path + ".part";
    FILE *f = fopen(tmp.c_str(), "wb");
    bool ok = f && fwrite(text.data(), 1, text.size(), f) == text.size();
    if (f && fclose(f) != 0) ok = false;
    if (ok && rename(tmp.c_str(), path.c_str()) != 0) ok = false;
    if (!ok) {
        int e = errno;  // (the failure's, for the message: not remove's)
        remove(tmp.c_str());
        errno = e;
    }
    return ok;
}

// The entry and its icon (512x512, the program's own icon.png). false: why says what went wrong, in the player's words
static bool menu_write(const std::string &run, std::string &why) {
    std::string data = menu_data_dir();
    if (data.empty()) return why = tr("Your home folder is not known (HOME is not set)."), false;
    if (run.empty() || run.find_first_of("\n\r") != std::string::npos)
        return why = tr("It can't be told which program the menu's shortcut should start."), false;
    // (GNOME's menu looks for the program before it reads the %% the entry has for a %, and hides the entry)
    if (run.find('%') != std::string::npos)
        return why = tr("The menu's shortcut can't start the game from a folder with a percent sign in its name: move "
                        "the game to another folder, start it from there and try again."), false;
    std::string apps = data + "/applications", icons = data + "/icons/hicolor/512x512/apps";
    char b[512];
    if (!mkdir_p(apps) || !mkdir_p(icons)) {
        snprintf(b, sizeof b, tr("The applications menu's folders could not be made (%s)."), strerror(errno));
        return why = b, false;
    }
    char icon[1100];
    if (!rt_resource("icon.png", "docs/icon/icon_512.png", icon, sizeof icon) ||
        !copy_bytes(icon, icons + "/smrpg-recomp.png"))
        return why = tr("The program's icon could not be put in the applications menu."), false;
    // GTK's icon theme (GNOME's menu) lists the icon folders again only when the theme's own folder changes: a new
    // file in a 512x512/apps it has already listed (another program's icon) would not show until the next login
    utimensat(AT_FDCWD, (data + "/icons/hicolor").c_str(), NULL, 0);
    if (!write_file(apps + "/smrpg-recomp.desktop", menu_entry_text(run))) {
        snprintf(b, sizeof b, tr("The shortcut could not be written (%s)."), strerror(errno));
        return why = b, false;
    }
    rt_logf("[setup] the applications menu's entry: %s/smrpg-recomp.desktop, starting %s\n", apps.c_str(),
            run.c_str());
    return true;
}

// The line of key in the entry's [Desktop Entry] group: where it starts and ends, and its value (a string's escapes
// read: \s \n \t \r \\). false when the group has no such key.
static bool entry_key(const std::string &text, const char *key, size_t *from, size_t *to, std::string *value) {
    size_t at = 0, kn = strlen(key);
    bool in_group = false;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string l = text.substr(at, end - at);
        if (!l.empty() && l[0] == '[') {
            if (in_group) return false;  // (the next group: a desktop action of its own)
            in_group = !l.compare(0, 15, "[Desktop Entry]");
        } else if (in_group && !l.compare(0, kn, key)) {
            size_t i = kn;
            while (i < l.size() && l[i] == ' ') i++;
            if (i < l.size() && l[i] == '=') {
                for (i++; i < l.size() && l[i] == ' ';) i++;
                value->clear();
                for (; i < l.size(); i++) {
                    if (l[i] != '\\' || i + 1 == l.size()) { *value += l[i]; continue; }
                    char c = l[++i];
                    *value += c == 's' ? ' ' : c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
                }
                *from = at, *to = end;
                return true;
            }
        }
        at = end + 1;
    }
    return false;
}

// (each start on Linux, runtime/main.c) An entry this program wrote (ENTRY_MARK) follows the AppImage it was last
// started from: a new version downloaded next to the old one, or the AppImage moved. Only the program's path changes
// (TryExec, the program in Exec, and Path while it is the program's folder): what the player changed in the entry with
// their menu editor stays (its name or icon, a launch option in Exec, the entry hidden...). Nothing when there is no
// entry, when someone else wrote it, or when it already starts this one. Not for a test run, a build of the sources or
// another data folder (LARECOMP_DATA_ROOT, LARECOMP_DATA_HOME): the player's own menu would start those.
extern "C" void setup_linux_menu_refresh(void) {
    if (rt_dev_mode() || getenv("LARECOMP_DATA_ROOT") || getenv("LARECOMP_DATA_HOME") || getenv("LARECOMP_SETUP_PICK") ||
        getenv("LARECOMP_SETUP_SHOT"))
        return;
    std::string data = menu_data_dir();
    if (data.empty()) return;
    std::string path = data + "/applications/smrpg-recomp.desktop";
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return;
    std::string had;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && had.size() < 65536) had.append(buf, n);
    fclose(f);
    if (had.find(ENTRY_MARK) == std::string::npos) return;
    std::string run = app_entry();
    if (run.empty() || run.find_first_of("\n\r%") != std::string::npos) return;
    size_t a, b;
    std::string was, v;
    std::string text = had;
    if (entry_key(text, "TryExec", &a, &b, &was)) {
        if (was == run) return;  // (it starts this one)
        text.replace(a, b - a, "TryExec=" + desktop_string(run));
        if (entry_key(text, "Exec", &a, &b, &v)) {
            std::string line = text.substr(a, b - a), old = desktop_exec(was);
            size_t at = line.find(old);  // (the program, among whatever the player put around it)
            line = at != std::string::npos ? line.replace(at, old.size(), desktop_exec(run)) : "Exec=" + desktop_exec(run);
            text.replace(a, b - a, line);
        }
        if (entry_key(text, "Path", &a, &b, &v) && v == dir_of(was))
            text.replace(a, b - a, "Path=" + desktop_string(dir_of(run)));
    } else if (had.find(desktop_exec(run)) != std::string::npos) {
        return;  // (no TryExec any more, and its Exec starts this one)
    } else {
        text = menu_entry_text(run);
    }
    char icon[1100];
    std::string icon_to = data + "/icons/hicolor/512x512/apps/smrpg-recomp.png";
    if (access(icon_to.c_str(), F_OK) != 0 && rt_resource("icon.png", "docs/icon/icon_512.png", icon, sizeof icon) &&
        mkdir_p(dir_of(icon_to)) && copy_bytes(icon, icon_to))
        utimensat(AT_FDCWD, (data + "/icons/hicolor").c_str(), NULL, 0);
    if (write_file(path, text)) rt_logf("[setup] the applications menu's entry now starts %s\n", run.c_str());
    else rt_logf("[setup] the applications menu's entry couldn't follow this program (%s)\n", strerror(errno));
}

// ------------------------------------------------------------------ fonts, controllers
static ImFont *g_f_small, *g_f_body, *g_f_head, *g_f_title;
static bool g_focus_page;  // (the first button of a page gets the keyboard / controller focus)

static void add_fonts(void) {
    ImGuiIO &io = ImGui::GetIO();
    char own[1024] = "";
    std::string path = rt_resource("Baloo2-SemiBold.ttf", "third_party/fonts/Baloo2/Baloo2-SemiBold.ttf", own,
                                   sizeof own) ? own : "";
    const char *tries[] = {path.c_str(),
                           "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",  // (the one the program ships, and
                           "/usr/share/fonts/TTF/DejaVuSans.ttf",              // Ubuntu's and Arch's paths for it)
                           "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"};
    static const ImWchar ranges[] = {0x20, 0xFF, 0x2039, 0x203A, 0x2192, 0x2192, 0x2713, 0x2713, 0x25B8, 0x25B8, 0};
    // the small font shows paths too (the field, a failure's reason): Latin Extended from the font itself where it has
    // it, then Greek and Cyrillic from the DejaVu Sans the program ships, and Japanese from its BIZ UDPGothic
    static const ImWchar small_ranges[] = {0x20, 0xFF, 0x100, 0x24F, 0x2039, 0x203A, 0x2192, 0x2192, 0x2713, 0x2713,
                                           0x25B8, 0x25B8, 0};
    static const ImWchar more_ranges[] = {0x100, 0x24F, 0x370, 0x3FF, 0x400, 0x52F, 0};
    char dv[1024] = "", bz[1024] = "";
    std::string dejavu = rt_resource("DejaVuSans.ttf", "third_party/fonts/DejaVu/DejaVuSans.ttf", dv, sizeof dv) ? dv : "";
    std::string bizud = rt_resource("BIZUDPGothic-Regular.ttf", "third_party/fonts/BIZUDPGothic/BIZUDPGothic-Regular.ttf",
                                    bz, sizeof bz) ? bz : "";
    for (const char *p : tries) {  // (a name that isn't there: the font atlas asserts, so it is checked first)
        if (g_f_body || !p || !*p || access(p, R_OK) != 0) continue;
        bool b2 = p == path.c_str();  // (Baloo 2 runs small: its sizes are larger for the same look)
        g_f_small = io.Fonts->AddFontFromFileTTF(p, 30 * (b2 ? 1.7f : 1), NULL, small_ranges);
        if (!dejavu.empty() && dejavu != p && access(dejavu.c_str(), R_OK) == 0) {
            ImFontConfig merge;
            merge.MergeMode = true;  // (into g_f_small: the letters it hasn't got)
            // (35: DejaVu's letters as tall as Baloo 2's at its size here; 30 looks a size smaller next to them)
            io.Fonts->AddFontFromFileTTF(dejavu.c_str(), b2 ? 35 : 30, &merge, more_ranges);
        }
        if (!bizud.empty() && access(bizud.c_str(), R_OK) == 0) {
            ImFontConfig cjk;
            cjk.MergeMode = true;  // (a Japanese folder name: kana and the common kanji, some 3,500 letters)
            cjk.OversampleH = 1;   // (half the atlas they would take otherwise)
            io.Fonts->AddFontFromFileTTF(bizud.c_str(), 30, &cjk, io.Fonts->GetGlyphRangesJapanese());
        }
        g_f_body = io.Fonts->AddFontFromFileTTF(p, 40 * (b2 ? 1.8f : 1), NULL, ranges);
        g_f_head = io.Fonts->AddFontFromFileTTF(p, 56 * (b2 ? 1.85f : 1), NULL, ranges);
        g_f_title = io.Fonts->AddFontFromFileTTF(p, 76 * (b2 ? 1.9f : 1), NULL, ranges);
    }
    if (!g_f_body) g_f_small = g_f_body = g_f_head = g_f_title = io.Fonts->AddFontDefault();
    if (!g_f_small) g_f_small = g_f_body;
}

static void pad_open_all(void) {
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    for (int i = 0; ids && i < n; i++) SDL_OpenGamepad(ids[i]);
    SDL_free(ids);
}

// true when the event was a controller event (handled here)
static bool pad_event(const SDL_Event &e) {
    ImGuiIO &io = ImGui::GetIO();
    switch (e.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        SDL_OpenGamepad(e.gdevice.which);
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        ImGuiKey k = ui_pad_key(e.gbutton.which, e.gbutton.button, e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
        if (k != ImGuiKey_None) io.AddKeyEvent(k, e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        float v = e.gaxis.value / 32767.0f;
        // the left stick also works as the d-pad (Dear ImGui moves between items with the d-pad only): pressed past
        // half way, released under 0.3
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            static bool held[4];  // left, right, up, down
            bool x = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX;
            int neg = x ? 0 : 2, pos = neg + 1;
            const ImGuiKey keys[4] = {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadDpadUp,
                                      ImGuiKey_GamepadDpadDown};
            for (int i : {neg, pos}) {
                float m = i == neg ? -v : v;
                bool now = held[i] ? m > 0.3f : m > 0.5f;
                if (now != held[i]) held[i] = now, io.AddKeyEvent(keys[i], now);
            }
        }
        return true;
    }
    default: return false;
    }
}

// ------------------------------------------------------------------ the pages
enum Action { NONE, QUIT, CHOOSE_FOLDER, USE_PATH, OTHER_FOLDER, RETRY, CANCEL, PLAY, ADD_TO_MENU };

// A button w points wide, or wider when its label needs it (the Spanish ones are longer)
static float button_w(const char *label, float s, float w) {
    return fmaxf(w * s, ImGui::CalcTextSize(label, NULL, true).x + 2 * ImGui::GetStyle().FramePadding.x);
}
static bool fit_button(const char *label, float s, float w) {
    return ImGui::Button(label, ImVec2(button_w(label, s, w), 0));
}

// The same, where the controller and the keyboard start on the page (its first button)
static bool button(const char *label, float s, float w) {
    if (g_focus_page) ImGui::SetKeyboardFocusHere(), g_focus_page = false;
    return fit_button(label, s, w);
}

static void headline(const char *text) {
    ImGui::PushFont(g_f_head);
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
    ImGui::Spacing();
}

// Wrapped lines in the small font, in color when they are a warning
static void lines(const char *text, bool warning = false) {
    ImGui::PushFont(g_f_small);
    if (warning) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.62f, 0.5f, 1));
    ImGui::TextWrapped("%s", text);  // (at the window's right edge, less its padding)
    if (warning) ImGui::PopStyleColor();
    ImGui::PopFont();
}

// The page's buttons, on the window's last row
static void bottom(ImVec2 ds) {
    ImGui::SetCursorPosY(ds.y - ImGui::GetStyle().WindowPadding.y - ImGui::GetFrameHeight());
}

static Action page_choose(float s, ImVec2 ds) {
    Action a = NONE;
    headline(tr("Set up your copy of Super Mario RPG"));
    lines(tr("Choose the folder of your own extracted copy of the game: the one with exefs and romfs inside. Its files "
             "are copied here and the game code is built for this PC (from about 15 minutes on a fast PC to 80-90 "
             "minutes on a Steam Deck). The largest files go first, so the bar moves slowly at first and speeds up "
             "later. Your copy is not changed."));
    std::string err;
    {
        std::lock_guard<std::mutex> l(g_pick_lock);
        err = g_pick_error;
    }
    if (!err.empty()) ImGui::Spacing(), lines(err.c_str(), true);
    // the path typed in (a desktop without a folder window, a controller with the on-screen keyboard) or dropped
    ImGui::Spacing();
    ImGui::PushFont(g_f_small);
    const char *use = tr("Use this folder");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - button_w(use, s, 160) - 8 * s);
    if (ImGui::InputTextWithHint("##path", tr("or type its path here, or drop the folder on this window"), g_path,
                                 sizeof g_path, ImGuiInputTextFlags_EnterReturnsTrue))
        a = USE_PATH;
    ImGui::SameLine(0, 8 * s);
    if (fit_button(use, s, 160)) a = USE_PATH;
    ImGui::PopFont();
    bottom(ds);
    if (button(tr("Choose folder..."), s, 200)) a = CHOOSE_FOLDER;
    ImGui::SameLine();
    if (fit_button(tr("Quit"), s, 100)) a = QUIT;
    return a;
}

static Action page_working(float s, ImVec2 ds) {
    float f;
    std::string step;
    double t0;
    {
        std::lock_guard<std::mutex> l(g_lock);
        f = g_frac, step = g_step, t0 = g_t0;
    }
    // the headline names the part of the setup, the line under the bar what it is doing (prepare_run's words)
    headline(f < 0.01f ? tr("Checking your copy of the game")
             : f < 0.30f ? tr("Copying the game files") : tr("Building the game code for this PC"));
    char pct[8];
    snprintf(pct, sizeof pct, "%d%%", (int)(f * 100 + 0.5f));
    // (a bar as tall as a button, so its percentage fits in it, and a fill the white percentage can be read on)
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.22f, 0.56f, 0.46f, 1));
    ImGui::ProgressBar(f, ImVec2(-1, 0), pct);
    ImGui::PopStyleColor();
    ImGui::Spacing();
    long sec = (long)(now_s() - t0);
    char b[160];
    snprintf(b, sizeof b, tr("%ld min %ld s"), sec / 60, sec % 60);
    if (!step.empty()) lines(step.c_str());
    lines(b);
    ImGui::Spacing();
    lines(tr("The largest files go first, so the bar moves slowly at first and speeds up later. The game starts on "
             "its own when this is done. Cancelling keeps what is done so far."));
    bottom(ds);
    if (g_cancel) {
        ImGui::BeginDisabled();
        fit_button(tr("Cancelling..."), s, 160);
        ImGui::EndDisabled();
    } else if (button(tr("Cancel"), s, 160)) {
        return CANCEL;
    }
    return NONE;
}

static Action page_ready(float s, ImVec2 ds, int left, const std::string &menu_notice, bool menu_error,
                         bool menu_button) {
    Action a = NONE;
    headline(tr("The game is ready"));
    char b[96];
    snprintf(b, sizeof b, tr("Starting the game in %d s"), left);
    lines(left > 0 ? b : tr("Press Play to start the game."));
    if (!menu_notice.empty()) ImGui::Spacing(), lines(menu_notice.c_str(), menu_error);
    bottom(ds);
    if (button(tr("Play"), s, 150)) a = PLAY;
    if (menu_button) {
        ImGui::SameLine();
        if (fit_button(tr("Add to applications menu"), s, 280)) a = ADD_TO_MENU;
    }
    return a;
}

static Action page_failed(float s, ImVec2 ds, bool cancelled) {
    Action a = NONE;
    std::string why;
    {
        std::lock_guard<std::mutex> l(g_lock);
        why = g_why;
    }
    headline(cancelled ? tr("The setup was cancelled") : tr("The setup stopped"));
    lines(cancelled ? tr("What was done so far is kept: Go on starts again from there.") : why.c_str());
    bottom(ds);
    if (button(cancelled ? tr("Go on") : tr("Try again"), s, 150)) a = RETRY;
    ImGui::SameLine();
    if (fit_button(tr("Choose another folder"), s, 230)) a = OTHER_FOLDER;
    ImGui::SameLine();
    if (fit_button(tr("Quit"), s, 100)) a = QUIT;
    return a;
}

// ------------------------------------------------------------------ the window's loop
// true: the game is ready, and the caller boots it in this same window. false: the player closed the window or quit
// (what was put in place so far stays, and the next run goes on from there). have_copy: the data folder has a copy of
// the game already (exefs/main in extracted/) - the setup starts on it at once.
extern "C" bool setup_linux_run(bool have_copy) {
    ui_window_init();
    SDL_Window *win = ui_window();
    int had_w = 0, had_h = 0;  // (the game's own window's size, given back when the setup is done)
    SDL_GetWindowSize(win, &had_w, &had_h);
    // the desktop's scale for the window's own coordinates: its display scale over its pixel density (the window has
    // SDL_WINDOW_HIGH_PIXEL_DENSITY: with Wayland's 200 %, its coordinates are already doubled, and X11's are pixels)
    float dens = SDL_GetWindowPixelDensity(win), dscale = SDL_GetWindowDisplayScale(win) / (dens > 0 ? dens : 1);
    if (!(dscale > 0.5f)) dscale = 1;
    int w = (int)(SETUP_W * dscale + 0.5f), h = (int)(SETUP_H * dscale + 0.5f);
    SDL_Rect ub;  // (no larger than the screen's usable part: a small screen with a large scale)
    if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(win), &ub) && ub.w > 0 && ub.h > 0) {
        float fit = fminf(0.95f * ub.w / w, 0.9f * ub.h / h);
        if (fit < 1) w = (int)(w * fit), h = (int)(h * fit);
    }
    // the saved display mode is the game's: the setup is always a window, with its frame (Borderless takes it away), so
    // it can be moved and closed
    SDL_SetWindowFullscreen(win, false);
    SDL_SetWindowBordered(win, true);
    SDL_SyncWindow(win);
    SDL_SetWindowResizable(win, false);
    SDL_SetWindowSize(win, w, h);
    SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    SDL_ShowWindow(win);

    IMGUI_CHECKVERSION();
    ImGuiContext *prev_ctx = ImGui::GetCurrentContext();
    ImGuiContext *ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    // the page's first button is highlighted from the start, and A, Enter or Space press it: Dear ImGui otherwise
    // ignores them until an arrow or the d-pad has been pressed (a player with only a controller saw nothing happen)
    io.ConfigNavCursorVisibleAlways = true;
    io.ConfigNavEscapeClearFocusItem = false;  // (B or Escape would take the highlight away, and A with it)
    io.IniFilename = NULL;
    add_fonts();
    ImGuiStyle &st = ImGui::GetStyle();
    st.Colors[ImGuiCol_NavCursor] = ImVec4(0.95f, 0.78f, 0.35f, 1);
    st.FrameRounding = st.WindowRounding = 8;
    st.WindowPadding = ImVec2(36, 24);  // (halved below with everything else, like the fonts: see s)
    st.FramePadding = ImVec2(16, 8);
    st.ItemSpacing = ImVec2(16, 10);
    const ImGuiStyle base = st;  // (the sizes before the scale: set again from it when the window's size changes)
    ImGui_ImplSDL3_InitForVulkan(win);
    if (!vk_imgui_backend_init()) {
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext(ctx);
        ImGui::SetCurrentContext(prev_ctx);
        fprintf(stderr, "[setup] Dear ImGui's Vulkan backend didn't start\n");
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, APP_NAME,
                                 tr("The setup window couldn't be drawn (Vulkan). Update your graphics driver and try "
                                    "again."), win);
        return false;
    }
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, NULL, 0);  // (controllers: pad_event above)
    pad_open_all();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

    Page page = CHOOSE;
    bool boot = false, quitting = false;
    float s = 0;              // the layout's scale: the window's height in Dear ImGui's units, over SETUP_H
    double ready_t0 = 0;      // when the "ready" page came up (its countdown)
    bool touched = false;     // the player pressed something on the "ready" page: no countdown then
    bool menu_button = !getenv("RECOMPLAUNCHER") && !app_entry().empty();  // (RecompLauncher is the player's menu)
    int shown = -1;           // the page drawn last, and since when (a press that comes with a new page is ignored)
    double page_t0 = 0;
    // Steam Deck's Game Mode (gamescope) shows the game's own windows: zenity's folder window (a program the game starts)
    // rather than the desktop portal's, which belongs to another program and may never come up there
    const char *desk = getenv("XDG_CURRENT_DESKTOP");
    if (getenv("GAMESCOPE_WAYLAND_DISPLAY") || (desk && strstr(desk, "gamescope")))
        SDL_SetHint(SDL_HINT_FILE_DIALOG_DRIVER, "zenity");
    std::string menu_notice;  // what came of "Add to applications menu"
    bool menu_error = false;
    g_focus_page = true;
    // gamebuild sets ZIG_GLOBAL_CACHE_DIR and ZIG_LOCAL_CACHE_DIR on the setup's thread (runtime/gamebuild.c, the same
    // values): set here first, before that thread, its setenv only replaces them. Adding a variable can move the
    // environment's array while this thread reads it (getenv: tr() with the language on Auto), and glibc before 2.41
    // frees the old one.
    {
        char cwd[PATH_MAX];
        if (getcwd(cwd, sizeof cwd)) {
            std::string zc = std::string(cwd) + "/extracted/.gamebuild/zig-cache";
            setenv("ZIG_GLOBAL_CACHE_DIR", zc.c_str(), 1);
            setenv("ZIG_LOCAL_CACHE_DIR", zc.c_str(), 1);
        }
    }
    // LARECOMP_SETUP_PICK=<folder> (test): that folder as if it had been chosen in the folder window
    const char *test_pick = getenv("LARECOMP_SETUP_PICK");
    if (test_pick && *test_pick) page = WORKING, start_setup(clean_path(test_pick));
    else if (have_copy) page = WORKING, start_setup("");
    // LARECOMP_SETUP_SHOT=<frame> (test): save the window at that frame to build/setup.png (LARECOMP_SETUP_SHOT_PATH)
    // and exit. LARECOMP_SETUP_MENU=1 (test): "Add to applications menu" is pressed when the "ready" page comes up, and
    // the game still starts on its own.
    long shot_at = getenv("LARECOMP_SETUP_SHOT") ? atol(getenv("LARECOMP_SETUP_SHOT")) : 0, frame = 0;
    const char *shot_env = getenv("LARECOMP_SETUP_SHOT_PATH");
    std::string shot_path = shot_env && *shot_env ? shot_env : "build/setup.png";
    bool test_menu = getenv("LARECOMP_SETUP_MENU") && atoi(getenv("LARECOMP_SETUP_MENU"));
    for (;;) {
        SDL_Event e;
        // one wait, then what is queued (a mouse moving, a controller's stick: events closer than 16 ms would otherwise
        // keep the window from drawing)
        for (bool got = SDL_WaitEventTimeout(&e, 16); got; got = SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
                (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && abs(e.gaxis.value) > 16384 &&
                 (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY)))
                touched = true;  // (the left stick too: it moves between the buttons, as the d-pad)
            if (e.type == SDL_EVENT_QUIT) quitting = true;
            else if (pad_event(e)) continue;
            else if (e.type == SDL_EVENT_DROP_FILE) {
                if (page != WORKING && page != READY && e.drop.data) pick(e.drop.data);
            } else if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE && page == WORKING) {
                g_cancel = 1;  // (Escape: the page's Cancel)
            } else
                ImGui_ImplSDL3_ProcessEvent(&e);
        }
        // what the setup thread says
        bool running;
        int result;
        {
            std::lock_guard<std::mutex> l(g_lock);
            running = g_running, result = g_result;
        }
        if (quitting) {
            if (!running) break;
            g_cancel = 1;  // (the window stays up, "Cancelling...", until the setup stops: gamebuild stops its compilers)
        }
        if (page == WORKING && !running) {
            if (result == 0) page = READY, ready_t0 = now_s(), touched = false;
            else page = result == 2 ? CANCELLED : FAILED;
            g_focus_page = true;
            rt_logf("[setup] %s\n", result == 0 ? "the game is ready" : result == 2 ? "cancelled" : "failed");
        }
        {  // a folder just chosen (folder window, typed in, dropped): the setup starts on it
            std::string picked;
            {
                std::lock_guard<std::mutex> l(g_pick_lock);
                picked.swap(g_picked);
            }
            if (!picked.empty() && page != WORKING && page != READY && !quitting)
                page = WORKING, g_focus_page = true, start_setup(picked);
        }

        static const float clear[4] = {0.04f, 0.05f, 0.06f, 1};
        if (!vk_frame_begin(clear)) continue;  // (minimized: nothing to draw into)
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        // the backend (manual mode, no gamepads of its own) clears HasGamepad every frame, and Dear ImGui then drops
        // the controller presses pad_event fed in and turns gamepad navigation off: set it again while one is connected
        if (SDL_HasGamepad()) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        ImVec2 ds = io.DisplaySize;
        // (the layout is written for SETUP_W x SETUP_H: one scale for all of it, so that it fits both ways - a tiling
        // window manager gives the window its own shape)
        float ns = ds.x > 0 && ds.y > 0 ? fminf(ds.x / SETUP_W, ds.y / SETUP_H) : 1;
        if (fabsf(ns - s) > 0.01f) {
            s = ns;
            st = base;
            st.ScaleAllSizes(s * 0.5f);
            io.FontGlobalScale = s * 0.5f;
        }
        ImGui::NewFrame();
        ImDrawList *bg = ImGui::GetBackgroundDrawList();
        bg->AddRectFilledMultiColor(ImVec2(0, 0), ds, IM_COL32(18, 34, 40, 255), IM_COL32(40, 70, 64, 255),
                                    IM_COL32(12, 20, 24, 255), IM_COL32(8, 12, 16, 255));
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ds);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
        ImGui::Begin("##setup", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                       ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImGui::PushFont(g_f_title);
        ImGui::TextUnformatted(APP_NAME);
        ImGui::PopFont();
        ImGui::PushFont(g_f_small);
        ImGui::TextColored(ImVec4(0.72f, 0.83f, 0.79f, 1), "%s", APP_VERSION);
        ImGui::PopFont();
        ImGui::Separator();
        ImGui::Spacing();
        Action a = NONE;
        int left = 0;
        if (page != shown) shown = page, page_t0 = ImGui::GetTime();
        switch (page) {
        case CHOOSE: a = page_choose(s, ds); break;
        case WORKING: a = page_working(s, ds); break;
        case READY:
            left = touched ? 0 : (int)ceil(COUNTDOWN - (now_s() - ready_t0));
            a = page_ready(s, ds, left < 0 ? 0 : left, menu_notice, menu_error, menu_button);
            break;
        case FAILED: a = page_failed(s, ds, false); break;
        case CANCELLED: a = page_failed(s, ds, true); break;
        }
        // the second click of a double click, or a second A or Enter, was meant for the page before: on this one, the
        // button in the same place (Quit under "Choose another folder", Cancel under "Try again") would get it. (A click
        // counts from when the button went down: Dear ImGui's buttons take it when it is let go of.)
        double began = io.MouseReleased[0] ? io.MouseClickedTime[0] : ImGui::GetTime();
        if (began - page_t0 < 0.5) a = NONE;
        if (page == READY) {
            if (!touched && left <= 0) a = PLAY;  // (a double click takes the player to the game)
            // (the test's press is not the player's: the countdown goes on, and the game starts on its own)
            if (test_menu && menu_button) a = ADD_TO_MENU, test_menu = false;
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::Render();
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), (VkCommandBuffer)vk_frame_cmd());
        bool shot = shot_at && ++frame == shot_at;
        vk_frame_end(shot ? shot_path.c_str() : NULL);
        if (shot) {
            fprintf(stderr, "[setup] window saved at frame %ld\n", frame);
            exit(0);
        }

        switch (a) {
        case NONE: break;
        case QUIT: quitting = true; break;
        case CHOOSE_FOLDER: {
            {
                std::lock_guard<std::mutex> l(g_pick_lock);
                if (g_pick_open) break;  // (one is up already, maybe behind this window)
                g_pick_open = true;
                g_pick_error.clear();
            }
            // it opens in the home folder (with no slash at its end, zenity opens the folder above it); static: kept
            // for as long as the folder window may read it
            static std::string start;
            const char *home = getenv("HOME");
            start = home && *home ? std::string(home) + "/" : std::string();
            SDL_ShowOpenFolderDialog(on_pick, NULL, win, start.empty() ? NULL : start.c_str(), false);
            break;
        }
        case USE_PATH: pick(g_path); break;
        case OTHER_FOLDER: page = CHOOSE, g_focus_page = true; break;
        case RETRY: {
            // once the copy was in place (the build had started), from the copy kept in the data folder: the folder it
            // came from may be gone (a USB drive unplugged), and it is the same copy
            float f;
            {
                std::lock_guard<std::mutex> l(g_lock);
                f = g_frac;
            }
            page = WORKING, g_focus_page = true, start_setup(f >= BUILD_FROM ? std::string() : g_folder);
            break;
        }
        case CANCEL: g_cancel = 1; break;
        case PLAY: boot = true; break;
        case ADD_TO_MENU: {
            std::string why;
            menu_error = !menu_write(app_entry(), why);
            menu_notice = menu_error ? why : tr("Added: " APP_NAME " is in your applications menu.");
            if (!menu_error) menu_button = false, g_focus_page = true;  // (the button is gone: Play gets the focus)
            break;
        }
        }
        if (boot) break;
    }
    vk_imgui_backend_shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(prev_ctx);
    if (!boot) {
        fprintf(stderr, "[setup] closed before the game was ready\n");
        return false;
    }
    // the game's own window, as it was before this (its size, centered as a new window is, and the display mode the
    // player saved: menu_apply_window_mode_now places it itself for the others)
    SDL_SetWindowResizable(win, true);
    if (had_w > 0 && had_h > 0) SDL_SetWindowSize(win, had_w, had_h);
    SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    menu_apply_window_mode_now(win);
    fprintf(stderr, "[setup] the game starts\n");
    return true;
}

#endif  // __linux__
