// (SMRPG) RecompLauncher's setup step on Linux (and macOS): "smrpg-recomp --prepare [--game=<the player's copy>]"
// (recomplauncher.json's prepare; on Windows plat_prepare hands it to the installer). It does what the installer does
// there, without a window:
//   1. checks the player's copy in full before writing anything: exefs/main is version 1.0.0 or 1.0.1, exefs/main.npdm
//      is Super Mario RPG's, exefs/sdk is there, and every RomFS file of that version is there with its size;
//   2. puts its files into the data folder's extracted/ (hard links where the file system allows them, copies
//      otherwise; a file already there with its size stays if that copy is of the same version, a copy of the other
//      version replaces it: put_copy; files that aren't the game's are left out);
//   3. builds the game code for this PC there (gamebuild_run: the generator and the zig compiler that ship with it).
// The data folder is RECOMPLAUNCHER_DATA under the launcher (runtime/paths.c), where the game reads it from too.
// The work is prepare_run (runtime/prepare.h): it reports by callback and can be cancelled, so a double click on Linux
// shows the same setup as a window (runtime/ui/setup_linux.mm). prepare_posix is what --prepare runs: the progress
// lines the launcher's setup screen reads and, when it fails, the reason last, in words a player can act on, and exit
// code 1. "progress 1 Already built" when this version's game code is already there, built from a copy of the same
// version as --game's.
// Without --game it builds from the copy an earlier setup left in extracted/ (recomplauncher.json's keeps_copy).
// The launcher's Cancel ends this process and what it started: the files put in place so far stay, and the next run
// goes on from there (the game code is only taken as built once gamebuild_run has written all of it).
#ifndef _WIN32
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "log_redact.h"
#include "app_name.h"
#include "game_addresses.h"
#include "gamebuild.h"
#include "gamelib.h"
#include "mem_info.h"
#include "paths.h"
#include "platform.h"  // (plat_log_to_file_keep_stdout)
#include "prepare.h"
#include "ui/tr.h"

#define GAME_TID 0x0100BC0018138000ull  // Super Mario RPG (its versions: runtime/game_addresses/versions.h)
#define DEST "extracted"                // in the data folder (the working directory)

// ------------------------------------------------------------------ output
static PrepareCb g_cb;          // who the progress goes to: prepare_run's caller
static void *g_ud;
static volatile int *g_cancel;  // the player closed or cancelled the setup window
static char *g_why;             // where failed() leaves the reason
static size_t g_why_n;
static double g_last_t = -10, g_last_f = -1;  // progress' throttle, for a run after another

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static bool cancelled(void) { return g_cancel && *g_cancel; }

// What the player reads: in their language in the setup window (the menu's language, Video > Game language), and in
// English for --prepare, as before (RecompLauncher's setup screen shows it, and its log keeps it)
static const char *setup_tr(const char *en) __attribute__((format_arg(1)));
static const char *setup_tr(const char *en) { return g_cb.window ? tr(en) : en; }

// A progress step: a new step at once, the same step at most twice a second or every hundredth (as the installer)
static void progress(bool step, double f, const char *fmt, ...) {
    double t = now_s();
    if (!step && t - g_last_t < 0.5 && f - g_last_f < 0.01) return;
    g_last_t = t, g_last_f = f;
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    for (char *c = text; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
    if (g_cb.progress) g_cb.progress(g_ud, f < 0 ? 0 : f > 1 ? 1 : f, text, step);
}

// The reason it failed, for the caller: prepare_run returns 1 and why says it
static int failed(const char *fmt, ...) {
    char text[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (g_why && g_why_n) snprintf(g_why, g_why_n, "%s", text);
    return 1;
}

// ------------------------------------------------------------------ files
static bool is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool mkdirs(const char *dir) {
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s", dir);
    for (char *c = p + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            if (mkdir(p, 0755) != 0 && errno != EEXIST) return false;
            *c = '/';
        }
    return mkdir(p, 0755) == 0 || errno == EEXIST;
}

static bool read_at(const char *path, long off, void *buf, size_t n) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = fseek(f, off, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
    fclose(f);
    return ok;
}

typedef struct {
    char *rel;      // under the copy's folder: exefs/... or romfs/...
    uint64_t size;
} GFile;
typedef struct {
    GFile *f;
    int n, cap;
    uint64_t bytes;
} GList;

static bool glist_add(GList *l, const char *rel, uint64_t size) {
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 2048;
        GFile *f = realloc(l->f, cap * sizeof *f);
        if (!f) return false;
        l->f = f, l->cap = cap;
    }
    l->f[l->n].rel = strdup(rel);
    l->f[l->n].size = size;
    if (!l->f[l->n].rel) return false;
    l->n++, l->bytes += size;
    return true;
}

static void glist_free(GList *l) {
    for (int i = 0; i < l->n; i++) free(l->f[i].rel);
    free(l->f);
    memset(l, 0, sizeof *l);
}

static bool is_file(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

// The immediate subfolders of dir that have exefs/main: how many; the names of the first cap in names
static int sub_games(const char *dir, char names[][NAME_MAX + 1], int cap) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int k = 0;
    char t[PATH_MAX + NAME_MAX + 32];
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(t, sizeof t, "%s/%s/exefs/main", dir, e->d_name);
        if (!is_file(t)) continue;
        if (k < cap) snprintf(names[k], NAME_MAX + 1, "%s", e->d_name);
        k++;
    }
    closedir(d);
    return k;
}

// The copy's folder from what was picked: itself if it has exefs/; its extracted/ if it is an installation; the one
// above if it is exefs/ (with main in it) or romfs/ (with exefs/main next to it); else its only subfolder that has
// exefs/main. False if it can't be found, or (with why, if given) if more than one subfolder has the game
static bool copy_root(const char *picked, char *out, size_t n, char *why, size_t wn) {
    char full[PATH_MAX], t[PATH_MAX + 32];
    if (!realpath(picked, full)) return false;
    snprintf(t, sizeof t, "%s/exefs", full);
    if (!is_dir(t)) {
        char *s = strrchr(full, '/');
        bool above = false;
        if (s && s != full && !strcasecmp(s + 1, "exefs")) snprintf(t, sizeof t, "%s/main", full), above = is_file(t);
        else if (s && s != full && !strcasecmp(s + 1, "romfs"))
            snprintf(t, sizeof t, "%.*s/exefs/main", (int)(s - full), full), above = is_file(t);
        snprintf(t, sizeof t, "%s/" DEST "/exefs", full);
        if (is_dir(t)) {
            strncat(full, "/" DEST, sizeof full - strlen(full) - 1);
        } else if (above) {
            *s = 0;
        } else {
            char names[4][NAME_MAX + 1];
            int k = sub_games(full, names, 4);
            if (k == 1) {
                snprintf(t, sizeof t, "%s/%s", full, names[0]);
                snprintf(full, sizeof full, "%s", t);
                rt_logf("[prepare] Found the game's files in %s\n", full);
            } else if (k > 1) {
                if (why && wn) {
                    char list[4 * (NAME_MAX + 3) + 8] = "";
                    for (int i = 0; i < k && i < 4; i++) {
                        strncat(list, i ? ", " : "", sizeof list - strlen(list) - 1);
                        strncat(list, names[i], sizeof list - strlen(list) - 1);
                    }
                    if (k > 4) strncat(list, ", ...", sizeof list - strlen(list) - 1);
                    snprintf(why, wn, setup_tr("Several folders in there hold the game's files: %s. Choose the one you want."), list);
                }
                return false;
            }
        }
    }
    return (size_t)snprintf(out, n, "%s", full) < n;
}

// For the error when a folder has no exefs/main: what it holds (up to 6 names, a folder ends in a slash) and, if one
// is there, that a packaged copy (.nsp, .xci, .nsz, .xcz) is not read
static void add_folder_summary(char *why, size_t n, const char *dir) {
    DIR *d = opendir(dir);
    char list[1024] = "", pack[NAME_MAX + 1] = "";
    int k = 0;
    if (!d) return;  // (not there: only the sentence)
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char t[PATH_MAX + NAME_MAX + 2];
        snprintf(t, sizeof t, "%s/%s", dir, e->d_name);
        bool isd = is_dir(t);
        if (k < 6 && strlen(list) + strlen(e->d_name) + 8 < sizeof list)
            snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s%s", k ? ", " : "", e->d_name, isd ? "/" : "");
        k++;
        const char *x = strrchr(e->d_name, '.');
        if (!isd && !*pack && x && (!strcasecmp(x, ".nsp") || !strcasecmp(x, ".xci") || !strcasecmp(x, ".nsz") || !strcasecmp(x, ".xcz")))
            snprintf(pack, sizeof pack, "%s", e->d_name);
    }
    closedir(d);
    if (k > 6 && strlen(list) + 8 < sizeof list) strcat(list, ", ...");
    size_t l = strlen(why);
    if (*list) snprintf(why + l, n - l, setup_tr(" It holds: %s."), list);
    else snprintf(why + l, n - l, "%s", setup_tr(" It is empty."));
    l = strlen(why);
    if (*pack) snprintf(why + l, n - l, setup_tr(" %s is a packaged copy, which the setup doesn't read: it needs the extracted "
                                                 "files (the exefs and romfs folders)."), pack);
}

// exefs/main (its build ID: a version of versions.h), exefs/main.npdm (Super Mario RPG's title) and exefs/sdk
static bool check_exefs(const char *root, char *why, size_t n) {
    char p[PATH_MAX + 32];
    uint8_t nso[0x60];
    snprintf(p, sizeof p, "%s/exefs/main", root);
    if (!read_at(p, 0, nso, sizeof nso)) {
        snprintf(why, n, setup_tr("There is no exefs/main in %s: choose the folder of your extracted copy of the game (the one "
                 "with exefs and romfs)."), root);
        add_folder_summary(why, n, root);
        return false;
    }
    if (memcmp(nso, "NSO0", 4)) return snprintf(why, n, "%s", setup_tr("The game's program (exefs/main) does not have the expected format.")), false;
    char id[33];
    for (int i = 0; i < 16; i++) snprintf(id + 2 * i, 3, "%02x", nso[0x40 + i]);
    const GameVersion *v = game_version_by_build_id(nso + 0x40);
    rt_logf("[prepare] exefs/main: build ID %s (%s)\n", id, v ? v->label : "unknown version");
    if (!v) {
        snprintf(why, n, setup_tr("Your copy is another version of the game (build %.16s): " APP_NAME " works with "
                 "versions 1.0.0 and 1.0.1 of the game."), id);
        return false;
    }
    uint8_t meta[0x80], aci[0x18];
    uint32_t aci_off = 0;
    snprintf(p, sizeof p, "%s/exefs/main.npdm", root);
    bool ok = read_at(p, 0, meta, sizeof meta) && !memcmp(meta, "META", 4);
    if (ok) memcpy(&aci_off, meta + 0x70, 4);
    ok = ok && aci_off && read_at(p, aci_off, aci, sizeof aci) && !memcmp(aci, "ACI0", 4);
    if (!ok) return snprintf(why, n, "%s", setup_tr("exefs/main.npdm is missing or does not have the expected format: your copy "
                                                "is incomplete.")), false;
    uint64_t tid;
    memcpy(&tid, aci + 0x10, 8);
    if (tid != GAME_TID) {
        snprintf(why, n, setup_tr("That copy is not Super Mario RPG: its title is %016llX (Super Mario RPG's is %016llX)."),
                 (unsigned long long)tid, (unsigned long long)GAME_TID);
        return false;
    }
    snprintf(p, sizeof p, "%s/exefs/sdk", root);
    struct stat st;
    if (stat(p, &st) != 0) return snprintf(why, n, "%s", setup_tr("Your copy lacks exefs/sdk: it is incomplete.")), false;
    return true;
}

typedef struct {
    const char *root;
    GameRomfsCheck *check;
    GList *files;
    int other;
    bool error;
} Walk;

// The RomFS files (rel: under romfs/, '/' separators) that are the copy's version's; the others are left out
static void walk_romfs(Walk *w, const char *rel, int depth) {
    if (depth > 32 || w->error || cancelled()) return;
    char dir[PATH_MAX + 32];
    snprintf(dir, sizeof dir, "%s/romfs%s%s", w->root, *rel ? "/" : "", rel);
    DIR *d = opendir(dir);
    if (!d) {
        rt_logf("[prepare] %s could not be read: %s\n", dir, strerror(errno));
        w->error = true;
        return;
    }
    struct dirent *e;
    while (!w->error && !cancelled() && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;  // (also "." and ".."; hidden files are not the game's)
        char r[PATH_MAX], p[PATH_MAX + 64];
        if ((size_t)snprintf(r, sizeof r, "%s%s%s", rel, *rel ? "/" : "", e->d_name) >= sizeof r) continue;
        snprintf(p, sizeof p, "%s/romfs/%s", w->root, r);
        struct stat st, lst;
        if (stat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (lstat(p, &lst) == 0 && !S_ISLNK(lst.st_mode)) walk_romfs(w, r, depth + 1);  // (no linked folders: loops)
        } else if (S_ISREG(st.st_mode)) {
            if (game_romfs_check_file(w->check, r, (uint64_t)st.st_size)) {
                char g[PATH_MAX + 8];
                snprintf(g, sizeof g, "romfs/%s", r);
                if (!glist_add(w->files, g, (uint64_t)st.st_size)) w->error = true;
            } else if (!game_romfs_exefs_copy(w->root, r, (uint64_t)st.st_size) && ++w->other <= 10) {
                rt_logf("[prepare] RomFS: %s (%llu bytes) is not a file of %s: not used\n", r,
                        (unsigned long long)st.st_size, game_version()->label);
            }
        }
    }
    closedir(d);
}

// Step 1: the copy, checked in full (without writing anything): what goes to extracted/
static bool check_copy(const char *root, GList *files, char *why, size_t n) {
    progress(true, 0.002, "%s", setup_tr("Checking your copy of the game..."));
    if (!check_exefs(root, why, n)) return false;
    char p[PATH_MAX + 32];
    snprintf(p, sizeof p, "%s/romfs", root);
    if (!is_dir(p)) {
        snprintf(why, n, setup_tr("The romfs folder is missing next to exefs in %s: choose the folder of your extracted "
                 "copy, with both."), root);
        return false;
    }
    if (!game_version_select(root, why, n)) return false;  // (the address table, and the RomFS check's version)
    snprintf(p, sizeof p, "%s/exefs", root);
    DIR *d = opendir(p);
    if (!d) return snprintf(why, n, setup_tr("%s could not be read (%s)."), p, strerror(errno)), false;
    struct dirent *e;
    bool ok = true;
    while (ok && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char f[PATH_MAX + 300], rel[300];
        snprintf(f, sizeof f, "%s/%s", p, e->d_name);
        struct stat st;
        if (stat(f, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        snprintf(rel, sizeof rel, "exefs/%s", e->d_name);
        ok = glist_add(files, rel, (uint64_t)st.st_size);
    }
    closedir(d);
    if (!ok) return snprintf(why, n, "%s", setup_tr("Out of memory while checking your copy.")), false;
    Walk w = {root, game_romfs_check_begin(game_version()), files, 0, false};
    if (!w.check) return snprintf(why, n, "Internal error: no RomFS file list for this version."), false;
    int before = files->n;
    walk_romfs(&w, "", 0);
    int missing = game_romfs_check_end(w.check);
    if (w.error) return snprintf(why, n, setup_tr("Your copy of the game could not be read in %s/romfs (see the log)."), root), false;
    fprintf(stderr, "[prepare] RomFS: %d of the game's files; %d that are not its own (not used); %.2f GB in total\n",
            files->n - before, w.other, files->bytes / 1e9);
    if (missing > 0) {
        snprintf(why, n, setup_tr("The RomFS of your copy lacks %d of the game's files (or they have another size): it is "
                 "incomplete or it is not version %s, like its exefs. Put the whole of it in place again."), missing,
                 game_version()->label);
        return false;
    }
    return true;
}

typedef struct {
    uint64_t done, total;
    double f0, f1;
} CopyProg;

static void copy_status(CopyProg *c) {
    progress(false, c->f0 + (c->f1 - c->f0) * (c->total ? (double)c->done / (double)c->total : 1),
             setup_tr("Putting your copy of the game in place (%.1f of %.1f GB)"), c->done / 1e9, c->total / 1e9);
}

// 1: copied, 0: it failed (errno), -1: the player cancelled it (the part file is removed)
static int copy_file(const char *src, const char *dst, CopyProg *c) {
    char tmp[PATH_MAX + 16];
    snprintf(tmp, sizeof tmp, "%s.part", dst);
    FILE *in = fopen(src, "rb"), *out = in ? fopen(tmp, "wb") : NULL;
    bool ok = in && out;
    int r = 0;  // (what it returns when not ok: 0 for a failure, -1 once cancelled)
    static uint8_t buf[1 << 20];
    while (ok) {
        size_t k = fread(buf, 1, sizeof buf, in);
        if (!k) {
            ok = !ferror(in);
            break;
        }
        if (fwrite(buf, 1, k, out) != k) ok = false;
        c->done += k;
        copy_status(c);
        if (cancelled()) r = -1, ok = false;
    }
    if (in) fclose(in);
    if (out && fclose(out) != 0) ok = false;
    if (ok && rename(tmp, dst) != 0) ok = false;
    if (!ok) {
        int e = errno;  // (the failure's, for the caller's message: not remove's)
        remove(tmp);
        errno = e;
    }
    return ok ? 1 : r;
}

// The build ID of <root>/exefs/main (the 0x20 bytes at 0x40 of its header), or false if there is none
static bool main_id(const char *root, uint8_t id[0x20]) {
    char p[PATH_MAX + 32];
    uint8_t nso[0x60];
    snprintf(p, sizeof p, "%s/exefs/main", root);
    if (!read_at(p, 0, nso, sizeof nso) || memcmp(nso, "NSO0", 4)) return false;
    memcpy(id, nso + 0x40, 0x20);
    return true;
}

// Removes path and what is under it, never through a link (a link is removed, not what it points to); counts the files
// in *k
static bool remove_tree(const char *path, int *k) {
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) {
        if (unlink(path) != 0) return false;
        (*k)++;
        return true;
    }
    DIR *d = opendir(path);
    if (!d) return false;
    bool ok = true;
    struct dirent *e;
    char p[PATH_MAX];
    while (ok && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        ok = snprintf(p, sizeof p, "%s/%s", path, e->d_name) < (int)sizeof p && remove_tree(p, k);
    }
    closedir(d);
    return ok && rmdir(path) == 0;
}

// (SMRPG) Removes the game's files from extracted/ (its exefs/ and romfs/: nothing else there), exefs/main the first;
// never through a link: if extracted/ or one of those two is a link, it fails without touching anything
static bool clear_copy(const char *had, char *why, size_t n) {
    static const char *const sub[] = {DEST, DEST "/exefs", DEST "/romfs"};
    char where[PATH_MAX];
    if (!getcwd(where, sizeof where)) snprintf(where, sizeof where, ".");
    struct stat st;
    for (int i = 0; i < 3; i++)
        if (lstat(sub[i], &st) == 0 && S_ISLNK(st.st_mode))
            return snprintf(why, n, setup_tr("%s/%s is a link to another folder: nothing is removed through it. Remove "
                                     "that link (" APP_NAME " keeps its own copy of the game there) and set it up "
                                     "again."), where, sub[i]),
                   false;
    int k = 0;
    if (unlink(DEST "/exefs/main") == 0) k++;  // (first: an interrupted removal leaves no version behind)
    else if (errno != ENOENT)
        return snprintf(why, n, setup_tr("%s/extracted/exefs/main could not be removed (%s)."), where, strerror(errno)), false;
    for (int i = 1; i < 3; i++)
        if (!remove_tree(sub[i], &k))
            return snprintf(why, n, setup_tr("%s/%s could not be removed (%s)."), where, sub[i], strerror(errno)), false;
    if (k) rt_logf("[prepare] the copy in " DEST " was %s: its %d files removed\n", had, k);
    return true;
}

// While a copy is put in place, DEST/.source has the folder it comes from: a copy cut short (Cancel, the window
// closed, the program ended) goes on from there on the next run without --game, the setup window's included, instead
// of taking what was put in place so far for the whole copy. Removed once the copy is in place.
#define SOURCE DEST "/.source"

static bool copy_source(char *out, size_t n) {  // (false: no copy cut short)
    FILE *f = fopen(SOURCE, "rb");
    if (!f) return false;
    size_t k = fread(out, 1, n - 1, f);
    fclose(f);
    out[k] = 0;
    out[strcspn(out, "\n")] = 0;
    return *out == '/';
}

// Step 2: the checked copy -> extracted/ (whatever is already there with its size stays: an earlier setup of the same
// version). 1: in place, 0: it failed (why says why), -1: the player cancelled it
static int put_copy(const char *root, const GList *files, double f0, double f1, char *why, size_t n) {
    if (!mkdirs(DEST)) return snprintf(why, n, setup_tr("The folder %s could not be created (%s)."), DEST, strerror(errno)), 0;
    char a[PATH_MAX], b[PATH_MAX];
    if (!realpath(root, a)) snprintf(a, sizeof a, "%s", root);
    if (realpath(DEST, b) && !strcmp(a, b)) {
        progress(true, f1, "%s", setup_tr("Your copy of the game is in place"));  // (no --game: the copy kept by an earlier setup)
        return 1;
    }
    // (SMRPG) another version of the game there (1.0.0 and 1.0.1 have files with the same path and size but other
    // contents: main.npdm, monster.tbl, resources.assets...), or none: what extracted/ has of the game goes first
    uint8_t want[0x20], had[0x20];
    if (!main_id(root, want)) return snprintf(why, n, setup_tr("%s/exefs/main could not be read."), root), 0;
    bool known = main_id(DEST, had);
    if (!known || memcmp(had, want, sizeof want)) {
        const GameVersion *v = known ? game_version_by_build_id(had) : NULL;
        if (!clear_copy(v ? v->label : known ? "another version" : "incomplete", why, n)) return 0;
    }
    progress(true, f0, "%s", setup_tr("Putting your copy of the game in place..."));
    {  // (where it comes from, until it is all in place: copy_source)
        FILE *f = fopen(SOURCE ".part", "wb");
        bool ok = f && fprintf(f, "%s\n", a) > 0;
        if (f && fclose(f) != 0) ok = false;
        if (!ok || rename(SOURCE ".part", SOURCE) != 0) {
            int e = errno;
            remove(SOURCE ".part");
            return snprintf(why, n, setup_tr("The folder %s could not be created (%s)."), DEST, strerror(e)), 0;
        }
    }
    CopyProg c = {0, files->bytes, f0, f1};
    bool link_ok = true, space_checked = false;
    int linked = 0, copied = 0, kept = 0;
    for (int i = 0; i < files->n; i++) {
        if (cancelled()) return -1;
        const GFile *g = &files->f[i];
        char src[PATH_MAX + 300], dst[PATH_MAX + 300];
        snprintf(src, sizeof src, "%s/%s", root, g->rel);
        snprintf(dst, sizeof dst, DEST "/%s", g->rel);
        struct stat ss, ds;
        if (stat(src, &ss) != 0) return snprintf(why, n, setup_tr("%s could not be read (%s)."), src, strerror(errno)), 0;
        if (stat(dst, &ds) == 0 && S_ISREG(ds.st_mode) &&
            ((ds.st_dev == ss.st_dev && ds.st_ino == ss.st_ino) || (uint64_t)ds.st_size == g->size)) {
            kept++, c.done += g->size;
            copy_status(&c);
            continue;
        }
        char *slash = strrchr(dst, '/');
        *slash = 0;
        bool dir_ok = mkdirs(dst);
        *slash = '/';
        if (!dir_ok) return snprintf(why, n, setup_tr("The folder for %s could not be created (%s)."), dst, strerror(errno)), 0;
        remove(dst);
        if (link_ok) {
            if (link(src, dst) == 0) {
                linked++, c.done += g->size;
                copy_status(&c);
                continue;
            }
            rt_logf("[prepare] no hard links from the copy to %s (%s): copying\n", DEST, strerror(errno));
            link_ok = false;  // (another drive, or a file system without them: everything left is copied)
        }
        if (!space_checked) {  // (the room for what is left, and for the game code built after it)
            space_checked = true;
            uint64_t left = 0;
            for (int k = i; k < files->n; k++) left += files->f[k].size;
            struct statvfs vs;
            if (statvfs(DEST, &vs) == 0) {
                uint64_t free_b = (uint64_t)vs.f_bavail * vs.f_frsize, need = left + (2ull << 30);
                if (free_b < need) {
                    char where[PATH_MAX];
                    if (!realpath(DEST, where)) snprintf(where, sizeof where, "%s", DEST);
                    snprintf(why, n, setup_tr("Not enough free space: the game's files and its code need %.1f GB more on "
                                      "the drive of %s (%.1f GB free). Free up some space and set it up again."),
                             need / 1e9, where,
                             free_b / 1e9);
                    return 0;
                }
            }
        }
        int r = copy_file(src, dst, &c);
        if (r < 0) return -1;
        if (!r) return snprintf(why, n, setup_tr("%s could not be copied to %s (%s)."), src, dst, strerror(errno)), 0;
        copied++;
    }
    rt_logf("[prepare] %s: %d files linked, %d copied, %d already there\n", DEST, linked, copied, kept);
    remove(SOURCE);
    progress(true, f1, "%s", setup_tr("Your copy of the game is in place"));
    return 1;
}

// ------------------------------------------------------------------ step 3: the game code
static double g_b0, g_b1;

// gamebuild's steps (runtime/gamebuild.c), in the player's language for the setup window
static const char *build_step(const char *s) {
    if (!strcmp(s, "Checking completed build files...")) return tr("Checking completed build files...");
    if (!strcmp(s, "Reading the game code...")) return tr("Reading the game code...");
    if (!strcmp(s, "Resuming compilation...")) return tr("Resuming compilation...");
    if (!strcmp(s, "Recompiling...")) return tr("Recompiling...");
    if (!strcmp(s, "Finishing...")) return tr("Finishing...");
    if (!strcmp(s, "Linking...")) return tr("Linking...");
    int done, total;  // ("Compiling <done> of <total> files...": translated with its numbers, issue #39)
    if (sscanf(s, "Compiling %d of %d files...", &done, &total) == 2) {
        static char buf[128];
        snprintf(buf, sizeof buf, tr("Compiling %d of %d files..."), done, total);
        return buf;
    }
    return s;
}

static int g_build_last = -1;  // build_progress' last thousandth and step (prepare_run starts them afresh)
static char g_build_step[128];

static void build_progress(double f, const char *step) {
    int k = (int)(f * 1000);
    bool new_step = strcmp(step, g_build_step) != 0;
    if (k == g_build_last && !new_step) return;
    g_build_last = k;
    snprintf(g_build_step, sizeof g_build_step, "%s", step);
    if (!g_cb.window) progress(new_step, g_b0 + (g_b1 - g_b0) * f, "Building the game code for this PC: %s", step);
    else progress(new_step, g_b0 + (g_b1 - g_b0) * f, "%s", build_step(step));  // (the window's headline says it)
}

// gamebuild's reasons a player may meet, in their language for the setup window (the others are for a bug report)
static const char *build_reason(const char *s) {
    static const char *const known[] = {
        "the game code didn't compile", "the game code didn't link", "the game code couldn't be prepared",
        "the compiler didn't start", "the game code builder didn't start",
        "A build helper was killed by the system, likely out of memory.",
        "This game folder is already being compiled by another process.", "Cannot write a build cache record.",
    };
    for (size_t i = 0; g_cb.window && i < sizeof known / sizeof *known; i++)
        if (!strcmp(s, known[i])) return tr(known[i]);
    return s;
}

// (polled on this thread by gamebuild_run: it stops its compilers, and the pieces done stay for the next run)
static bool build_cancelled(void) { return cancelled(); }

static int build_jobs(void) {
    long cores = sysconf(_SC_NPROCESSORS_ONLN), pages = sysconf(_SC_PHYS_PAGES), psize = sysconf(_SC_PAGESIZE);
    long long ram = pages > 0 && psize > 0 ? (long long)pages * psize : 0;
    // (MemAvailable: what a compiler can get without swapping; -1 where there is no such file, macOS)
    int jobs = gamebuild_jobs((int)cores, ram, mem_info_value("/proc/meminfo", "MemAvailable"));
    const char *e = getenv("LARECOMP_BUILD_JOBS");
    if (e && atoi(e) > 0) jobs = atoi(e);
    return jobs;
}

// ------------------------------------------------------------------ the work (runtime/prepare.h)
int prepare_run(const char *game, const PrepareCb *cb, void *ud, volatile int *cancel, char *why, size_t n) {
    if (why && n) *why = 0;
    memset(&g_cb, 0, sizeof g_cb);
    if (cb) g_cb = *cb;
    g_ud = ud, g_cancel = cancel, g_why = why, g_why_n = why ? n : 0;
    g_last_t = -10, g_last_f = -1;
    g_build_last = -1, g_build_step[0] = 0;
    if (game && !*game) game = NULL;
    // the copy's path, before rt_paths_init makes the data folder the working directory
    static char root[PATH_MAX];
    char why_root[512] = "";
    if (game && !copy_root(game, root, sizeof root, why_root, sizeof why_root))
        return *why_root ? failed("%s", why_root) : failed(setup_tr("The folder you chose for the game can't be found: %s"), game);
    const char *rl = getenv("RECOMPLAUNCHER_DATA");
    if (rl && *rl == '/' && (!mkdirs(rl) || access(rl, W_OK) != 0))
        return failed(setup_tr(APP_NAME " can't write to its data folder, %s: check that it is yours and not read-only."), rl);
    // (the data folder becomes the working directory: runtime/paths.c). Only once: the setup window runs after main()
    // did it, and a second run would see extracted/ in the data folder and take it for a source checkout
    if (!*rt_data_root()) rt_paths_init();
    char data[PATH_MAX];
    if (!getcwd(data, sizeof data)) snprintf(data, sizeof data, ".");
    rt_logf("[prepare] " APP_NAME " " APP_VERSION ": the copy %s, the data folder %s\n", game ? root : "(the one kept "
            "in " DEST ")", data);
    char cut[PATH_MAX];
    if (!game && copy_source(cut, sizeof cut)) {  // (a copy cut short: it goes on from the folder it came from)
        char t[PATH_MAX + 32];
        snprintf(t, sizeof t, "%s/exefs/main", cut);
        if (access(t, R_OK) != 0 || !copy_root(cut, root, sizeof root, NULL, 0))
            return failed(setup_tr("Your copy of the game was only partly put in place, from %s, which can't be found "
                                   "now: choose your copy again (what was put in place is kept)."), cut);
        rt_logf("[prepare] the copy from %s was cut short: it goes on from there\n", root);
        game = root;
    }
    if (!game) {
        if (!is_dir(DEST "/exefs"))
            return failed("%s", setup_tr("There is no copy of the game set up yet: choose your extracted copy of Super "
                                        "Mario RPG (the folder with exefs and romfs)."));
        snprintf(root, sizeof root, DEST);
    }
    if (cancelled()) return 2;
    // built already by this version for this PC (the same game code: a reinstall, a run with nothing new), from a copy
    // of the same version (one of the other version is put in place again, and its game code built)
    char m[PATH_MAX + 32];
    snprintf(m, sizeof m, DEST "/exefs/main");
    uint8_t ia[0x20], ib[0x20];
    bool same = !game || !main_id(root, ia) || (main_id(DEST, ib) && !memcmp(ia, ib, sizeof ia));
    if (!same) rt_logf("[prepare] the copy is another version than the one in " DEST ": it is put in place again\n");
    if (same && access(m, R_OK) == 0 && is_dir(DEST "/romfs") && gamelib_present(DEST)) {
        progress(true, 1, "%s", setup_tr("Already built"));
        return 0;
    }
    if (!gamebuild_available())
        return failed("%s", setup_tr("The tools that build the game code (lasgen and zig) are missing from the program's "
                                    "folder: install the game again."));
    GList files = {0};
    char b[1024] = "";
    bool ok = check_copy(root, &files, b, sizeof b);
    int put = ok ? put_copy(root, &files, 0.01, 0.26, b, sizeof b) : 0;
    glist_free(&files);
    if (put < 0 || cancelled()) return 2;
    if (!ok || !put) return failed("%s", b);
    g_b0 = 0.30, g_b1 = 0.99;
    int jobs = build_jobs();
    progress(true, g_b0, setup_tr("Building the game code for this PC (%d compilers at a time)..."), jobs);
    GameBuildOpts o = {build_progress, jobs, build_cancelled};
    double t0 = now_s();
    char dest[PATH_MAX + 16];
    snprintf(dest, sizeof dest, "%s/" DEST, data);
    if (!gamebuild_run(dest, &o, b, sizeof b)) {
        if (cancelled()) return 2;  // (the pieces built so far stay: the next run goes on from them)
        return failed(setup_tr("The game code didn't build: %s%s"), build_reason(b),
                      gamebuild_killed() ? setup_tr(" (the system stopped a compiler: not enough memory; close other "
                                                    "programs and set it up again)") : "");
    }
    if (!gamelib_present(dest)) return failed(setup_tr("The game code was built but can't be found in %s."), dest);
    int s = (int)(now_s() - t0);
    fprintf(stderr, "[prepare] game code built in %d min %d s\n", s / 60, s % 60);
    progress(true, 1, "%s", setup_tr("Done"));
    return 0;
}

// ------------------------------------------------------------------ --prepare, for RecompLauncher
// Its setup screen reads the progress lines and shows the last lines printed: the reason last. Cancel ends this
// process and what it started, as before (the launcher ends the tree).
static void cli_progress(void *ud, double f, const char *text, int step) {
    (void)ud;
    rt_outf("progress %.3f %s\n", f, text);
    fflush(stdout);
    if (step) rt_logf("[prepare] %s\n", text);
}

static int failed_cli(const char *why) {
    rt_logf("[prepare] failed: %s\n", why);
    rt_outf("error: %s\n", why);
    fflush(stdout);
    return 1;
}

// --check-game=<folder> (tests): resolves the folder and runs the copy's exefs checks, prints the folder or the error;
// nothing is copied or built. Code 0 = OK
static int check_game_cli(const char *picked) {
    char root[PATH_MAX], why[1024] = "", p[PATH_MAX + 32];
    bool ok = copy_root(picked, root, sizeof root, why, sizeof why);
    if (!ok && !*why) snprintf(why, sizeof why, "The folder can't be found: %s", picked);
    if (ok && (ok = check_exefs(root, why, sizeof why))) {
        snprintf(p, sizeof p, "%s/romfs", root);
        if (!(ok = is_dir(p))) snprintf(why, sizeof why, "The romfs folder is missing next to exefs in %s.", root);
    }
    if (ok) rt_outf("ok: %s\n", root);
    else rt_outf("error: %s\n", why);
    fflush(stdout);
    return ok ? 0 : 1;
}

int prepare_posix(int argc, char **argv) {
    setvbuf(stderr, NULL, _IOLBF, 0);
    const char *game = NULL, *check = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "--game=", 7)) game = argv[i] + 7;
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strncmp(argv[i], "--check-game=", 13)) check = argv[i] + 13;
    }
    if (check) return check_game_cli(check);  // (a question: no log file, its output stays where it was)
    // (main() leaves before plat_init for --prepare, so the log was never opened: open it here, stderr only --
    // stdout carries the progress lines RecompLauncher reads, unchanged; from a terminal nothing changes)
    plat_log_to_file_keep_stdout();
    if (game && !*game) game = NULL;
    PrepareCb cb = {cli_progress};
    char why[1024] = "";
    int r = prepare_run(game, &cb, NULL, NULL, why, sizeof why);
    return r ? failed_cli(why) : 0;
}
#else
typedef int prepare_posix_unused;  // (Windows: plat_prepare, the installer)
#endif
