// Slow-frame log: see slowframe.h.
#include "slowframe.h"

#include <ctype.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform.h"
#include "../rt.h"
#ifdef _WIN32
#include <windows.h>
#endif

#define ADD(v, n) __atomic_fetch_add(&(v), (n), __ATOMIC_RELAXED)
#define GET(v) __atomic_load_n(&(v), __ATOMIC_RELAXED)

static uint64_t n_pipes, pipe_ns, n_hits, n_progs, prog_ns, n_tr, tr_ns, n_uploads, upload_bytes, n_hashes;
static uint64_t n_disk, disk_ns, disk_bytes, n_img, img_ns, n_ut, ut_ns;
static uint64_t n_save, save_ns, n_snd, snd_ns, n_vid, vid_ns;
static uint64_t screen_ns, n_blocked;

void slow_note_build(const char *what, uint64_t ns) {
    if (!strncmp(what, "pipeline", 8)) ADD(n_pipes, 1), ADD(pipe_ns, ns);
    else ADD(n_progs, 1), ADD(prog_ns, ns);
}
void slow_note_cache_hit(void) { ADD(n_hits, 1); }
void slow_note_upload(uint64_t bytes) { ADD(n_uploads, 1), ADD(upload_bytes, bytes); }
void slow_note_full_hash(void) { ADD(n_hashes, 1); }
void slow_note_disk_read(uint64_t ns, uint64_t bytes) { ADD(n_disk, 1), ADD(disk_ns, ns), ADD(disk_bytes, bytes); }
void slow_note_create_image(uint64_t ns) { ADD(n_img, 1), ADD(img_ns, ns); }
void slow_note_upload_texture(uint64_t ns) { ADD(n_ut, 1), ADD(ut_ns, ns); }
void slow_note_save_commit(uint64_t ns) { ADD(n_save, 1), ADD(save_ns, ns); }
void slow_note_sound_open(uint64_t ns) { ADD(n_snd, 1), ADD(snd_ns, ns); }
void slow_note_video_open(uint64_t ns) { ADD(n_vid, 1), ADD(vid_ns, ns); }
ShaderInfo *slow_translate(const uint8_t *code, size_t max_size, int stage, const ShaderKey *key) {
    uint64_t t0 = plat_now_ns();
    ShaderInfo *r = maxwell_translate(code, max_size, stage, key);
    ADD(n_tr, 1), ADD(tr_ns, plat_now_ns() - t0);
    return r;
}

// ---- where the game is: the map's scene and the battle
static char scene[40] = "-", place[2][64] = {"-", "-"};  // (two: the render thread reads while the game thread writes)
static int place_at, battle;
static uint64_t scene_at;  // the last scene load asked for (0: none yet)

const char *slow_place(void) { return place[__atomic_load_n(&place_at, __ATOMIC_ACQUIRE)]; }

static void place_update(void) {
    char p[64];
    if (battle) snprintf(p, sizeof p, "%s/battle-%d", scene, battle);
    else snprintf(p, sizeof p, "%s", scene);
    if (!strcmp(p, slow_place())) return;
    int i = !place_at;
    memcpy(place[i], p, sizeof p);
    __atomic_store_n(&place_at, i, __ATOMIC_RELEASE);
    LOG("[scene] %s\n", p);
}

void slow_note_scene(const char *path, uint64_t now) {
    const char *c = strrchr(path, '/');
    c = c ? c + 1 : path;
    char name[sizeof scene];
    size_t n = 0;
    for (; *c && strcmp(c, ".unity") && n < sizeof name - 1; c++)  // (one word: log_triage.py reads "level <word>")
        name[n++] = isalnum((unsigned char)*c) || *c == '_' || *c == '-' || *c == '.' ? *c : '_';
    name[n] = 0;
    if (!n) return;
    scene_at = now;
    // (loaded over the map, which stays: battle backgrounds, the root scene and two menus)
    if (!strncmp(name, "btl", 3) || !strcmp(name, "game") || !strcmp(name, "monsterbook") || !strcmp(name, "soundplayer"))
        return;
    memcpy(scene, name, n + 1);
    battle = 0;
    place_update();
}

void slow_note_battle(int encounter) {
    if (encounter <= 0) return;
    battle = encounter;
    place_update();
}

void slow_note_gc(uint64_t ns, const char *who) {
    LOG("[gc] %llu ms (%s)\n", (unsigned long long)((ns + 500000) / 1000000), who);
}

void slow_note_screen_wait(uint64_t ns) {
    ADD(screen_ns, ns);
    if (ns > 30000000) ADD(n_blocked, 1);
}

typedef struct {
    uint64_t pipes, pipe_ns, hits, progs, prog_ns, tr, tr_ns, uploads, up_bytes, hashes, imports, submits, wait_ns, rcpu, gcpu;
    uint64_t screen, present;  // (waits for the window's image, time inside the present call)
    uint64_t rqw, blocked;     // (the game thread's own: waits for the render thread, vsync / pacer waits)
    uint64_t disk_n, disk_ns, disk_bytes, img_n, img_ns, ut_n, ut_ns, save_n, save_ns, snd_n, snd_ns, vid_n, vid_ns;
} Snap;

static void snap(Snap *s, uint64_t gcpu) {
    extern uint64_t rq_render_cpu_ns(void);
    s->pipes = GET(n_pipes), s->pipe_ns = GET(pipe_ns), s->hits = GET(n_hits);
    s->progs = GET(n_progs), s->prog_ns = GET(prog_ns);
    s->tr = GET(n_tr), s->tr_ns = GET(tr_ns);
    s->uploads = GET(n_uploads), s->up_bytes = GET(upload_bytes), s->hashes = GET(n_hashes);
    s->disk_n = GET(n_disk), s->disk_ns = GET(disk_ns), s->disk_bytes = GET(disk_bytes);
    s->img_n = GET(n_img), s->img_ns = GET(img_ns), s->ut_n = GET(n_ut), s->ut_ns = GET(ut_ns);
    s->save_n = GET(n_save), s->save_ns = GET(save_ns), s->snd_n = GET(n_snd), s->snd_ns = GET(snd_ns);
    s->vid_n = GET(n_vid), s->vid_ns = GET(vid_ns);
    renderer_slow_counters(&s->submits, &s->wait_ns, &s->present, &s->imports);
    s->screen = GET(screen_ns);
    s->rcpu = rq_render_cpu_ns();
    s->gcpu = gcpu;
    extern __thread uint64_t g_rq_wait_ns, g_blocked_ns;  // (rqueue.c, kernel.c: this thread's)
    s->rqw = g_rq_wait_ns, s->blocked = g_blocked_ns;
}

static uint64_t d(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }  // (a backend total reset at a reboot: 0)

const char *slow_screen_text(void) {
    static uint64_t last_screen, last_present, last_blocked;
    static char text[96];
    uint64_t submits, wait, present, imports, screen = GET(screen_ns), blocked = GET(n_blocked);
    renderer_slow_counters(&submits, &wait, &present, &imports);
    snprintf(text, sizeof text, ", screen wait %.0fms, present %.0fms, acquire blocked %llu", d(screen, last_screen) / 1e6,
             d(present, last_present) / 1e6, (unsigned long long)d(blocked, last_blocked));
    last_screen = screen, last_present = present, last_blocked = blocked;
    return text;
}

// ---- who used the CPU: read on a thread of the log's own
// Asking for ~30 threads' CPU times takes about 0.01 ms, but 1 time in 100 0.04 ms or more (measured), too much for the
// frame's thread. It only hands each frame over; this thread, woken right then, reads the times since the frame before
// and, for a slow frame, puts them into its line and writes it. With every core busy it may get there frames later:
// the line then says over how many ("threads (over 3 frames)").
#define LINE_BYTES 1536
static pthread_mutex_t reader_lock = PTHREAD_MUTEX_INITIALIZER;
static char waiting_line[LINE_BYTES];
static int waiting_at;              // (where in it the threads go; 0: no line waiting)
static uint64_t handed, read_upto;  // frames handed over (reader_lock), and read
#ifdef _WIN32
static HANDLE wake;  // (an event: waking a thread through a winpthreads condition variable costs far more at times)
#else
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
#endif

static void write_line(const char *line, int at, const SlowThread *top, int n, uint64_t frames) {
    char who[256] = "", head[48] = ", threads: ";
    if (frames > 1) snprintf(head, sizeof head, ", threads (over %llu frames): ", (unsigned long long)frames);
    int k = 0;
    for (int i = 0; i < n; i++)
        k += snprintf(who + k, sizeof who - k, "%s%s %.0f ms", i ? ", " : head, top[i].name, top[i].ns / 1e6);
    LOG("%.*s%s%s\n", at, line, who, line + at);
}

static void *reader(void *arg) {
    (void)arg;
    static char line[LINE_BYTES];
#ifdef _WIN32
    // (no wake-up boost: with it Windows may run this thread at once in the frame thread's place, and the frame pays for
    // the read after all - 1 wake in 100 over 0.05 ms, hundreds of ms with every core busy; without: 0.02 ms, measured)
    SetThreadPriorityBoost(GetCurrentThread(), TRUE);
#endif
    for (;;) {
#ifdef _WIN32
        WaitForSingleObject(wake, INFINITE);
        pthread_mutex_lock(&reader_lock);
#else
        pthread_mutex_lock(&reader_lock);
        while (handed == read_upto) pthread_cond_wait(&wake, &reader_lock);
#endif
        uint64_t upto = handed;
        int at = waiting_at;
        if (at) memcpy(line, waiting_line, sizeof line), waiting_at = 0;
        pthread_mutex_unlock(&reader_lock);
        if (upto == read_upto) continue;  // (woken for a frame already read)
        SlowThread top[3];
        int n = kernel_top_threads(top, 3);
        if (at) write_line(line, at, top, n, upto - read_upto);
        __atomic_store_n(&read_upto, upto, __ATOMIC_RELEASE);
    }
    return NULL;
}

static bool reader_start(void) {
#ifdef _WIN32
    wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!wake) return false;
#endif
    pthread_t t;
    if (pthread_create(&t, NULL, reader, NULL)) return false;
    pthread_detach(t);
    return true;
}

// (the game thread, every frame) line: this frame's [slow] line, the threads to go at `at`; at 0: no line
static void hand_over(const char *line, int at) {
    static int on = -1;
    if (on < 0) on = reader_start();
    if (!on) {
        if (at) LOG("%s\n", line);
        return;
    }
    pthread_mutex_lock(&reader_lock);
    if (at) {
        // (the reader hasn't taken the slow frame before: that line goes without its threads)
        if (waiting_at) LOG("%s\n", waiting_line);
        memcpy(waiting_line, line, strlen(line) + 1);
        waiting_at = at;
    }
    handed++;
    pthread_mutex_unlock(&reader_lock);
#ifdef _WIN32
    SetEvent(wake);
#else
    pthread_cond_signal(&wake);
#endif
}

void slow_flush(void) {
    while (__atomic_load_n(&read_upto, __ATOMIC_ACQUIRE) < handed) sched_yield();  // (a 1 ms sleep is 15 on Windows)
}

#define LOAD_NS 2000000000ull       // a scene load: its next 2 s are loading / fading in (measured: up to ~1 s)
#define LOAD_LIMIT_NS 50000000ull   // during those, a frame this slow is a slow one
#define WINDOW_NS 60000000000ull    // the rate limit's period
#define LINES_PER_WINDOW 20
#define EXTRA_LOG_NS 5000000ull     // (the added counters: only reported above 5 ms)

static bool stopped;  // (slow_note_stopped: the same thread)
void slow_note_stopped(void) { stopped = true; }
bool slow_scene_loading(uint64_t now) { return scene_at && now - scene_at < LOAD_NS; }

void slow_frame_present(uint64_t now, uint64_t gcpu) {
    static bool fighting;
    extern bool rt_battle_vsync_60(void);  // (hle/battle_rate.c: true while a battle lasts)
    bool in_battle = rt_battle_vsync_60();
    if (fighting && !in_battle && battle) battle = 0, place_update();
    fighting = in_battle;
    static int64_t forced = -2;  // LARECOMP_SLOW_FRAME_MS in ns (-1: not set; 0: off)
    if (forced == -2) {
        const char *e = getenv("LARECOMP_SLOW_FRAME_MS");
        forced = e ? atoll(e) * 1000000ll : -1;
        if (e && forced < 0) forced = 0;
    }
    if (!forced) return;
    static uint64_t last, win_start, win_lines, win_busy, win_load;
    static Snap prev;
    Snap cur;
    snap(&cur, gcpu);
    char b[LINE_BYTES];
    int threads_at = 0;  // (a [slow] line: where the threads go, added by the log's thread)
    uint64_t gap = last && !stopped ? now - last : 0;  // (not the frame the settings panel was open in)
    last = now, stopped = false;
    if (win_start && now - win_start >= WINDOW_NS) {
        if (win_busy || win_load) {
            char s[160] = "";
            if (win_busy) snprintf(s, sizeof s, "%llu past the limit of %d lines", (unsigned long long)win_busy, LINES_PER_WINDOW);
            if (win_load)
                snprintf(s + strlen(s), sizeof s - strlen(s), "%s%llu during loads", win_busy ? ", " : "", (unsigned long long)win_load);
            LOG("[slow] %llu more slow frame%s in the last minute, not logged (%s)\n", (unsigned long long)(win_busy + win_load),
                win_busy + win_load == 1 ? "" : "s", s);
        }
        win_start = win_lines = win_busy = win_load = 0;
    }
    extern volatile uint64_t g_vsync_period_ns;  // (hle/vi.c: the frame time aimed at; 0 before the first vsync)
    uint64_t target = g_vsync_period_ns ? g_vsync_period_ns : 16666667;
    bool load = !scene_at || now - scene_at < LOAD_NS;
    uint64_t limit = forced > 0 ? (uint64_t)forced : load ? LOAD_LIMIT_NS : target + target / 2;
    if (gap > limit) {
        if (!win_start) win_start = now;
        if (win_lines >= LINES_PER_WINDOW) {
            if (load) win_load++;
            else win_busy++;
        } else {
            win_lines++;
            extern uint64_t renderer_present_count(void);
            int n = snprintf(b, sizeof b, "[slow] frame %llu %llu ms in %s%s:", (unsigned long long)renderer_present_count(),
                             (unsigned long long)(gap / 1000000), slow_place(), load ? " (load)" : "");
            const char *sep = " ";
#define PART(...) do { if (n < (int)sizeof b) n += snprintf(b + n, sizeof b - n, __VA_ARGS__); sep = ", "; } while (0)
            uint64_t v = d(cur.pipes, prev.pipes), hits = d(cur.hits, prev.hits);
            if (v) {
                PART("%s%llu pipeline%s built (%.0f ms", sep, (unsigned long long)v, v == 1 ? "" : "s", d(cur.pipe_ns, prev.pipe_ns) / 1e6);
                if (hits) PART(", %llu from cache", (unsigned long long)hits);
                PART(")");
            }
            if ((v = d(cur.progs, prev.progs)))
                PART("%s%llu program%s compiled (%.0f ms)", sep, (unsigned long long)v, v == 1 ? "" : "s", d(cur.prog_ns, prev.prog_ns) / 1e6);
            if ((v = d(cur.tr, prev.tr)))
                PART("%s%llu shader%s translated (%.0f ms)", sep, (unsigned long long)v, v == 1 ? "" : "s", d(cur.tr_ns, prev.tr_ns) / 1e6);
            if ((v = d(cur.uploads, prev.uploads))) {
                uint64_t by = d(cur.up_bytes, prev.up_bytes);
                if (by < 1048576) PART("%s%llu texture upload%s %llu KB", sep, (unsigned long long)v, v == 1 ? "" : "s", (unsigned long long)(by + 1023) / 1024);
                else PART("%s%llu texture upload%s %.1f MB", sep, (unsigned long long)v, v == 1 ? "" : "s", by / 1048576.0);
            }
            if ((v = d(cur.hashes, prev.hashes))) PART("%s%llu full texture hash%s", sep, (unsigned long long)v, v == 1 ? "" : "es");
            if ((v = d(cur.imports, prev.imports))) PART("%s%llu heap import%s", sep, (unsigned long long)v, v == 1 ? "" : "s");
            v = d(cur.submits, prev.submits);
            PART("%s%llu submission%s", sep, (unsigned long long)v, v == 1 ? "" : "s");
            PART("%sgpu wait %.0f ms", sep, d(cur.wait_ns, prev.wait_ns) / 1e6);
            PART("%sscreen wait %.0f ms", sep, d(cur.screen, prev.screen) / 1e6);
            // (render cpu 0: no render thread - that work is the game thread's)
            if (prev.rcpu) PART("%srender cpu %.0f ms", sep, d(cur.rcpu, prev.rcpu) / 1e6);
            PART("%sgame cpu %.0f ms", sep, d(cur.gcpu, prev.gcpu) / 1e6);
            threads_at = n < (int)sizeof b ? n : (int)sizeof b - 1;
            // where the rest went: this thread waiting for the render thread, for a vsync / the pacer; the present call;
            // and the longest wait the render thread itself reported (rqueue.c rq_watch: nextDrawable, a GPU wait)
            PART("%squeue wait %.0f ms", sep, d(cur.rqw, prev.rqw) / 1e6);
            PART("%svsync/pace wait %.0f ms", sep, d(cur.blocked, prev.blocked) / 1e6);
            PART("%spresent %.0f ms", sep, d(cur.present, prev.present) / 1e6);
            extern uint64_t rq_render_longest(const char **what);
            const char *rw = NULL;
            uint64_t rwn = rq_render_longest(&rw);
            if (rw && rwn >= 5000000) PART("%srender thread longest: %s %.0f ms", sep, rw, rwn / 1e6);
            uint64_t ev = d(cur.disk_ns, prev.disk_ns);
            if (ev >= EXTRA_LOG_NS)
                PART("%sdisk read %.0f ms (%.1f MB, %llu read%s)", sep, ev / 1e6, d(cur.disk_bytes, prev.disk_bytes) / 1048576.0,
                     (unsigned long long)d(cur.disk_n, prev.disk_n), d(cur.disk_n, prev.disk_n) == 1 ? "" : "s");
            if ((ev = d(cur.img_ns, prev.img_ns)) >= EXTRA_LOG_NS)
                PART("%screate image %.0f ms (%llu)", sep, ev / 1e6, (unsigned long long)d(cur.img_n, prev.img_n));
            if ((ev = d(cur.ut_ns, prev.ut_ns)) >= EXTRA_LOG_NS)
                PART("%stexture upload %.0f ms (%llu)", sep, ev / 1e6, (unsigned long long)d(cur.ut_n, prev.ut_n));
            if ((ev = d(cur.save_ns, prev.save_ns)) >= EXTRA_LOG_NS)
                PART("%ssave commit %.0f ms (%llu)", sep, ev / 1e6, (unsigned long long)d(cur.save_n, prev.save_n));
            if ((ev = d(cur.snd_ns, prev.snd_ns)) >= EXTRA_LOG_NS)
                PART("%ssound decoder %.0f ms (%llu)", sep, ev / 1e6, (unsigned long long)d(cur.snd_n, prev.snd_n));
            if ((ev = d(cur.vid_ns, prev.vid_ns)) >= EXTRA_LOG_NS)
                PART("%svideo decoder %.0f ms (%llu)", sep, ev / 1e6, (unsigned long long)d(cur.vid_n, prev.vid_n));
#undef PART
        }
    }
    hand_over(b, threads_at);  // (every frame: the threads' times are read between one frame and the next)
    prev = cur;
}
