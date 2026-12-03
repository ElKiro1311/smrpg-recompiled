// (SMRPG) RecompLauncher's setup step on Linux (and macOS): "smrpg-recomp --prepare [--game=<the player's copy>]"
// (recomplauncher.json's prepare; on Windows plat_prepare hands it to the installer). It does what the installer does
// there, without a window:
//   1. checks the player's copy in full before writing anything: exefs/main is version 1.0.0, exefs/main.npdm is Super
//      Mario RPG's, exefs/sdk is there, and every RomFS file of 1.0.0 is there with its size;
//   2. puts its files into the data folder's extracted/ (hard links where the file system allows them, copies
//      otherwise; a file already there with its size stays; files that aren't the game's are left out);
//   3. builds the game code for this PC there (gamebuild_run: the generator and the zig compiler that ship with it).
// The data folder is RECOMPLAUNCHER_DATA under the launcher (runtime/paths.c), where the game reads it from too.
// Output, for the launcher's setup screen: "progress <0..1> <text>" lines, and when it fails the reason last, in words
// a player can act on, and exit code 1. "progress 1 Already built" when this version's game code is already there.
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
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "app_name.h"
#include "game_addresses.h"
#include "gamebuild.h"
#include "gamelib.h"
#include "paths.h"

#define GAME_TID 0x0100BC0018138000ull                         // Super Mario RPG
static const char GAME_BUILD_ID[] = "e968832cade2ad7cbd85b6c6dfe1d9c1";  // its exefs/main in 1.0.0
#define DEST "extracted"                                     // in the data folder (the working directory)

// ------------------------------------------------------------------ output
static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

// A progress line: a new step at once, the same step at most twice a second or every hundredth (as the installer)
static void progress(bool step, double f, const char *fmt, ...) {
    static double last_t = -10, last_f = -1;
    double t = now_s();
    if (!step && t - last_t < 0.5 && f - last_f < 0.01) return;
    last_t = t, last_f = f;
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    for (char *c = text; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';
    printf("progress %.3f %s\n", f < 0 ? 0 : f > 1 ? 1 : f, text);
    fflush(stdout);
    if (step) fprintf(stderr, "[prepare] %s\n", text);
}

// The reason it failed, last (the launcher shows the last lines printed); exit code 1
static int failed(const char *fmt, ...) {
    char text[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    fprintf(stderr, "[prepare] failed: %s\n", text);
    printf("error: %s\n", text);
    fflush(stdout);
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

// The copy's folder from what was picked: itself if it has exefs/; its extracted/ if it is an installation; the one
// above if it is exefs/ or romfs/ itself
static bool copy_root(const char *picked, char *out, size_t n) {
    char full[PATH_MAX], t[PATH_MAX + 32];
    if (!realpath(picked, full)) return false;
    snprintf(t, sizeof t, "%s/exefs", full);
    if (!is_dir(t)) {
        snprintf(t, sizeof t, "%s/" DEST "/exefs", full);
        char *s = strrchr(full, '/');
        if (is_dir(t)) strncat(full, "/" DEST, sizeof full - strlen(full) - 1);
        else if (s && s != full && (!strcmp(s + 1, "exefs") || !strcmp(s + 1, "romfs"))) *s = 0;
    }
    return (size_t)snprintf(out, n, "%s", full) < n;
}

// exefs/main (its build ID: 1.0.0), exefs/main.npdm (Super Mario RPG's title) and exefs/sdk
static bool check_exefs(const char *root, char *why, size_t n) {
    char p[PATH_MAX + 32];
    uint8_t nso[0x60];
    snprintf(p, sizeof p, "%s/exefs/main", root);
    if (!read_at(p, 0, nso, sizeof nso)) {
        snprintf(why, n, "There is no exefs/main in %s: choose the folder of your extracted copy of the game (the one "
                 "with exefs and romfs).", root);
        return false;
    }
    if (memcmp(nso, "NSO0", 4)) return snprintf(why, n, "The game's program (exefs/main) does not have the expected format."), false;
    char id[33];
    for (int i = 0; i < 16; i++) snprintf(id + 2 * i, 3, "%02x", nso[0x40 + i]);
    fprintf(stderr, "[prepare] exefs/main: build ID %s\n", id);
    if (strcmp(id, GAME_BUILD_ID)) {
        snprintf(why, n, "Your copy is another version of the game (build %.16s): " APP_NAME " only works with 1.0.0 "
                 "(build %.16s), the base game without updates.", id, GAME_BUILD_ID);
        return false;
    }
    uint8_t meta[0x80], aci[0x18];
    uint32_t aci_off = 0;
    snprintf(p, sizeof p, "%s/exefs/main.npdm", root);
    bool ok = read_at(p, 0, meta, sizeof meta) && !memcmp(meta, "META", 4);
    if (ok) memcpy(&aci_off, meta + 0x70, 4);
    ok = ok && aci_off && read_at(p, aci_off, aci, sizeof aci) && !memcmp(aci, "ACI0", 4);
    if (!ok) return snprintf(why, n, "exefs/main.npdm is missing or does not have the expected format: your copy is incomplete."), false;
    uint64_t tid;
    memcpy(&tid, aci + 0x10, 8);
    if (tid != GAME_TID) {
        snprintf(why, n, "That copy is not Super Mario RPG: its title is %016llX (Super Mario RPG's is %016llX).",
                 (unsigned long long)tid, (unsigned long long)GAME_TID);
        return false;
    }
    snprintf(p, sizeof p, "%s/exefs/sdk", root);
    struct stat st;
    if (stat(p, &st) != 0) return snprintf(why, n, "Your copy lacks exefs/sdk: it is incomplete."), false;
    return true;
}

typedef struct {
    const char *root;
    GameRomfsCheck *check;
    GList *files;
    int other;
    bool error;
} Walk;

// The RomFS files (rel: under romfs/, '/' separators) that are 1.0.0's; the others are left out
static void walk_romfs(Walk *w, const char *rel, int depth) {
    if (depth > 32 || w->error) return;
    char dir[PATH_MAX + 32];
    snprintf(dir, sizeof dir, "%s/romfs%s%s", w->root, *rel ? "/" : "", rel);
    DIR *d = opendir(dir);
    if (!d) {
        fprintf(stderr, "[prepare] %s could not be read: %s\n", dir, strerror(errno));
        w->error = true;
        return;
    }
    struct dirent *e;
    while (!w->error && (e = readdir(d))) {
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
                fprintf(stderr, "[prepare] RomFS: %s (%llu bytes) is not a file of 1.0.0: not used\n", r,
                        (unsigned long long)st.st_size);
            }
        }
    }
    closedir(d);
}

// Step 1: the copy, checked in full (without writing anything): what goes to extracted/
static bool check_copy(const char *root, GList *files, char *why, size_t n) {
    progress(true, 0.002, "Checking your copy of the game...");
    if (!check_exefs(root, why, n)) return false;
    char p[PATH_MAX + 32];
    snprintf(p, sizeof p, "%s/romfs", root);
    if (!is_dir(p)) {
        snprintf(why, n, "The romfs folder is missing next to exefs in %s: choose the folder of your extracted copy, "
                 "with both.", root);
        return false;
    }
    if (!game_version_select(root, why, n)) return false;  // (the address table, and the RomFS check's version)
    snprintf(p, sizeof p, "%s/exefs", root);
    DIR *d = opendir(p);
    if (!d) return snprintf(why, n, "%s could not be read (%s).", p, strerror(errno)), false;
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
    if (!ok) return snprintf(why, n, "Out of memory while checking your copy."), false;
    Walk w = {root, game_romfs_check_begin(game_version()), files, 0, false};
    if (!w.check) return snprintf(why, n, "Internal error: no RomFS file list for this version."), false;
    int before = files->n;
    walk_romfs(&w, "", 0);
    int missing = game_romfs_check_end(w.check);
    if (w.error) return snprintf(why, n, "Your copy of the game could not be read in %s/romfs (see the log).", root), false;
    fprintf(stderr, "[prepare] RomFS: %d of the game's files; %d that are not its own (not used); %.2f GB in total\n",
            files->n - before, w.other, files->bytes / 1e9);
    if (missing > 0) {
        snprintf(why, n, "The RomFS of your copy lacks %d of the game's files (or they have another size): it is "
                 "incomplete or it is not version 1.0.0. Put the whole of it in place again.", missing);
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
             "Putting your copy of the game in place (%.1f of %.1f GB)", c->done / 1e9, c->total / 1e9);
}

static bool copy_file(const char *src, const char *dst, CopyProg *c) {
    char tmp[PATH_MAX + 16];
    snprintf(tmp, sizeof tmp, "%s.part", dst);
    FILE *in = fopen(src, "rb"), *out = in ? fopen(tmp, "wb") : NULL;
    bool ok = in && out;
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
    }
    if (in) fclose(in);
    if (out && fclose(out) != 0) ok = false;
    if (ok && rename(tmp, dst) != 0) ok = false;
    if (!ok) remove(tmp);
    return ok;
}

// Step 2: the checked copy -> extracted/ (whatever is already there with its size stays: an earlier setup)
static bool put_copy(const char *root, const GList *files, double f0, double f1, char *why, size_t n) {
    if (!mkdirs(DEST)) return snprintf(why, n, "The folder %s could not be created (%s).", DEST, strerror(errno)), false;
    char a[PATH_MAX], b[PATH_MAX];
    if (realpath(root, a) && realpath(DEST, b) && !strcmp(a, b)) {
        progress(true, f1, "Your copy of the game is in place");  // (no --game: the copy kept by an earlier setup)
        return true;
    }
    progress(true, f0, "Putting your copy of the game in place...");
    CopyProg c = {0, files->bytes, f0, f1};
    bool link_ok = true, space_checked = false;
    int linked = 0, copied = 0, kept = 0;
    for (int i = 0; i < files->n; i++) {
        const GFile *g = &files->f[i];
        char src[PATH_MAX + 300], dst[PATH_MAX + 300];
        snprintf(src, sizeof src, "%s/%s", root, g->rel);
        snprintf(dst, sizeof dst, DEST "/%s", g->rel);
        struct stat ss, ds;
        if (stat(src, &ss) != 0) return snprintf(why, n, "%s could not be read (%s).", src, strerror(errno)), false;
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
        if (!dir_ok) return snprintf(why, n, "The folder for %s could not be created (%s).", dst, strerror(errno)), false;
        remove(dst);
        if (link_ok) {
            if (link(src, dst) == 0) {
                linked++, c.done += g->size;
                copy_status(&c);
                continue;
            }
            fprintf(stderr, "[prepare] no hard links from the copy to %s (%s): copying\n", DEST, strerror(errno));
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
                    snprintf(why, n, "Not enough free space: the game's files and its code need %.1f GB more on the "
                             "drive of %s (%.1f GB free). Free up some space and set it up again.", need / 1e9, where,
                             free_b / 1e9);
                    return false;
                }
            }
        }
        if (!copy_file(src, dst, &c)) return snprintf(why, n, "%s could not be copied to %s (%s).", src, dst, strerror(errno)), false;
        copied++;
    }
    fprintf(stderr, "[prepare] %s: %d files linked, %d copied, %d already there\n", DEST, linked, copied, kept);
    progress(true, f1, "Your copy of the game is in place");
    return true;
}

// ------------------------------------------------------------------ step 3: the game code
static double g_b0, g_b1;
static void build_progress(double f, const char *step) {
    static int last = -1;
    static char last_step[128];
    int k = (int)(f * 1000);
    bool new_step = strcmp(step, last_step) != 0;
    if (k == last && !new_step) return;
    last = k;
    snprintf(last_step, sizeof last_step, "%s", step);
    progress(new_step, g_b0 + (g_b1 - g_b0) * f, "Building the game code for this PC: %s", step);
}

static int build_jobs(void) {
    long cores = sysconf(_SC_NPROCESSORS_ONLN), pages = sysconf(_SC_PHYS_PAGES), psize = sysconf(_SC_PAGESIZE);
    int ram_gb = pages > 0 && psize > 0 ? (int)((double)pages * psize / (1 << 30)) : 4;
    int jobs = cores < 1 ? 1 : (int)cores;
    if (jobs > ram_gb - 2) jobs = ram_gb - 2 > 1 ? ram_gb - 2 : 1;  // (no more than the GB of RAM minus 2: the start screen's rule)
    const char *e = getenv("LARECOMP_BUILD_JOBS");
    if (e && atoi(e) > 0) jobs = atoi(e);
    return jobs;
}

int prepare_posix(int argc, char **argv) {
    setvbuf(stderr, NULL, _IOLBF, 0);
    const char *game = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "--game=", 7)) game = argv[i] + 7;
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
    }
    if (game && !*game) game = NULL;
    // the copy's path, before rt_paths_init makes the data folder the working directory
    static char root[PATH_MAX];
    if (game && !copy_root(game, root, sizeof root))
        return failed("The folder you chose for the game can't be found: %s", game);
    const char *rl = getenv("RECOMPLAUNCHER_DATA");
    if (rl && *rl == '/' && (!mkdirs(rl) || access(rl, W_OK) != 0))
        return failed(APP_NAME " can't write to its data folder, %s: check that it is yours and not read-only.", rl);
    rt_paths_init();  // (the data folder becomes the working directory: runtime/paths.c)
    char data[PATH_MAX];
    if (!getcwd(data, sizeof data)) snprintf(data, sizeof data, ".");
    fprintf(stderr, "[prepare] " APP_NAME " " APP_VERSION ": the copy %s, the data folder %s\n", game ? root : "(the one kept "
            "in " DEST ")", data);
    if (!game) {
        if (!is_dir(DEST "/exefs"))
            return failed("There is no copy of the game set up yet: choose your extracted copy of Super Mario RPG "
                          "(the folder with exefs and romfs).");
        snprintf(root, sizeof root, DEST);
    }
    // built already by this version for this PC (the same game code: a reinstall, a run with nothing new)
    char m[PATH_MAX + 32];
    snprintf(m, sizeof m, DEST "/exefs/main");
    if (access(m, R_OK) == 0 && is_dir(DEST "/romfs") && gamelib_present(DEST)) {
        progress(true, 1, "Already built");
        return 0;
    }
    if (!gamebuild_available())
        return failed("The tools that build the game code (lasgen and zig) are missing from the program's folder: "
                      "install the game again.");
    GList files = {0};
    char why[1024] = "";
    bool ok = check_copy(root, &files, why, sizeof why) && put_copy(root, &files, 0.01, 0.26, why, sizeof why);
    glist_free(&files);
    if (!ok) return failed("%s", why);
    g_b0 = 0.30, g_b1 = 0.99;
    int jobs = build_jobs();
    progress(true, g_b0, "Building the game code for this PC (%d compilers at a time)...", jobs);
    GameBuildOpts o = {build_progress, jobs, NULL};
    double t0 = now_s();
    char dest[PATH_MAX + 16];
    snprintf(dest, sizeof dest, "%s/" DEST, data);
    if (!gamebuild_run(dest, &o, why, sizeof why))
        return failed("The game code didn't build: %s%s", why,
                      gamebuild_killed() ? " (the system stopped a compiler: not enough memory; close other programs "
                                           "and set it up again)" : "");
    if (!gamelib_present(dest)) return failed("The game code was built but can't be found in %s.", dest);
    int s = (int)(now_s() - t0);
    fprintf(stderr, "[prepare] game code built in %d min %d s\n", s / 60, s % 60);
    progress(true, 1, "Done");
    return 0;
}
#else
typedef int prepare_posix_unused;  // (Windows: plat_prepare, the installer)
#endif
