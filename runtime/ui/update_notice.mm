// (SMRPG) The update notice. Outside RecompLauncher - it installs every update itself, and its guide asks that every
// self-update be off when RECOMPLAUNCHER=1 is set - a background check at start asks GitHub for the latest release
// (curl, which Windows 10+ ships, as LAS Recomp's start screen did; offline, no curl or anything unexpected: nothing
// is shown). When it is newer than this build and the player didn't set it aside, the runtime menu opens with a
// window: "Update now" or "Later", and "Don't show this again until the next update" (that release's tag, kept in the
// data folder's update_skip.txt). Update now, on Windows: the release's installer is downloaded (its SHA-256 checked
// against the one GitHub keeps for it), started on this folder with --auto (it waits for the game to close, puts the
// new program in place and builds the game code again, with the copy of the game already there) and the game closes.
// Elsewhere, or when the data folder is not the program's own: the release's page opens in the browser.
// LARECOMP_NO_UPDATE_CHECK=1: no check (test runs, which set LARECOMP_NO_LAUNCHER or LARECOMP_INPUT, make none either).
// LARECOMP_UPDATE_JSON=<file>: (test) that file instead of GitHub's answer.
#include "log_redact.h"
#include "../app_name.h"
#include <SDL3/SDL.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <atomic>
#include <string>

#include "imgui.h"
#include "tr.h"
#include "../cache_sha256.h"
#include "../paths.h"
#include "../platform.h"
extern "C" {
#include "../settings.h"
}

#define UPDATE_REPO "ElKiro1311/smrpg-recompiled"
#define LATEST_URL "https://api.github.com/repos/" UPDATE_REPO "/releases/latest"

enum { U_IDLE, U_CHECKING, U_FOUND, U_SHOWN, U_DOWNLOADING, U_STARTED, U_FAILED, U_CLOSED };
static std::atomic<int> g_state{U_IDLE};
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static std::string g_tag, g_page, g_asset_url, g_asset_name, g_asset_sha, g_error;  // (g_lock)
static unsigned long long g_asset_size;
static std::atomic<unsigned long long> g_got{0};
static std::atomic<bool> g_cancel{false};
static bool g_skip_box;  // the window's checkbox (render thread)

// ------------------------------------------------------------------ versions
// "0.59.0-beta" or "v1.2.3": its numbers and its stage (alpha < beta < rc < none); false: not a version
static bool parse_version(const char *s, int v[4]) {
    if (*s == 'v' || *s == 'V') s++;
    int a, b, c, n = 0;
    if (sscanf(s, "%d.%d.%d%n", &a, &b, &c, &n) != 3) return false;
    const char *pre = s + n;
    v[0] = a, v[1] = b, v[2] = c;
    v[3] = !*pre ? 3 : !strncmp(pre, "-rc", 3) ? 2 : !strncmp(pre, "-beta", 5) ? 1 : !strncmp(pre, "-alpha", 6) ? 0 : -1;
    return v[3] >= 0;
}

static bool newer(const char *tag, const char *mine) {
    int t[4], m[4];
    if (!parse_version(tag, t) || !parse_version(mine, m)) return false;
    for (int i = 0; i < 4; i++)
        if (t[i] != m[i]) return t[i] > m[i];
    return false;
}

// ------------------------------------------------------------------ GitHub's answer
// The string value of "key" in body[from, to), or ""
static std::string json_str(const std::string &body, size_t from, size_t to, const char *key, size_t *at = NULL) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = body.find(k, from);
    if (p == std::string::npos || p >= to) return "";
    size_t c = body.find(':', p + k.size());
    size_t q1 = c == std::string::npos ? c : body.find_first_not_of(" \t\r\n", c + 1);
    if (q1 == std::string::npos || q1 >= to || body[q1] != '"') return "";
    std::string v;
    size_t i = q1 + 1;
    for (; i < body.size() && body[i] != '"'; i++) {
        if (body[i] == '\\' && i + 1 < body.size()) i++;  // (URLs and tags have no escapes worth decoding)
        v += body[i];
    }
    if (at) *at = i;
    return v;
}

static unsigned long long json_num(const std::string &body, size_t from, size_t to, const char *key) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = body.find(k, from);
    if (p == std::string::npos || p >= to) return 0;
    size_t c = body.find(':', p + k.size());
    return c == std::string::npos || c >= to ? 0 : strtoull(body.c_str() + c + 1, NULL, 10);
}

static std::string skip_file(void) { return std::string(rt_data_root()) + "/update_skip.txt"; }

static bool read_file(const std::string &path, std::string &out, size_t max) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0 && out.size() < max) out.append(buf, n);
    fclose(f);
    return true;
}

static std::string curl_path(void) {
#ifdef _WIN32
    const char *sr = getenv("SystemRoot");
    return std::string(sr ? sr : "C:\\Windows") + "\\System32\\curl.exe";
#else
    return "/usr/bin/curl";
#endif
}

static void *check_thread(void *) {
    std::string body;
    if (const char *t = getenv("LARECOMP_UPDATE_JSON")) {
        read_file(t, body, 4u << 20);
    } else {
        std::string dir = std::string(rt_data_root()) + "/cache", out = dir + "/update-check.json", curl = curl_path();
        mkdir(dir.c_str(), 0755);
        const char *av[] = {curl.c_str(), "-fsSL", "--max-time", "20", "-H", "Accept: application/vnd.github+json",
                            "-A", "SMRPG-Recomp/" APP_VERSION, LATEST_URL, NULL};
        PlatProc p = plat_spawn(av, out.c_str(), false);
        bool ok = p && plat_proc_wait(p, true) == 0;
        if (ok) read_file(out, body, 4u << 20);
        remove(out.c_str());
    }
    std::string tag = json_str(body, 0, body.size(), "tag_name"), page = json_str(body, 0, body.size(), "html_url");
    bool pre = body.find("\"prerelease\": true") != std::string::npos || body.find("\"prerelease\":true") != std::string::npos;
    if (tag.empty() || pre || !newer(tag.c_str(), APP_VERSION) || page.rfind("https://github.com/" UPDATE_REPO "/", 0)) {
        g_state = U_CLOSED;
        if (!tag.empty()) rt_logf("[update] latest release %s: nothing to offer (this build %s)\n", tag.c_str(), APP_VERSION);
        return NULL;
    }
    std::string skipped;
    read_file(skip_file(), skipped, 256);
    while (!skipped.empty() && (skipped.back() == '\n' || skipped.back() == '\r' || skipped.back() == ' ')) skipped.pop_back();
    if (skipped == tag) {
        rt_logf("[update] %s is out; the player chose not to be told about it again\n", tag.c_str());
        g_state = U_CLOSED;
        return NULL;
    }
    // the Windows installer among its files: each asset's keys end with its browser_download_url
    std::string url, name, sha;
    unsigned long long size = 0;
    size_t from = body.find("\"assets\"");
    for (size_t at = from; from != std::string::npos;) {
        size_t end;
        std::string u = json_str(body, at, body.size(), "browser_download_url", &end);
        if (u.empty()) break;
        std::string n = json_str(body, at, end, "name");
        if (n.rfind("SMRPG-Recomp-Installer-", 0) == 0 && n.size() > 4 && !n.compare(n.size() - 4, 4, ".exe") &&
            u.rfind("https://github.com/" UPDATE_REPO "/releases/download/", 0) == 0) {
            url = u, name = n, size = json_num(body, at, end, "size");
            std::string d = json_str(body, at, end, "digest");
            if (d.rfind("sha256:", 0) == 0 && d.size() == 7 + 64) sha = d.substr(7);
        }
        at = end;
    }
    rt_logf("[update] %s is out (this build %s)%s\n", tag.c_str(), APP_VERSION,
            url.empty() ? "" : sha.empty() ? ", installer without a checksum: only its page" : ", with its installer");
    pthread_mutex_lock(&g_lock);
    g_tag = tag, g_page = page;
    if (!sha.empty()) g_asset_url = url, g_asset_name = name, g_asset_sha = sha, g_asset_size = size;
    pthread_mutex_unlock(&g_lock);
    g_state = U_FOUND;
    return NULL;
}

extern "C" void update_check_start(void) {
    const char *nl = getenv("LARECOMP_NO_LAUNCHER");
    if (getenv("RECOMPLAUNCHER") || getenv("LARECOMP_NO_UPDATE_CHECK") || getenv("LARECOMP_INPUT") ||
        (nl && *nl && strcmp(nl, "0") && !getenv("LARECOMP_UPDATE_JSON"))) {
        if (getenv("RECOMPLAUNCHER")) fprintf(stderr, "[update] started by RecompLauncher: it keeps the game up to date\n");
        return;
    }
    int expected = U_IDLE;
    if (!g_state.compare_exchange_strong(expected, U_CHECKING)) return;
    pthread_t t;
    if (pthread_create(&t, NULL, check_thread, NULL) == 0) pthread_detach(t);
    else g_state = U_CLOSED;
}

// ------------------------------------------------------------------ Update now
// Windows: the program's own folder, where the data folder is too (the installer updates that folder in place and
// takes the copy of the game it finds there); "" when the data folder was moved elsewhere
static std::string program_dir(void) {
    char exe[1100];
    if (!plat_exe_path(exe, sizeof exe)) return "";
    char *s = strrchr(exe, '\\'), *f = strrchr(exe, '/');
    if (f > s) s = f;
    if (!s) return "";
    *s = 0;
    std::string a = exe, b = rt_data_root();
    for (auto &c : a) if (c == '/') c = '\\';
    for (auto &c : b) if (c == '/') c = '\\';
    while (b.size() > 3 && b.back() == '\\') b.pop_back();
    return SDL_strcasecmp(a.c_str(), b.c_str()) ? "" : a;
}

static void fail(const char *why) {
    pthread_mutex_lock(&g_lock);
    g_error = why;
    pthread_mutex_unlock(&g_lock);
    rt_logf("[update] %s\n", why);
    g_state = U_FAILED;
}

static void *download_thread(void *) {
    pthread_mutex_lock(&g_lock);
    std::string url = g_asset_url, name = g_asset_name, sha = g_asset_sha;
    unsigned long long size = g_asset_size;
    pthread_mutex_unlock(&g_lock);
    const char *tmp = getenv("TEMP");
    std::string dir = std::string(tmp && *tmp ? tmp : rt_data_root()) + "/smrpg-recomp-update";
    mkdir(dir.c_str(), 0755);
    std::string part = dir + "/" + name + ".part", exe = dir + "/" + name, curl = curl_path(), log = dir + "/download.log";
    remove(part.c_str());
    const char *av[] = {curl.c_str(), "-fL", "--retry", "2", "--max-time", "3600", "-A", "SMRPG-Recomp/" APP_VERSION,
                        "-o", part.c_str(), url.c_str(), NULL};
    PlatProc p = plat_spawn(av, log.c_str(), false);
    if (!p) return fail(tr("curl could not be started.")), (void *)NULL;
    int r;
    while ((r = plat_proc_wait(p, false)) < 0) {
        struct stat st;
        if (stat(part.c_str(), &st) == 0) g_got = (unsigned long long)st.st_size;
        if (g_cancel) {
            plat_proc_kill(p);
            remove(part.c_str());
            rt_redact_file(log.c_str());  // (curl's messages name the files it writes, under the user's TEMP)
            g_state = U_CLOSED;
            return NULL;
        }
        SDL_Delay(200);
    }
    rt_redact_file(log.c_str());  // (curl's messages name the files it writes, under the user's TEMP)
    struct stat st;
    if (r != 0 || stat(part.c_str(), &st) != 0 || (size && (unsigned long long)st.st_size != size)) {
        remove(part.c_str());
        return fail(tr("The download didn't finish: check the connection and try again.")), (void *)NULL;
    }
    g_got = (unsigned long long)st.st_size;
    CacheSha256 h;  // (the file GitHub keeps: its SHA-256)
    if (FILE *f = fopen(part.c_str(), "rb")) {
        static char buf[1 << 20];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) h.add(buf, n);
        fclose(f);
    }
    if (h.finish() != sha) {
        remove(part.c_str());
        return fail(tr("The downloaded installer is not the release's file (its SHA-256 doesn't match): nothing was run.")), (void *)NULL;
    }
    remove(exe.c_str());
    if (rename(part.c_str(), exe.c_str()) != 0) return fail(tr("The installer could not be saved.")), (void *)NULL;
    std::string here = program_dir();
    // (--no-shortcuts: the update is in place, so the shortcuts the player has still start it; none are added back -
    // ones the player removed, or a portable copy that never had any)
    std::string args = "--auto --no-shortcuts \"--dest=" + here + "\"" + (ui_spanish() ? " --lang es" : "");
    if (here.empty() || !plat_launch_detached(exe.c_str(), args.c_str()))
        return fail(tr("The installer could not be started.")), (void *)NULL;
    fprintf(stderr, "[update] the installer of the update is running: the game closes\n");
    g_state = U_STARTED;
    settings_save();
    SDL_Event q = {};
    q.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&q);
    return NULL;
}

static void update_now(void) {
    pthread_mutex_lock(&g_lock);
    bool installer = !g_asset_url.empty();
    std::string page = g_page;
    pthread_mutex_unlock(&g_lock);
#ifdef _WIN32
    if (installer && !program_dir().empty()) {
        g_got = 0, g_cancel = false;
        g_state = U_DOWNLOADING;
        pthread_t t;
        if (pthread_create(&t, NULL, download_thread, NULL) == 0) pthread_detach(t);
        else fail(tr("The download could not be started."));
        return;
    }
#endif
    (void)installer;
    SDL_OpenURL(page.c_str());  // (Linux, macOS, a moved data folder: the release's page)
    g_state = U_CLOSED;
}

// ------------------------------------------------------------------ the window (runtime/ui/menu.mm, render thread)
// The menu opens for the notice once the check found an update
extern "C" bool update_notice_wants_menu(void) {
    int expected = U_FOUND;
    return g_state.compare_exchange_strong(expected, U_SHOWN);
}
// Whether its window is up, or comes back when the menu opens (closed over it): the modest PC question waits (menu.mm)
extern "C" bool update_notice_up(void) {
    int s = g_state.load();
    return s == U_SHOWN || s == U_DOWNLOADING || s == U_STARTED || s == U_FAILED;
}

// Draws the notice while it is up (inside the menu's frame); true the frame it is done: the menu closes again
extern "C" bool update_notice_draw(float scale) {
    int s = g_state.load();
    if (s != U_SHOWN && s != U_DOWNLOADING && s != U_STARTED && s != U_FAILED) return false;
    const char *id = "##update";
    if (!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(fminf(io.DisplaySize.x * 0.9f, 760 * scale), 0), ImGuiCond_Always);
    bool done = false;
    if (ImGui::BeginPopupModal(id, NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        pthread_mutex_lock(&g_lock);
        std::string tag = g_tag, err = g_error;
        unsigned long long size = g_asset_size;
        pthread_mutex_unlock(&g_lock);
        bool back = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(ImVec4(0.93f, 0.76f, 0.33f, 1), "%s", tr("Update available"));
        ImGui::Spacing();
        ImGui::Text(tr("%s %s is out. You have %s."), APP_NAME, tag.c_str(), APP_VERSION);
        ImGui::Spacing();
        if (s == U_SHOWN) {
#ifdef _WIN32
            ImGui::TextDisabled("%s", tr("Update now downloads its installer, closes the game and updates this folder: "
                                         "your saves, settings and game files stay."));
#else
            ImGui::TextDisabled("%s", tr("Update now opens its page, where the new version is."));
#endif
            ImGui::Spacing();
            ImGui::Checkbox(tr("Don't show this again until the next update"), &g_skip_box);
            ImGui::Spacing();
            bool now = ImGui::Button(tr("Update now"));
            if (ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus();
            ImGui::SameLine();
            bool later = ImGui::Button(tr("Later")) || back;
            if (now || later) {
                if (g_skip_box && later) {
                    if (FILE *f = fopen(skip_file().c_str(), "wb")) fprintf(f, "%s\n", tag.c_str()), fclose(f);
                } else if (!g_skip_box) {
                    remove(skip_file().c_str());
                }
                if (now) update_now();
                else g_state = U_CLOSED;
            }
        } else if (s == U_DOWNLOADING) {
            unsigned long long got = g_got.load();
            ImGui::Text(tr("Downloading the update: %.0f of %.0f MB"), got / 1048576.0, size / 1048576.0);
            ImGui::ProgressBar(size ? (float)((double)got / (double)size) : 0, ImVec2(-1, 0));
            ImGui::Spacing();
            if (ImGui::Button(tr("Cancel")) || back) g_cancel = true;
        } else if (s == U_STARTED) {
            ImGui::TextUnformatted(tr("The installer is open: the game closes now."));
        } else {  // U_FAILED
            ImGui::TextUnformatted(err.c_str());
            ImGui::Spacing();
            bool page = ImGui::Button(tr("Open the release page"));
            ImGui::SameLine();
            if (page) {
                pthread_mutex_lock(&g_lock);
                std::string p = g_page;
                pthread_mutex_unlock(&g_lock);
                SDL_OpenURL(p.c_str());
            }
            if (page || ImGui::Button(tr("Close")) || back) g_state = U_CLOSED;
        }
        ImGui::PopTextWrapPos();
        if (g_state.load() == U_CLOSED) {
            ImGui::CloseCurrentPopup();
            done = true;
        }
        ImGui::EndPopup();
    }
    return done;
}
