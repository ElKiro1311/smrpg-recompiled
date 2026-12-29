// Builds the game code library on the player's machine (runtime/gamebuild.h).
#include "app_name.h"
#include "gamebuild.h"
#include "build_cache.h"

#include <dirent.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifndef _WIN32
#include <signal.h>
#else
#include <windows.h>  // (GlobalMemoryStatusEx: the free memory in gamebuild_context)
#endif

#include "mem_info.h"

#include "gamelib.h"
#include "paths.h"
#include "platform.h"
#include "rt.h"

// From the Makefile: the flags the game code is compiled and linked with (as `make` builds it in a source checkout)
#ifndef GAMELIB_CFLAGS
#define GAMELIB_CFLAGS "-O1 -fno-strict-aliasing -fvisibility=hidden"
#endif
#ifndef GAMELIB_SHARED
#define GAMELIB_SHARED "-shared"
#endif
#ifndef GAMELIB_BASE_ID
#define GAMELIB_BASE_ID "dev"
#endif

#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif

// ------------------------------------------------------------------ child processes
// Every one running, so that quitting mid-build ends them too (atexit) instead of leaving compilers behind.
#define MAX_PROCS 80
static pthread_mutex_t g_plock = PTHREAD_MUTEX_INITIALIZER;
static PlatProc g_procs[MAX_PROCS];
static int g_nprocs;
static bool g_quitting;

// The compilers, the generator and the linker write their .log files themselves: once they have ended, the player's
// name is taken out of them (log_redact.h). Not before: what the player reads of them keeps the real paths.
static char g_logs_dir[1100];
static void redact_logs(void) {
    DIR *d = g_logs_dir[0] ? opendir(g_logs_dir) : NULL;
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t n = strlen(e->d_name);
        char path[1400];
        if (n > 4 && !strcmp(e->d_name + n - 4, ".log") &&
            snprintf(path, sizeof path, "%s" SEP "%s", g_logs_dir, e->d_name) < (int)sizeof path)
            rt_redact_file(path);
    }
    if (d) closedir(d);
}

static void end_all(void) {
    pthread_mutex_lock(&g_plock);
    g_quitting = true;
    for (int i = 0; i < g_nprocs; i++) plat_proc_kill(g_procs[i]);
    g_nprocs = 0;
    pthread_mutex_unlock(&g_plock);
    redact_logs();
}

#if defined(__GNUC__) && !defined(__cplusplus)
#define GB_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define GB_PRINTF(a, b)
#endif
static void gb_log(const char *fmt, ...) GB_PRINTF(1, 2);  // (defined with gamebuild_context, below)

static PlatProc spawn_proc(char **argv, const char *log, bool generator) {
    pthread_mutex_lock(&g_plock);
    PlatProc p = 0;
    if (!g_quitting) {
#ifdef _WIN32
        // The generator runs with Control Flow Guard off even when Windows forces it on for every program (#337)
        if (generator) {
            unsigned long error = 0;
            p = plat_spawn_no_cfg((const char *const *)argv, log, false, &error);
            static bool told;
            if (p && !told) {
                told = true;
                if (!error) gb_log("generator started with Control Flow Guard off");
                else gb_log("generator started normally: Control Flow Guard could not be turned off for it (error %lu)", error);
            }
        } else
#endif
        p = plat_spawn((const char *const *)argv, log, false);
    }
    (void)generator;
    if (p && g_nprocs < MAX_PROCS) g_procs[g_nprocs++] = p;
    pthread_mutex_unlock(&g_plock);
    return p;
}
static PlatProc spawn(char **argv, const char *log) { return spawn_proc(argv, log, false); }

// plat_proc_wait without blocking, then forgotten once it has ended
static int finished(PlatProc p) {
    pthread_mutex_lock(&g_plock);
    int r = plat_proc_wait(p, false);
    if (r >= 0)
        for (int i = 0; i < g_nprocs; i++)
            if (g_procs[i] == p) { g_procs[i] = g_procs[--g_nprocs]; break; }
    pthread_mutex_unlock(&g_plock);
    return r;
}

static void stop(PlatProc p) {  // ends one that is still running, then forgotten
    pthread_mutex_lock(&g_plock);
    bool ours = false;
    for (int i = 0; i < g_nprocs; i++)
        if (g_procs[i] == p) { g_procs[i] = g_procs[--g_nprocs]; ours = true; break; }
    pthread_mutex_unlock(&g_plock);
    if (ours) plat_proc_kill(p);
}

static void sleep_ms(int ms) { plat_sleep_until_ns(plat_now_ns() + (uint64_t)ms * 1000000ull); }

// ------------------------------------------------------------------ the [gamebuild] log lines
// Every [gamebuild] line carries when it was written, how many compilers run at once and the memory free right
// now, so that a player's log alone says how long each part took and whether the machine ran out of memory
// (issue #39: a log whose first line alone had the time). run_build sets g_jobs; 0 = not known (before it).
static int g_jobs;

// "<when>, <jobs> jobs, <free> available" (jobs left out when unknown): MemAvailable on Linux, what Windows says
// is available; "free memory unknown" where neither tells it (macOS)
void gamebuild_context(char *out, size_t n, int jobs) {
    char when[32] = "";
    time_t t = time(NULL);
    struct tm tmv = {0};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tmv);
    long long free_mb = -1;
#ifdef _WIN32
    MEMORYSTATUSEX m = {sizeof m};
    if (GlobalMemoryStatusEx(&m)) free_mb = (long long)(m.ullAvailPhys >> 20);
#else
    int64_t v = mem_info_value("/proc/meminfo", "MemAvailable");
    if (v >= 0) free_mb = (long long)(v >> 20);
#endif
    char avail[48];
    if (free_mb >= 0) snprintf(avail, sizeof avail, "%lld MB available", free_mb);
    else snprintf(avail, sizeof avail, "free memory unknown");
    if (jobs > 0) snprintf(out, n, "%s, %d jobs, %s", when, jobs, avail);
    else snprintf(out, n, "%s, %s", when, avail);
}

static void gb_log(const char *fmt, ...) {
    char body[4096], ctx[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);
    gamebuild_context(ctx, sizeof ctx, g_jobs);
    LOG("[gamebuild] %s: %s\n", ctx, body);
}

// ------------------------------------------------------------------ argument lists
typedef struct { char **v; int n, cap; } Args;
static void add(Args *a, const char *s) {
    if (a->n + 2 > a->cap) {
        a->cap = a->cap ? a->cap * 2 : 32;
        a->v = (char **)realloc(a->v, sizeof *a->v * a->cap);
    }
    a->v[a->n++] = strdup(s);
    a->v[a->n] = NULL;
}
static void add_split(Args *a, const char *flags) {  // (space-separated, no quoting)
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", flags);
    for (char *t = strtok(buf, " "); t; t = strtok(NULL, " ")) add(a, t);
}
static void args_free(Args *a) {
    for (int i = 0; i < a->n; i++) free(a->v[i]);
    free(a->v);
    memset(a, 0, sizeof *a);
}

// ------------------------------------------------------------------ the tools
typedef struct {
    char gen[1100], gen_script[1100];  // generator: lasgen, or (source checkout) the venv's python + tools/gen.py
    char cc[1100];                     // compiler: zig (as `zig cc`), or LARECOMP_CC / clang
    bool zig;
    char inc[1100], entry[1100], hle[1100];  // headers the game code includes, tools/gamelib_entry.c, HLE names
    char overrides[1100];  // (SMRPG) tools/game_overrides.c: overridden game functions (linked first)
#ifdef _WIN32
    char implib[1100];  // the .exe's import library (the runtime functions the game code calls)
    char zig_rt[1100];  // the release's zig: its runtime built ahead of time (zig/rt, tools/zig_slim.sh), "" = none
#endif
} Tools;

static bool file_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0;
}

static bool find_tools(Tools *t) {
    memset(t, 0, sizeof *t);
    const char *e = getenv("LARECOMP_GEN");
    if (e && *e) snprintf(t->gen, sizeof t->gen, "%s", e);
    else if (!rt_resource("lasgen" SEP "lasgen" PLAT_EXE_SUFFIX, NULL, t->gen, sizeof t->gen) &&
             !(rt_resource(NULL, "tools/" PLAT_VENV_PYTHON, t->gen, sizeof t->gen) &&
               rt_resource(NULL, "tools/gen.py", t->gen_script, sizeof t->gen_script)))
        return false;
    e = getenv("LARECOMP_CC");
    if (e && *e) snprintf(t->cc, sizeof t->cc, "%s", e);
    else if (rt_resource("zig" SEP "zig" PLAT_EXE_SUFFIX, NULL, t->cc, sizeof t->cc)) t->zig = true;
#ifndef _WIN32
    else if (rt_dev_mode() && file_exists("/usr/bin/clang")) snprintf(t->cc, sizeof t->cc, "/usr/bin/clang");
#endif
    else return false;
    if (!rt_resource("gamelib-src" SEP "cpu.h", "runtime/cpu.h", t->inc, sizeof t->inc) ||
        !rt_resource("gamelib-src" SEP "gamelib_entry.c", "tools/gamelib_entry.c", t->entry, sizeof t->entry) ||
        !rt_resource("gamelib-src" SEP "hle_symbols.txt", "runtime/hle/hle_symbols.txt", t->hle, sizeof t->hle) ||
        !rt_resource("gamelib-src" SEP "game_overrides.c", "tools/game_overrides.c", t->overrides, sizeof t->overrides))
        return false;
    char *s = strrchr(t->inc, '/'), *b = strrchr(t->inc, '\\');
    if (b > s) s = b;
    if (s) *s = 0;
#ifdef _WIN32
    // (SMRPG) the import library of this port's executable (the name the game code loads it by)
    if (!rt_resource("smrpg-recomp.dll.a", "build/smrpg-recomp.dll.a", t->implib, sizeof t->implib)) return false;
    t->zig_rt[0] = 0;
    if (t->zig) {
        // (SMRPG) the slimmed-down zig, with its rt/ (tools/zig_slim.sh): the one that ships, next to the executable;
        // in a working copy, build/zig is the full one (no rt/) and the slimmed-down one is in build/zig-slim
        char rsp[1100];
        if (!rt_resource("zig" SEP "rt" SEP "link.rsp", NULL, rsp, sizeof rsp)) {
            if (!e && rt_resource(NULL, "build/zig-slim/rt/link.rsp", rsp, sizeof rsp))
                rt_resource(NULL, "build/zig-slim/zig" PLAT_EXE_SUFFIX, t->cc, sizeof t->cc);
            else rsp[0] = 0;
        }
        char *s = strrchr(rsp, '/'), *b = strrchr(rsp, '\\');
        if (b > s) s = b;
        if (s) *s = 0, snprintf(t->zig_rt, sizeof t->zig_rt, "%s", rsp);
        // without it the overrides cannot be linked (gamebuild_run): no tools, as gamebuild_available says
        if (!t->zig_rt[0]) return false;
    }
#endif
    return true;
}

bool gamebuild_available(void) {
    Tools t;
    return find_tools(&t);
}

// zig cc on Linux: an explicit target, so it uses its own glibc headers and stubs instead of looking for the system's
// (SteamOS and other systems without development packages have none: "failed to find libc installation", #181)
#if defined(__linux__) && defined(__x86_64__)
#define ZIG_TARGET "x86_64-linux-gnu"
#elif defined(__linux__) && defined(__aarch64__)
#define ZIG_TARGET "aarch64-linux-gnu"
#else
#define ZIG_TARGET ""
#endif

static void compiler(Args *a, const Tools *t) {
    add(a, t->cc);
    if (t->zig) add(a, "cc");
    if (t->zig && ZIG_TARGET[0]) add(a, "-target"), add(a, ZIG_TARGET);
}

// ------------------------------------------------------------------ generator progress (its log)
typedef struct {
    const char *name;
    char log[1100], out[1100];
    PlatProc p;
    int exit;                // -1 while running
    int files;               // chunk files written so far (complete)
    unsigned long long ci, n;  // functions written / all
} Gen;

static void read_gen_log(Gen *g) {
    FILE *f = fopen(g->log, "rb");
    if (!f) return;
    static char buf[1 << 16];
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    long from = size > (long)sizeof buf - 1 ? size - (long)sizeof buf + 1 : 0;
    fseek(f, from, SEEK_SET);
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    const char *last = NULL;
    for (const char *p = strstr(buf, ": progress "); p; p = strstr(p + 1, ": progress ")) last = p;
    unsigned long long ci, all;
    int files;
    if (last && sscanf(last, ": progress %llu/%llu files %d", &ci, &all, &files) == 3) {
        g->ci = ci, g->n = all;
        if (files > g->files) g->files = files;
    }
}

static void log_tail(const char *path, char *out, size_t n) {  // the last line of a log (an error message)
    out[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char buf[4096];
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, size > (long)sizeof buf - 1 ? size - (long)sizeof buf + 1 : 0, SEEK_SET);
    size_t k = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[k] = 0;
    while (k && (buf[k - 1] == '\n' || buf[k - 1] == '\r')) buf[--k] = 0;
    char *nl = strrchr(buf, '\n');
    snprintf(out, n, "%s", nl ? nl + 1 : buf);
}

// A helper that failed (plat_proc_wait's r != 0): its log's last line for our log, and how it ended when that says
// nothing or a signal ended it (the system killing it for memory writes nothing). A signal also gives the player why.
static bool g_killed, g_cfg_stopped;
static void helper_failed(const char *what, int r, const char *log, char *why, size_t why_size) {
    char last[300], how[120] = "";
    log_tail(log, last, sizeof last);
#ifndef _WIN32
    if (r > PLAT_PROC_SIGNALED) {
        int sig = r - PLAT_PROC_SIGNALED;
        if (sig == SIGKILL) {
            snprintf(how, sizeof how, "killed by signal %d (SIGKILL: likely out of memory)", sig);
            snprintf(why, why_size, "A build helper was killed by the system, likely out of memory.");
        } else {
            snprintf(how, sizeof how, "killed by signal %d (%s)", sig, strsignal(sig));
            snprintf(why, why_size, "A build helper crashed (signal %d).", sig);
        }
        g_killed = true;
    } else
#endif
#ifdef _WIN32
    if (r == PLAT_PROC_FAST_FAIL) {
        snprintf(how, sizeof how, "exit status 0xC0000409 (a security check stopped it)");
    } else
#endif
    if (!last[0]) {
        snprintf(how, sizeof how, "exit status %d", r);
    }
    gb_log("%s failed: %s%s%s", what, how, how[0] && last[0] ? ": " : "", last);
}

bool gamebuild_killed(void) { return g_killed; }
bool gamebuild_cfg_stopped(void) { return g_cfg_stopped; }

// ------------------------------------------------------------------ compiling
typedef struct {
    char src[1100], obj[1100], tmp[1100], log[1100], stem[64], source_hash[65];
    unsigned long long bytes;
} Unit;

typedef struct {
    Unit *u;
    int n, cap;
    // the ones not started yet, in the order they came: where each is in u, and its largest function
    int *waiting;
    unsigned long long *biggest;
    int nwait;
} Units;

// (issue #39) The slow files are those with one big function (gen.py gives a function over BIG_FUNCTION bytes of C a
// file of its own): up to half an hour each on a small machine, whatever their size. In the order the files come, the
// last of them started as the queue ran out and a few compilers finished them while the others stood idle. So those go
// first, the biggest first. The most memory goes to the biggest ones: from HEAVY_FUNCTION on a compiler can take up to
// 2.6 GB (below it, under 900 MB), so only so many of those run at once while there is something else to compile.
#define BIG_FUNCTION 100000
#define HEAVY_FUNCTION 500000

// (issue #39) Measured on 16 threads / 10 GB (13 jobs): jobs / 4 (3 at once) finished in 2445 s, while jobs / 3 (4)
// hit a 4126 s outlier on one file (4348 s total). A simulation alone is not enough to raise the cap.
int gamebuild_max_heavy(int jobs) { return jobs >= 8 ? jobs / 4 : 1; }

int gamebuild_pick(const unsigned long long *biggest, int n, int heavy, int max_heavy) {
    int big = -1, rest = -1, lightest = -1;  // the biggest allowed now; the first small one; the smallest heavy one
    for (int i = 0; i < n; i++) {
        if (biggest[i] <= BIG_FUNCTION) {
            if (rest < 0) rest = i;
        } else if (biggest[i] <= HEAVY_FUNCTION || heavy < max_heavy) {
            if (big < 0 || biggest[i] > biggest[big]) big = i;
        } else if (lightest < 0 || biggest[i] < biggest[lightest])
            lightest = i;
    }
    return big >= 0 ? big : rest >= 0 ? rest : lightest;
}

// The size of the largest function in a generated file (gen.py: "void f_...(Cpu *c) {" to a "}" at the start of a line).
// 0 for a file too small to hold a big one, which then isn't read.
static unsigned long long biggest_function(const char *path, unsigned long long bytes) {
    FILE *f = bytes > BIG_FUNCTION ? fopen(path, "rb") : NULL;
    if (!f) return 0;
    char line[512];
    unsigned long long biggest = 0, in = 0;  // in: bytes of the function being read, 0 outside one
    bool start = true;                       // (a line longer than the buffer comes in pieces)
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        bool first = start;
        start = n && line[n - 1] == '\n';
        if (in) {
            in += n;
            if (first && line[0] == '}') {
                if (in > biggest) biggest = in;
                in = 0;
            }
        } else if (first && !strncmp(line, "void ", 5) && strchr(line, '{'))  // (a prototype ends in ';')
            in = n;
    }
    fclose(f);
    return biggest;
}

static void add_unit(Units *us, const char *src, const char *work, const char *stem) {
    if (us->n == us->cap) {
        us->cap = us->cap ? us->cap * 2 : 64;
        us->u = (Unit *)realloc(us->u, sizeof *us->u * us->cap);
        us->waiting = (int *)realloc(us->waiting, sizeof *us->waiting * us->cap);
        us->biggest = (unsigned long long *)realloc(us->biggest, sizeof *us->biggest * us->cap);
    }
    Unit *u = &us->u[us->n++];
    snprintf(u->src, sizeof u->src, "%s", src);
    snprintf(u->obj, sizeof u->obj, "%s" SEP "%s.o", work, stem);
    snprintf(u->tmp, sizeof u->tmp, "%s" SEP "%s.o.tmp", work, stem);
    snprintf(u->stem, sizeof u->stem, "%s", stem);
    snprintf(u->log, sizeof u->log, "%s" SEP "%s.log", work, stem);
    struct stat st;
    u->bytes = stat(src, &st) == 0 ? (unsigned long long)st.st_size : 0;
    us->waiting[us->nwait] = us->n - 1;
    us->biggest[us->nwait++] = biggest_function(src, u->bytes);
}

// The flags the game code was built with (GAMELIB_CFLAGS, part of its id). zig cc reads -march=<cpu> with its own CPU
// names (x86_64_v3) and takes "-<feature>" off the end, so x86-64-v3 would be CPU "x86": the same CPU as -mcpu there.
static void add_cflags(Args *a, const Tools *t) {
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", GAMELIB_CFLAGS);
    for (char *f = strtok(buf, " "); f; f = strtok(NULL, " ")) {
        if (t->zig && !strncmp(f, "-march=", 7)) {
            char cpu[128];
            snprintf(cpu, sizeof cpu, "-mcpu=%s", f + 7);
            for (char *c = cpu + 6; *c; c++) if (*c == '-') *c = '_';
            add(a, cpu);
        } else if (t->zig && f[0] == '-' && f[1] == 'O') {
            // (SMRPG) `zig cc` takes -O1..-O3 as its ReleaseFast mode and passes -O2 to clang, with the frame pointer
            // in every function: the requested level, again at the end of what clang receives (the last one wins), and
            // no frame pointer, like `make` with clang -O1. Measured: main_189.c (one huge function) took ~18 min with
            // zig's -O2 and the whole build 20; this way, 170 s.
            add(a, f);
            add(a, "-Xclang");
            add(a, f);
            add(a, "-fomit-frame-pointer");
        } else {
            add(a, f);
        }
    }
    // No debug info (issue #39): `zig cc` adds DWARF to every object unless told not to, and nothing reads it - the game
    // code's frames are named from the function tables (dispatch.c rt_host_fn_name), and .eh_frame stays. In the Linux
    // library it was 1.1 GB of 1.4, about a fifth of the compile time and much of the compilers' memory. Not part of
    // GAMELIB_CFLAGS nor of the cache's key: the code does the same (in one function of the game the compiler swaps
    // two registers), and the pieces built before stay good.
    add(a, "-g0");
}

static char g_full_id[GAMELIB_FULL_ID_SIZE];  // this build's library id (gamelib_full_id): GAMELIB_ID-<build ID>

static PlatProc start_compile(const Tools *t, const Unit *u) {
    Args a = {0};
    compiler(&a, t);
    add_cflags(&a, t);
    char inc[1200];
    snprintf(inc, sizeof inc, "-I%s", t->inc);
    add(&a, inc);
    char id[GAMELIB_FULL_ID_SIZE + 32];
    snprintf(id, sizeof id, "-DGAMELIB_ID=\"%s\"", g_full_id);
    add(&a, id);
    add(&a, "-c");
    add(&a, u->src);
    add(&a, "-o");
    add(&a, u->tmp);
    PlatProc p = spawn(a.v, u->log);
    args_free(&a);
    return p;
}

// ------------------------------------------------------------------ how many compilers at once
// (issue #39) A thread and a free 768 MB each. Measured building the game's 1058 files with 13 compilers at once (16
// threads, 10 GB, -g0): half of them stay under 200 MB and 99% under 850 MB, one takes 2.6 GB, and all of them with
// the generator never passed 5.7 GB (some 450 MB a job) with jobs / 4; 6.0 GB with jobs / 3. A PC with the memory to spare gets as many as before.
#define JOB_BYTES (768ll << 20)

int gamebuild_jobs(int threads, long long ram_bytes, long long avail_bytes) {
    int ram_gb = ram_bytes > 0 ? (int)(ram_bytes >> 30) : 4;
    int jobs = threads < 1 ? 1 : threads;
    if (jobs > ram_gb - 2) jobs = ram_gb - 2 > 1 ? ram_gb - 2 : 1;
    if (avail_bytes > 0 && avail_bytes / JOB_BYTES < jobs) jobs = avail_bytes >= JOB_BYTES ? (int)(avail_bytes / JOB_BYTES) : 1;
    return jobs;
}

// "Compiling <done> of <total> files...": a rotating set of buffers, because one progress consumer (the start
// screen's, runtime/ui/launcher.mm) tells steps apart by pointer, as it could with string literals: the same
// counts hand back the same buffer, new counts another one
static char g_step_bufs[4][64];
static int g_step_cur, g_step_done = -1, g_step_total = -1;
static const char *compiling_step(int done, int total) {
    if (done != g_step_done || total != g_step_total) {
        g_step_done = done, g_step_total = total;
        g_step_cur = (g_step_cur + 1) & 3;
        snprintf(g_step_bufs[g_step_cur], sizeof g_step_bufs[g_step_cur], "Compiling %d of %d files...", done, total);
    }
    return g_step_bufs[g_step_cur];
}

// ------------------------------------------------------------------ the build
static bool run_build(const char *game_dir, const GameBuildOpts *o, char *why, size_t why_size) {
    uint64_t t0 = plat_now_ns();
    g_jobs = o->jobs;
    static bool registered;
    if (!registered) registered = true, atexit(end_all);
    g_killed = false, g_cfg_stopped = false;
    if (!gamelib_full_id(game_dir, g_full_id, sizeof g_full_id)) {
        snprintf(why, why_size, "the game files' exefs/main is missing or unreadable");
        return false;
    }
    Tools t;
    if (!find_tools(&t)) {
        snprintf(why, why_size, "the game code builder is missing from this copy of " APP_NAME "");
        return false;
    }
#ifdef _WIN32
    // (SMRPG) the overrides in game_overrides need linking with multiple definitions (the first one wins): `zig cc`
    // does not let that option through to the linker; the zig that ships (tools/zig_slim.sh) links with lld-link
    // directly
    if (t.zig && !t.zig_rt[0]) {
        snprintf(why, why_size, "the bundled compiler has no prebuilt runtime (zig/rt from tools/zig_slim.sh)");
        return false;
    }
#endif
    char work[1100], tmp[1100];
    snprintf(work, sizeof work, "%s" SEP ".gamebuild", game_dir);
    snprintf(tmp, sizeof tmp, "%s" SEP "%s.tmp", work, GAMELIB_NAME);
    char input_paths[6][1100], spec[4096];
    snprintf(input_paths[0], sizeof input_paths[0], "%s" SEP "exefs" SEP "main", game_dir);
    snprintf(input_paths[1], sizeof input_paths[1], "%s" SEP "exefs" SEP "sdk", game_dir);
    const char *headers[] = {"cpu.h", "simd.h", "simd_fp.h", "gamelib.h"};
    for (int i = 0; i < 4; ++i) snprintf(input_paths[i+2], sizeof input_paths[i+2], "%s" SEP "%s", t.inc, headers[i]);
    // Generator changes should rebuild only chunks whose C changed, as in the existing incremental builder.
    // Compiler/header/flag changes invalidate every object; entry always rebuilds because it embeds the library id.
    const char *inputs[] = {input_paths[2], input_paths[3], input_paths[4], input_paths[5], t.cc};
    // The compiler's contents identify it, so relocating the app does not discard reusable objects.
    // (SMRPG: "zig-O": the optimization level forced on zig, add_cflags; the earlier objects were -O2)
    snprintf(spec, sizeof spec, "LASBUILD3 zig-O\n%s\n%s\n%s\nzig=%d pointer=%d%s%s\n", GAMELIB_BASE_ID,
             GAMELIB_CFLAGS, GAMELIB_SHARED, t.zig, (int)sizeof(void *),  // (+ the Linux zig target: objects from
             t.zig && ZIG_TARGET[0] ? " target=" : "", t.zig ? ZIG_TARGET : "");  // before it are rebuilt once)
    if (o->progress) o->progress(0, "Checking completed build files...");
    bool resuming = build_cache_resumable(game_dir);  // (a cancelled or interrupted build; read before open marks this one)
    BuildCache *cache = build_cache_open(game_dir, spec, inputs, 5, why, why_size);
    if (!cache) return false;
    // an update keeps the last good build's objects (open drops them when compiler, headers or flags changed)
    bool update = false;
    if (!resuming) {
        char rp[1200];
        struct stat st;
        snprintf(rp, sizeof rp, "%s" SEP "gamelib_entry.receipt", work);
        update = stat(rp, &st) == 0;
    }
    const char *gen_inputs[5] = {input_paths[0], input_paths[1], t.gen, t.hle};
    int ngen = 4;
    if (t.gen_script[0]) gen_inputs[ngen++] = t.gen_script;
    if (!build_cache_prepare_generation(cache, GAMELIB_ID, gen_inputs, ngen, why, why_size)) {
        build_cache_failed(cache);
        build_cache_close(cache);
        return false;
    }
    if (t.zig) {  // keep its caches with this installation; the explicit Clear action removes them too
        char zc[1200];
        snprintf(zc, sizeof zc, "%s" SEP "zig-cache", work);
#ifdef _WIN32
        _putenv_s("ZIG_GLOBAL_CACHE_DIR", zc);
        _putenv_s("ZIG_LOCAL_CACHE_DIR", zc);
#else
        setenv("ZIG_GLOBAL_CACHE_DIR", zc, 1);
        setenv("ZIG_LOCAL_CACHE_DIR", zc, 1);
#endif
    }
    gb_log("generator %s%s%s, compiler %s%s, %d jobs", t.gen, t.gen_script[0] ? " " : "", t.gen_script,
           t.cc, t.zig ? " cc" : "", o->jobs);

    // 0. (SMRPG) game_overrides.c with this copy's addresses (gen.py --write-overrides: the same text for 1.0.0), compiled
    // in its place. Every time, also when the generated code is reused: it changes without the generator
    char overrides[1200];
    snprintf(overrides, sizeof overrides, "%s" SEP "game_overrides.c", work);
    {
        char olog[1200];
        snprintf(olog, sizeof olog, "%s" SEP "overrides.log", work);
        Args a = {0};
        add(&a, t.gen);
        if (t.gen_script[0]) add(&a, t.gen_script);
        add(&a, "--write-overrides");
        add(&a, t.overrides);
        add(&a, input_paths[0]);
        add(&a, overrides);
        PlatProc p = spawn_proc(a.v, olog, true);
        args_free(&a);
        int r = -1;
        bool cancelled = false;
        while (p && (r = finished(p)) < 0) {
            if (o->cancelled && o->cancelled()) { stop(p); cancelled = true; break; }
            sleep_ms(20);
        }
        if (cancelled || r != 0) {
            if (cancelled) {
                snprintf(why, why_size, "Compilation cancelled. Completed files are kept for Resume.");
            } else {
                snprintf(why, why_size, "the game code couldn't be prepared");
                if (p) helper_failed("game_overrides", r, olog, why, why_size);
                else gb_log("game_overrides failed: the generator didn't start");
                build_cache_failed(cache);
            }
            build_cache_close(cache);
            gb_log("%s in %.0fs", cancelled ? "cancelled" : "failed", (double)(plat_now_ns() - t0) / 1e9);
            return false;
        }
    }

    // 1. the generator, both modules at once; their finished files are compiled while it goes on
    Gen gens[2] = {{.name = "main"}, {.name = "sdk"}};
    static const char *const base[2] = {"0x7000000000", "0x7005000000"};  // (SMRPG: rt.h SDK_BASE)
    bool ok = true;
    for (int i = 0; i < 2 && ok; i++) {
        Gen *g = &gens[i];
        g->exit = -1;
        snprintf(g->log, sizeof g->log, "%s" SEP "gen_%s.log", work, g->name);
        snprintf(g->out, sizeof g->out, "%s" SEP "%s", work, g->name);
        if (build_cache_generation(cache, g->name, &g->files)) {
            g->exit = 0;
            gb_log("reused generated %s: %d chunks", g->name, g->files);
            continue;
        }
        char nso[1100];
        snprintf(nso, sizeof nso, "%s" SEP "exefs" SEP "%s", game_dir, g->name);
        Args a = {0};
        add(&a, t.gen);
        if (t.gen_script[0]) add(&a, t.gen_script);
        add(&a, g->name);
        add(&a, nso);
        add(&a, base[i]);
        add(&a, g->out);
        if (i == 1) { add(&a, "--hle"); add(&a, t.hle); }
        g->p = spawn_proc(a.v, g->log, true);
        args_free(&a);
        if (!g->p) { snprintf(why, why_size, "the game code builder didn't start"); ok = false; }
    }

    Units units = {0};
    int queued[2] = {0, 0};  // chunk files of each module put in units so far
    bool tables[2] = {false, false};
    int jobs = o->jobs < 1 ? 1 : o->jobs > 64 ? 64 : o->jobs;
    struct { PlatProc p; int unit; bool heavy; } run[64];
    int nrun = 0, heavy = 0, max_heavy = gamebuild_max_heavy(jobs);  // (gamebuild_pick)
    int reused = 0, compiled = 0;
    unsigned long long done_bytes = 0;
    double shown = 0;
    {
        add_unit(&units, t.entry, work, "gamelib_entry");
        // (SMRPG) the overrides, ahead of all the generated code in the link: with multiple definitions of a function,
        // the linker keeps the first one (like the Makefile: game_overrides.o first)
        add_unit(&units, overrides, work, "game_overrides");
    }
    while (ok) {
        if (o->cancelled && o->cancelled()) {
            snprintf(why, why_size, "Compilation cancelled. Completed files are kept for Resume."); ok = false; break;
        }
        // generator progress, newly finished files
        bool gens_done = true;
        double gen_frac = 0;
        unsigned long long written = 0;
        for (int i = 0; i < 2; i++) {
            Gen *g = &gens[i];
            if (g->exit < 0) {
                read_gen_log(g);
                int r = finished(g->p);
                if (r >= 0) {
                    g->exit = r;
                    read_gen_log(g);
                    if (r != 0) {
                        char what[64];
                        snprintf(what, sizeof what, "generator (%s)", g->name);
                        snprintf(why, why_size, "the game code couldn't be prepared");
                        helper_failed(what, r, g->log, why, why_size);
#ifdef _WIN32
                        if (r == PLAT_PROC_FAST_FAIL) g_cfg_stopped = true;  // (#337)
#endif
                        ok = false;
                    } else if (!build_cache_save_generation(cache, g->name, g->files, why, why_size)) {
                        ok = false;
                    }
                }
            }
            if (g->exit != 0) gens_done = false;
            for (; queued[i] < g->files; queued[i]++) {
                char src[1100], stem[64];
                snprintf(stem, sizeof stem, "%s_%03d", g->name, queued[i]);
                snprintf(src, sizeof src, "%s" SEP "%s.c", g->out, stem);
                add_unit(&units, src, work, stem);
            }
            if (g->exit == 0 && !tables[i]) {
                char src[1100], stem[64];
                snprintf(stem, sizeof stem, "%s_table", g->name);
                snprintf(src, sizeof src, "%s" SEP "%s.c", g->out, stem);
                add_unit(&units, src, work, stem);
                tables[i] = true;
            }
            gen_frac += g->exit == 0 ? 0.5 : g->n ? 0.5 * (double)g->ci / (double)g->n : 0;
        }
        if (!ok) break;
        for (int k = 0; k < units.n; k++) written += units.u[k].bytes;

        // compiles
        while (nrun < jobs && units.nwait) {
            int w = gamebuild_pick(units.biggest, units.nwait, heavy, max_heavy);
            int i = units.waiting[w];
            bool is_heavy = units.biggest[w] > HEAVY_FUNCTION;
            --units.nwait;  // taken out of the queue (the rest keep their order)
            memmove(units.waiting + w, units.waiting + w + 1, sizeof *units.waiting * (units.nwait - w));
            memmove(units.biggest + w, units.biggest + w + 1, sizeof *units.biggest * (units.nwait - w));
            Unit *u = &units.u[i];
            int cached = build_cache_object(cache, u->stem, u->src, u->source_hash);
            if (cached < 0) { snprintf(why, why_size, "A generated source file is missing or unreadable."); ok = false; break; }
            if (cached && i != 0) { done_bytes += u->bytes; ++reused; continue; }  // (0, the entry: always built)
            PlatProc p = start_compile(&t, u);
            if (!p) { snprintf(why, why_size, "the compiler didn't start"); ok = false; break; }
            run[nrun].p = p, run[nrun].unit = i, run[nrun].heavy = is_heavy;
            heavy += is_heavy;
            nrun++;
        }
        for (int k = 0; k < nrun; k++) {
            int r = finished(run[k].p);
            if (r < 0) continue;
            Unit *u = &units.u[run[k].unit];
            if (r != 0) {
                char what[1200];
                snprintf(what, sizeof what, "compiling %s", u->src);
                snprintf(why, why_size, "the game code didn't compile");
                helper_failed(what, r, u->log, why, why_size);
                ok = false;
            } else if (!build_cache_save_object(cache, u->stem, u->src, u->source_hash, why, why_size)) {
                ok = false;
            } else {
                ++compiled;
            }
            done_bytes += u->bytes;
            heavy -= run[k].heavy;
            run[k--] = run[--nrun];
        }
        if (!ok) break;
        if (gens_done && !units.nwait && nrun == 0) break;

        // progress: the generator's share (its functions written), the compiler's (bytes of C compiled, of an
        // estimate of all of it while the generator still writes)
        double est_total = gens_done ? (double)written : gen_frac > 0.02 ? (double)written / gen_frac : 0;
        double comp_frac = est_total > 0 ? (double)done_bytes / est_total : 0;
        if (comp_frac > 1) comp_frac = 1;
        if (gens_done && units.n) {
            // (SMRPG) bytes are misleading: the big functions, one per file, take much longer per byte (with them
            // last, as before gamebuild_pick, the bar sat at 88% for half the compilation): half bytes, half files
            comp_frac = 0.5 * comp_frac + 0.5 * (double)(reused + compiled) / (double)units.n;
        }
        // (an update that keeps the last build's pieces compiles little: generating the C is most of its time)
        double f = update ? 0.85 * gen_frac + 0.1 * comp_frac : 0.2 * gen_frac + 0.75 * comp_frac;
        double secs = (double)(plat_now_ns() - t0) / 1e9;
        if (gen_frac == 0) f = 0.05 * (secs / (secs + 20));  // (the generator's first pass: no count yet)
        if (f > shown) shown = f;
        if (o->progress) {
            // (issue #39) the step says how many files are done of how many (the bar alone sat at 95% for an hour
            // on the last big ones); while the generator still writes, that total is the files queued so far
            const char *step = gen_frac < 1 && !gens_done && units.n <= 2 ? "Reading the game code..."
                             : units.n > 0 ? compiling_step(reused + compiled, units.n)
                             : resuming ? "Resuming compilation..." : "Recompiling...";
            o->progress(shown, step);
        }
        sleep_ms(50);
    }
    for (int k = 0; k < nrun; k++) stop(run[k].p);  // (a failure: the rest is of no use - the failure shows at once)
    for (int i = 0; i < 2; i++)
        if (gens[i].p && gens[i].exit < 0) stop(gens[i].p);

    // 2. link
    double link_secs = -1;  // (its time, for the [gamebuild] lines; -1: the link never ran)
    if (ok) {
        if (o->progress) o->progress(shown > 0.95 ? shown : 0.95, "Linking...");
        uint64_t link_t0 = plat_now_ns();
        char rsp[1100], log[1100];
        snprintf(rsp, sizeof rsp, "%s" SEP "link.rsp", work);
        snprintf(log, sizeof log, "%s" SEP "link.log", work);
        FILE *f = fopen(rsp, "wb");
        if (f) {
            for (int k = 0; k < units.n; k++) {  // (forward slashes: the response file's backslashes are escapes)
                fputc('"', f);
                for (const char *c = units.u[k].obj; *c; c++) fputc(*c == '\\' ? '/' : *c, f);
                fputs("\"\n", f);
            }
            fclose(f);
        }
        Args a = {0};
        char at[1200];
        snprintf(at, sizeof at, "@%s", rsp);
#ifdef _WIN32
        if (t.zig_rt[0]) {  // the linker itself, with the runtime built ahead of time (its flags and libraries: link.rsp)
            char opt[1200];
            add(&a, t.cc);
            add(&a, "lld-link");
            snprintf(opt, sizeof opt, "@%s" SEP "link.rsp", t.zig_rt);
            add(&a, opt);
            snprintf(opt, sizeof opt, "-LIBPATH:%s", t.zig_rt);
            add(&a, opt);
            snprintf(opt, sizeof opt, "-OUT:%s", tmp);
            add(&a, opt);
            add(&a, "-FORCE:MULTIPLE");  // (SMRPG: game_overrides, the first definition)
            add(&a, at);
            add(&a, t.implib);
        } else
#endif
        {
#ifdef __linux__
            if (t.zig) {
                // (SMRPG) zig cc's own option parser refuses --allow-multiple-definition (as -Wl; -z muldefs is dropped
                // with a warning): zig's LLD itself, as zig cc runs it for a -shared link (ZIG_VERBOSE_LINK=1), without
                // the C library - the game code's calls into it and into the runtime resolve against the program's
                // own when it loads the library (the program is linked with -rdynamic) - and that option, as the
                // Android port does
                add(&a, t.cc);
                add(&a, "ld.lld");
                add_split(&a, "--error-limit=0 --build-id=none --eh-frame-hdr -z now -z relro -shared");
#ifdef __aarch64__
                add_split(&a, "-m aarch64linux");
#else
                add_split(&a, "-m elf_x86_64");
#endif
                add(&a, "--allow-multiple-definition");  // (SMRPG: game_overrides, the first definition)
            } else
#endif
            {
                compiler(&a, &t);
                add_split(&a, GAMELIB_SHARED);
                add(&a, "-Wl,--allow-multiple-definition");  // (SMRPG: game_overrides, the first definition)
            }
            add(&a, "-o");
            add(&a, tmp);
            add(&a, at);
#ifdef _WIN32
            add(&a, t.implib);
#endif
        }
        PlatProc p = f ? spawn(a.v, log) : 0;
        args_free(&a);
        int r = p ? -1 : 255;
        while (p && (r = finished(p)) < 0) {
            if (o->cancelled && o->cancelled()) { stop(p); r = 130; break; }
            sleep_ms(50);
        }
        link_secs = (double)(plat_now_ns() - link_t0) / 1e9;
        if (r == 130) {
            gb_log("linking cancelled");
            snprintf(why, why_size, "Compilation cancelled. Completed files are kept for Resume.");
            ok = false;
        } else if (!p) {
            gb_log("linking failed: the linker didn't start");
            snprintf(why, why_size, "the game code didn't link");
            ok = false;
        } else if (r != 0) {
            snprintf(why, why_size, "the game code didn't link");
            helper_failed("linking", r, log, why, why_size);
            ok = false;
        }
    }
    if (ok) ok = build_cache_publish(cache, GAMELIB_NAME, g_full_id, why, why_size);
    bool cancelled = !ok && o->cancelled && o->cancelled();
    if (!ok && !cancelled) build_cache_failed(cache);
    free(units.u);
    free(units.waiting);
    free(units.biggest);
    build_cache_close(cache);
    gb_log("reused %d objects, compiled %d objects", reused, compiled);
    if (link_secs >= 0) gb_log("%s in %.0fs (link %.1fs)", ok ? "done" : cancelled ? "cancelled" : "failed", (double)(plat_now_ns() - t0) / 1e9, link_secs);
    else gb_log("%s in %.0fs (link not run)", ok ? "done" : cancelled ? "cancelled" : "failed", (double)(plat_now_ns() - t0) / 1e9);
    if (ok && o->progress) o->progress(1, "Linking...");
    return ok;
}

bool gamebuild_run(const char *game_dir, const GameBuildOpts *o, char *why, size_t why_size) {
    snprintf(g_logs_dir, sizeof g_logs_dir, "%s" SEP ".gamebuild", game_dir);
    redact_logs();  // (left by a build that was cut short)
    bool ok = run_build(game_dir, o, why, why_size);
    redact_logs();
    return ok;
}
