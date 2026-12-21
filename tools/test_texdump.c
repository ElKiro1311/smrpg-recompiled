// Test for the texture dump (runtime/nvn/vulkan/texpack.c): the dump runs on a background thread now, so
// texpack_dump_rgba() returns at once, the queue is bounded, files appear whole or not at all, and quitting
// drains the queue for a bounded time. Built by tools/test_texdump.sh, which provides the fakes around
// texpack.c (the settings switches and the data root) and compiles the queue cap / exit wait in.
//
// Scenarios (argv[1]): "main" (40 big textures, the duplicate, quit with pending work), "small" (a tiny
// queue, with the dump thread parked by the test hook: overflow without a race, then saved on the next
// load), "marks" (two keys in the same mark slot: a failed save unmarks only its own key), "bigquit"
// (quitting with a 4096x4096 save in flight), "off" (dumping off: no folder, no thread), "race", "many"
// and "wlock" (the dump thread parked inside its write, write lock held: the main thread must still
// enqueue 200 textures without waiting for the release).
// Exit code 0 = pass; every check prints its own line. Everything is written under argv[2] (build/).

#include <SDL3/SDL.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "test_texdump.h"  // (the test's own header: the dump entry points)

// The fakes around runtime/nvn/vulkan/texpack.c (compiled with the game's include paths and
// -DSDL_MAIN_HANDLED): settings switches, data root, log, and vk_save_png. The root and the dump switch come
// from the environment (TEXDUMP_TESTROOT, TEXDUMP_DUMP), set per scenario by the script.
static const char *fake_root(void) {
    const char *r = getenv("TEXDUMP_TESTROOT");
    return r && *r ? r : ".";
}
int settings_tex_dump(void) {
    const char *d = getenv("TEXDUMP_DUMP");
    return d && *d ? atoi(d) : 1;
}
int settings_tex_pack(void) { return 0; }
const char *rt_data_root(void) { return fake_root(); }
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
void rt_fatal_msg(const char *fmt, ...) { (void)fmt; abort(); }
void rt_fatal_trace(void) { abort(); }
// (device.c's vk_save_png, byte for byte in behaviour: a surface over the caller's pixels, SDL_SavePNG, but
//  without the per-file line: the test saves dozens, and its own checks print what matters)
void vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    SDL_Surface *s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, (void *)rgba, (int)w * 4);
    if (!s || !SDL_SavePNG(s, path)) fprintf(stderr, "[vk] saving %s failed: %s\n", path, SDL_GetError());
    SDL_DestroySurface(s);
}

static int fails;
#define CHECK(cond, ...) do { \
    if (cond) { printf("  ok: "); printf(__VA_ARGS__); printf("\n"); } \
    else { printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); fails++; } \
} while (0)

static char g_root[1024];

static void noise(uint8_t *px, size_t n, uint32_t seed) {
    uint32_t s = seed ? seed : 1;
    for (size_t i = 0; i < n; i++) {
        s = s * 1664525u + 1013904223u;
        px[i] = (uint8_t)(s >> 24);
    }
}

// A game-like texture: a smooth gradient plus noise in 16x16 blocks (plus a whisper per pixel). Pure
// per-pixel noise would make this test measure the compressor instead of the queue, and on a loaded
// machine it pushed the drain past the one minute this test is allowed; the game's textures are not
// white noise either. The queue behaviour being tested is the same.
static void texture(uint8_t *px, uint32_t w, uint32_t h, uint32_t seed) {
    uint32_t s = seed ? seed : 1;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *p = px + ((size_t)y * w + x) * 4;
            s = s * 1664525u + 1013904223u;
            uint32_t bn = seed ^ (x >> 4) * 374761393u ^ (y >> 4) * 668265263u;
            bn = (bn ^ (bn >> 13)) * 1274126177u;
            uint32_t n = (bn >> 24) % 26 + ((s >> 24) & 3);  // (block noise up to 25, per-pixel up to 3)
            p[0] = (uint8_t)((x * 255 / (w ? w : 1) + n) & 0xff);
            p[1] = (uint8_t)((y * 255 / (h ? h : 1) + n) & 0xff);
            p[2] = (uint8_t)(((x + y) * 255 / ((w + h) ? w + h : 1) + n) & 0xff);
            p[3] = 255;
        }
}

static uint64_t now_ms(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

// The PNG at path, read back as RGBA8 (ABGR8888 in memory, like texpack_load); NULL if it does not load.
static uint8_t *read_png(const char *path, uint32_t *w, uint32_t *h) {
    SDL_Surface *s = SDL_LoadPNG(path);
    if (!s) return NULL;
    SDL_Surface *c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_ABGR8888);
    SDL_DestroySurface(s);
    if (!c) return NULL;
    uint8_t *px = malloc((size_t)c->w * c->h * 4);
    if (px)
        for (int y = 0; y < c->h; y++)
            memcpy(px + (size_t)y * c->w * 4, (uint8_t *)c->pixels + (size_t)y * c->pitch, (size_t)c->w * 4);
    *w = (uint32_t)c->w;
    *h = (uint32_t)c->h;
    SDL_DestroySurface(c);
    return px;
}

static bool path_exists(const char *p) {
    SDL_PathInfo pi;
    return SDL_GetPathInfo(p, &pi) && pi.type == SDL_PATHTYPE_FILE;
}

static void tex_path(char *out, size_t cap, uint64_t key, uint32_t w, uint32_t h) {
    snprintf(out, cap, "%s/textures-dump/%016llx_%ux%u_rgba8.png", g_root,
             (unsigned long long)key, w, h);
}

struct Count { const char *suffix; int n, tmp; };
static SDL_EnumerationResult count_cb(void *ud, const char *dir, const char *name) {
    struct Count *c = ud;
    size_t n = strlen(name), s = strlen(c->suffix);
    if (n >= s && !strcmp(name + n - s, c->suffix)) c->n++;
    if (strstr(name, ".tmp.")) c->tmp++;
    (void)dir;
    return SDL_ENUM_CONTINUE;
}

// Number of "*.png" in <root>/textures-dump (0 if the folder is not there); *tmp_left counts ".tmp." leftovers.
static int count_pngs(int *tmp_left) {
    if (tmp_left) *tmp_left = 0;
    char dir[1100];
    struct Count c = {".png", 0, 0};
    snprintf(dir, sizeof dir, "%s/textures-dump/", g_root);
    if (!SDL_EnumerateDirectory(dir, count_cb, &c)) return 0;
    if (tmp_left) *tmp_left = c.tmp;
    return c.n;
}

bool texdump_thread_alive(void);   // (texpack.c: 1 while the dump thread runs)
bool texdump_queue_idle(void);     // (texpack.c: 1 when nothing is queued or being saved)

// (after a timed-out quit the dump thread is left to discard its in-memory save and leave on its own:
//  poll for that instead of looking once)
static bool wait_thread_dead(uint64_t ms) {
    uint64_t t0 = now_ms();
    while (texdump_thread_alive() && now_ms() - t0 < ms) SDL_Delay(5);
    return !texdump_thread_alive();
}

static bool wait_idle(uint64_t ms) {
    uint64_t t0 = now_ms();
    while (!texdump_queue_idle() && now_ms() - t0 < ms) SDL_Delay(5);
    return texdump_queue_idle();
}

static int scenario_main(void) {
    const uint32_t W = 2048, H = 2048;   // (the synchronous reference below)
    size_t bytes = (size_t)W * H * 4;
    uint8_t *px = malloc(bytes);
    if (!px) { printf("  FAIL: no memory\n"); return 1; }

    // (1) the old synchronous cost, measured plainly with the same PNG writer the game uses
    {
        texture(px, W, H, 7001);
        char p[1100];
        tex_path(p, sizeof p, 0x0bad0001ull, W, H);
        SDL_CreateDirectory(g_root);
        char dumpdir[1100];
        snprintf(dumpdir, sizeof dumpdir, "%s/textures-dump", g_root);
        SDL_CreateDirectory(dumpdir);
        uint64_t t0 = now_ms();
        SDL_Surface *s = SDL_CreateSurfaceFrom((int)W, (int)H, SDL_PIXELFORMAT_ABGR8888, px, (int)W * 4);
        bool ok = s && SDL_SavePNG(s, p);
        SDL_DestroySurface(s);
        uint64_t ms = now_ms() - t0;
        CHECK(ok, "the direct PNG write (the old cost on the loading thread) works");
        printf("       -> saving one 2048x2048 noise texture took %llu ms synchronously (the old way)\n",
               (unsigned long long)ms);
        SDL_RemovePath(p);
    }

    // (2) 40 textures of 2048x2048 with noise: every call returns at once, and at the end every file is there,
    //     pixel-exact. They are enqueued in two batches so the 512 MB queue cap is not what stops the first ones
    //     (40 x 16 MiB would not all fit at once), while each call itself is still just the copy.
    {
        const uint32_t TW = 2048, TH = 2048;
        uint64_t worst = 0, total = 0;
        int fast = 0, slow = 0;
        for (int i = 0; i < 40; i++) {
            texture(px, TW, TH, 1000 + (uint32_t)i);
            uint64_t t0 = now_ms();
            texpack_dump_rgba(0x1000ull + (uint64_t)i, px, TW, TH, 0x25);
            uint64_t dt = now_ms() - t0;
            total += dt;
            if (dt > worst) worst = dt;
            if (dt < 40) fast++;
            else { slow++; printf("       -> call %d took %llu ms\n", i, (unsigned long long)dt); }
            if (i == 19) {  // (let the background thread finish this batch before the next)
                uint64_t w0 = now_ms();
                while (!texdump_queue_idle() && now_ms() - w0 < 45000) SDL_Delay(5);
                CHECK(texdump_queue_idle(), "the first batch drained before the second (%llu ms)", (unsigned long long)(now_ms() - w0));
            }
        }
        printf("       -> 40 enqueues of 2048x2048: worst call %llu ms, total %llu ms (a 16 MiB copy each)\n",
               (unsigned long long)worst, (unsigned long long)total);
        // (the 40 ms limit also has to hold on a loaded Windows, so it is counted statistically: more
        //  than 5 calls over 40 ms per 1.000 is a failure; the worst call is always printed. The allowance
        //  is rounded up to whole calls: in 40 calls 5 per 1.000 is a fifth of a call, and allowing zero
        //  would fail the test whenever the loaded machine preempts one 16 MiB copy (the copy itself is
        //  outside every lock), which is not the queue blocking. The real blocking failure -- an enqueue
        //  waiting on the disk write -- is caught deterministically by the "wlock" scenario.)
        int allowed40 = (5 * 40 + 999) / 1000;
        CHECK(slow <= allowed40,
              "dump calls return promptly: %d/40 under 40 ms, %d over 40 ms (allowed %d = 5 per 1000, "
              "rounded up to whole calls), worst %llu ms, total %llu ms",
              fast, slow, allowed40, (unsigned long long)worst, (unsigned long long)total);

        uint64_t t0 = now_ms();
        while (!texdump_queue_idle() && now_ms() - t0 < 45000) SDL_Delay(5);
        uint64_t drain = now_ms() - t0;
        printf("       -> the queue drained in %llu ms on the background thread\n", (unsigned long long)drain);
        CHECK(drain < 45000, "the queue drained within the test's one minute");

        int good = 0;
        for (int i = 0; i < 40; i++) {
            texture(px, TW, TH, 1000 + (uint32_t)i);
            char p[1100];
            tex_path(p, sizeof p, 0x1000ull + (uint64_t)i, TW, TH);
            uint32_t w = 0, h = 0;
            uint8_t *got = read_png(p, &w, &h);
            if (got && w == TW && h == TH && !memcmp(got, px, (size_t)TW * TH * 4)) good++;
            free(got);
        }
        CHECK(good == 40, "all 40 PNGs are there and pixel-exact (%d/40)", good);
    }

    // (3) the same texture again: one file, with the first pixels
    {
        const uint32_t TW = 2048, TH = 2048;
        char p[1100];
        tex_path(p, sizeof p, 0x1000ull, TW, TH);
        noise(px, (size_t)TW * TH * 4, 9999);
        texpack_dump_rgba(0x1000ull, px, TW, TH, 0x25);  // (different pixels, same key: must be ignored)
        SDL_Delay(300);
        uint32_t w = 0, h = 0;
        uint8_t *got = read_png(p, &w, &h);
        texture(px, TW, TH, 1000);
        CHECK(got && !memcmp(got, px, (size_t)TW * TH * 4), "a repeated texture gives one file, with the first pixels");
        free(got);
        int tmp = 0;
        int npng = count_pngs(&tmp);
        CHECK(npng == 40 && tmp == 0, "still 40 PNGs and no temporaries (pngs=%d, tmp=%d)", npng, tmp);
    }

    // (4) quitting with work pending: bounded, and nothing half-written
    {
        const uint32_t TW = 2048, TH = 2048;  // (big enough that six of them take longer than the exit wait)
        for (int i = 0; i < 6; i++) {
            texture(px, TW, TH, 5000 + (uint32_t)i);
            texpack_dump_rgba(0x2000ull + (uint64_t)i, px, TW, TH, 0x25);
        }
        uint64_t t0 = now_ms();
        texpack_dump_quit();
        uint64_t dt = now_ms() - t0;
        CHECK(dt < 4000, "quitting with pending work took %llu ms (< 4000)", (unsigned long long)dt);
        int tmp = 0;
        count_pngs(&tmp);
        CHECK(tmp == 0, "no temporaries left after quitting (tmp=%d)", tmp);
        int present = 0, exact = 0;
        for (int i = 0; i < 6; i++) {
            char p[1100];
            tex_path(p, sizeof p, 0x2000ull + (uint64_t)i, TW, TH);
            if (!path_exists(p)) continue;
            present++;
            texture(px, TW, TH, 5000 + (uint32_t)i);
            uint32_t w = 0, h = 0;
            uint8_t *got = read_png(p, &w, &h);
            if (got && w == TW && h == TH && !memcmp(got, px, bytes)) exact++;
            free(got);
        }
        printf("       -> of the 6 pending, %d were saved inside the quit wait\n", present);
        CHECK(present >= 1, "quitting saved what fit in the wait (%d of the 6)", present);
        CHECK(exact == present, "no broken PNG after quitting (%d saved, %d pixel-exact)", present, exact);
        CHECK(wait_thread_dead(10000), "the dump thread stopped at quit");
    }

    free(px);
    return fails != 0;
}

static int scenario_small(void) {
    // (compiled with a queue cap smaller than two 1024x1024 textures: 6 MiB vs 4 MiB each. Deterministic,
    //  no race with the dump thread: the test hook parks the thread on a tiny "blocking" texture before it
    //  saves anything, so the queue cannot drain while KA and KB are enqueued. KA fits behind the blocking
    //  texture, KB does not fit behind KA, is not marked, and is saved when it loads again after release.)
    const uint32_t W = 1024, H = 1024;
    size_t bytes = (size_t)W * H * 4;
    uint8_t *a = malloc(bytes), *b = malloc(bytes);
    uint8_t tap[16 * 16 * 4];
    if (!a || !b) { printf("  FAIL: no memory\n"); return 1; }
    texture(a, W, H, 42);
    texture(b, W, H, 43);
    memset(tap, 0x42, sizeof tap);
    const uint64_t KTAP = 0xc000ull, KA = 0xa000ull, KB = 0xb000ull;

    texdump_test_hold(true);
    texpack_dump_rgba(KTAP, tap, 16, 16, 0x25);
    uint64_t t0 = now_ms();
    while (!texdump_test_parked() && now_ms() - t0 < 10000) SDL_Delay(2);
    CHECK(texdump_test_parked(), "the blocking texture is parked inside the dump thread (before any save)");

    t0 = now_ms();
    texpack_dump_rgba(KA, a, W, H, 0x25);
    uint64_t dt1 = now_ms() - t0;
    t0 = now_ms();
    texpack_dump_rgba(KB, b, W, H, 0x25);
    uint64_t dt2 = now_ms() - t0;
    printf("       -> with the thread parked and the queue at its cap: calls %llu ms and %llu ms\n",
           (unsigned long long)dt1, (unsigned long long)dt2);
    CHECK(dt1 < 40 && dt2 < 40, "neither call waited for the queue");

    texdump_test_hold(false);
    CHECK(wait_idle(30000), "the queue drained after releasing the thread");

    char pa[1100], pb[1100], pt[1100];
    tex_path(pa, sizeof pa, KA, W, H);
    tex_path(pb, sizeof pb, KB, W, H);
    tex_path(pt, sizeof pt, KTAP, 16, 16);
    CHECK(path_exists(pt), "the blocking texture was saved");
    uint32_t w = 0, h = 0;
    uint8_t *got = read_png(pa, &w, &h);
    CHECK(got && w == W && h == H && !memcmp(got, a, bytes), "the first texture was saved, pixel-exact");
    free(got);
    CHECK(!path_exists(pb), "the texture that did not fit was not saved, nor marked");

    texpack_dump_rgba(KB, b, W, H, 0x25);  // (the next load: the queue has room now)
    CHECK(wait_idle(30000), "the queue drained after re-enqueueing the texture that did not fit");
    got = read_png(pb, &w, &h);
    CHECK(got && w == W && h == H && !memcmp(got, b, bytes), "saved on the next load, pixel-exact");
    free(got);

    t0 = now_ms();
    texpack_dump_quit();
    uint64_t dt = now_ms() - t0;
    CHECK(dt < 4000, "quit is quick too (%llu ms)", (unsigned long long)dt);
    int tmp = 0;
    count_pngs(&tmp);
    CHECK(tmp == 0, "no temporaries (tmp=%d)", tmp);
    free(a);
    free(b);
    return fails != 0;
}

// (texpack.c's fmix64, copied: the mark table's home slot is fmix64(key) & 65535)
static uint64_t test_fmix64(uint64_t h) {
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

static int scenario_marks(void) {
    // (two keys with the same home slot in the mark table: when the second one's save fails, only its own
    //  mark may go. The failure is a directory sitting where its PNG should go, so the rename fails. The
    //  first key must stay marked (a re-enqueue with other pixels changes nothing) and the failed one must
    //  be saved on the next load once the directory is gone.)
    const uint32_t W = 64, H = 64;
    size_t bytes = (size_t)W * H * 4;
    uint8_t *good = malloc(bytes), *bad = malloc(bytes), *other = malloc(bytes);
    if (!good || !bad || !other) { printf("  FAIL: no memory\n"); return 1; }
    texture(good, W, H, 11);
    texture(bad, W, H, 22);
    texture(other, W, H, 33);
    const uint64_t kgood = 0x9000ull;
    uint64_t kbad = kgood + 1;
    while ((test_fmix64(kbad) & 65535) != (test_fmix64(kgood) & 65535)) kbad++;
    printf("       -> keys %016llx and %016llx share mark slot %llu\n", (unsigned long long)kgood,
           (unsigned long long)kbad, (unsigned long long)(test_fmix64(kgood) & 65535));

    char pg[1100], pb[1100];
    tex_path(pg, sizeof pg, kgood, W, H);
    tex_path(pb, sizeof pb, kbad, W, H);
    char dumpdir[1100];
    snprintf(dumpdir, sizeof dumpdir, "%s/textures-dump", g_root);
    SDL_CreateDirectory(g_root);
    SDL_CreateDirectory(dumpdir);
    CHECK(SDL_CreateDirectory(pb), "a directory blocks the second texture's PNG path (its save will fail)");

    texpack_dump_rgba(kgood, good, W, H, 0x25);
    texpack_dump_rgba(kbad, bad, W, H, 0x25);
    CHECK(wait_idle(30000), "the queue drained (one save failed)");

    uint32_t w = 0, h = 0;
    uint8_t *got = read_png(pg, &w, &h);
    CHECK(got && w == W && h == H && !memcmp(got, good, bytes), "the first texture was saved, pixel-exact");
    free(got);
    CHECK(!path_exists(pb), "the blocked texture has no PNG (its save failed)");

    texpack_dump_rgba(kgood, other, W, H, 0x25);  // (different pixels, same key: ignored only if still marked)
    CHECK(wait_idle(30000), "the queue drained after re-enqueueing the first key");
    got = read_png(pg, &w, &h);
    CHECK(got && !memcmp(got, good, bytes), "the first key stayed marked after the other save failed");
    free(got);

    CHECK(SDL_RemovePath(pb), "the blocking directory was removed");
    texpack_dump_rgba(kbad, bad, W, H, 0x25);  // (unmarked by its failed save: tried again now)
    CHECK(wait_idle(30000), "the queue drained after re-enqueueing the texture whose save failed");
    got = read_png(pb, &w, &h);
    CHECK(got && w == W && h == H && !memcmp(got, bad, bytes),
          "the texture whose save failed was unmarked and saved on the next load, pixel-exact");
    free(got);

    texpack_dump_quit();
    int tmp = 0;
    count_pngs(&tmp);
    CHECK(tmp == 0, "no temporaries (tmp=%d)", tmp);
    free(good);
    free(bad);
    free(other);
    return fails != 0;
}

static int scenario_bigquit(void) {
    // (one 4096x4096 noise texture, quit at once: if its compression does not fit in the 3 s quit wait it
    //  is discarded in memory -- quitting stays under 3.5 s either way and no temporary or broken PNG is
    //  left; if it does fit, the PNG that remains must be pixel-exact)
    const uint32_t W = 4096, H = 4096;
    size_t bytes = (size_t)W * H * 4;
    uint8_t *px = malloc(bytes);
    if (!px) { printf("  FAIL: no memory\n"); return 1; }
    noise(px, bytes, 4242);
    texpack_dump_rgba(0x7000ull, px, W, H, 0x25);
    uint64_t t0 = now_ms();
    texpack_dump_quit();
    uint64_t dt = now_ms() - t0;
    CHECK(dt < 3500, "quitting with a 4096x4096 save in flight took %llu ms (< 3500)", (unsigned long long)dt);
    CHECK(wait_thread_dead(20000), "the dump thread left after discarding its in-memory save");
    int tmp = 0;
    count_pngs(&tmp);
    CHECK(tmp == 0, "no temporaries after quitting (tmp=%d)", tmp);
    char p[1100];
    tex_path(p, sizeof p, 0x7000ull, W, H);
    if (!path_exists(p)) {
        printf("       -> the 4096x4096 texture was discarded whole (nothing half-written)\n");
    } else {
        uint32_t w = 0, h = 0;
        uint8_t *got = read_png(p, &w, &h);
        CHECK(got && w == W && h == H && !memcmp(got, px, bytes),
              "the 4096x4096 texture fit in the wait and was saved pixel-exact");
        free(got);
    }
    free(px);
    return fails != 0;
}

static int scenario_off(void) {
    // (g_fake_dump == 0: nothing may be created, no thread may run)
    uint8_t px[64 * 64 * 4];
    memset(px, 0x7f, sizeof px);
    texpack_dump_rgba(0x7777ull, px, 64, 64, 0x25);
    uint8_t *own = malloc(sizeof px);
    memset(own, 0x11, sizeof px);
    texpack_dump_rgba_own(0x7778ull, own, 64, 64, 0x25);  // (freed by the call)
    texpack_dump_quit();
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/textures-dump", g_root);
    SDL_PathInfo pi;
    bool there = SDL_GetPathInfo(dir, &pi);
    CHECK(!there, "with dumping off, no textures-dump folder is created");
    CHECK(!texdump_thread_alive(), "with dumping off, no dump thread ran");
    return fails != 0;
}

static int prod_thread(void *arg) {
    // (two producers at once: the first dump of each is what raced the old unsynchronized init)
    uint64_t base = (uint64_t)(uintptr_t)arg;
    static uint8_t px[16 * 16 * 4];
    memset(px, (int)(base & 0xff), sizeof px);
    for (int i = 0; i < 60; i++) texpack_dump_rgba(base + (uint64_t)i, px, 16, 16, 0x25);
    return 0;
}

static int scenario_race(void) {
    // (two producers from the very first call: the init used to publish g_dlock before the queue and the
    //  shard locks, so one producer's first texture vanished. Now all 120 must land, pixel-exact.)
    SDL_Thread *a = SDL_CreateThread(prod_thread, "prod-a", (void *)(uintptr_t)0x3000ull);
    SDL_Thread *b = SDL_CreateThread(prod_thread, "prod-b", (void *)(uintptr_t)0x4000ull);
    if (!a || !b) { printf("  FAIL: could not start producer threads\n"); return 1; }
    SDL_WaitThread(a, NULL);
    SDL_WaitThread(b, NULL);
    uint64_t t0 = now_ms();
    while (!texdump_queue_idle() && now_ms() - t0 < 60000) SDL_Delay(5);
    CHECK(texdump_queue_idle(), "the queue drained after two producers raced the init");
    int present = 0, exact = 0;
    uint8_t want[16 * 16 * 4];
    uint64_t bases[2] = {0x3000ull, 0x4000ull};
    for (int p = 0; p < 2; p++) {
        memset(want, (int)(bases[p] & 0xff), sizeof want);
        for (int i = 0; i < 60; i++) {
            char path[1100];
            tex_path(path, sizeof path, bases[p] + (uint64_t)i, 16, 16);
            if (!path_exists(path)) continue;
            present++;
            uint32_t w = 0, h = 0;
            uint8_t *got = read_png(path, &w, &h);
            if (got && w == 16 && h == 16 && !memcmp(got, want, sizeof want)) exact++;
            free(got);
        }
    }
    CHECK(present == 120 && exact == 120,
          "all 120 textures from two racing producers were saved pixel-exact (present %d, exact %d)", present, exact);
    texpack_dump_quit();
    int tmp = 0;
    count_pngs(&tmp);
    CHECK(tmp == 0, "no temporaries after the race scenario (tmp=%d)", tmp);
    return fails != 0;
}

static SDL_AtomicInt g_prod200_done;
static uint64_t g_prod200_worst;
static int prod200_thread(void *arg) {
    (void)arg;
    static uint8_t px[16 * 16 * 4];
    memset(px, 0x33, sizeof px);
    uint64_t worst = 0;
    for (int i = 0; i < 200; i++) {
        uint64_t t0 = now_ms();
        texpack_dump_rgba(0xd100ull + (uint64_t)i, px, 16, 16, 0x25);
        uint64_t dt = now_ms() - t0;
        if (dt > worst) worst = dt;
    }
    g_prod200_worst = worst;
    SDL_SetAtomicInt(&g_prod200_done, 1);
    return 0;
}

static int scenario_wlock(void) {
    // (the dump thread parked INSIDE its write, write lock held: enqueueing 200 textures from another
    //  thread must finish without waiting for the release. The enqueues run on their own thread so that
    //  broken code -- the write holding the queue lock -- fails here with a timeout instead of hanging
    //  the test forever: the hold is then released and everything is cleaned up before failing.)
    uint8_t tap[64 * 64 * 4];
    texture(tap, 64, 64, 77);
    texdump_test_hold_write(true);
    texpack_dump_rgba(0xd000ull, tap, 64, 64, 0x25);
    uint64_t t0 = now_ms();
    while (!texdump_test_parked_write() && now_ms() - t0 < 10000) SDL_Delay(2);
    CHECK(texdump_test_parked_write(), "the dump thread is parked inside its write (write lock held)");

    SDL_SetAtomicInt(&g_prod200_done, 0);
    g_prod200_worst = 0;
    SDL_Thread *prod = SDL_CreateThread(prod200_thread, "prod200", NULL);
    CHECK(prod != NULL, "the producer thread for the 200 enqueues started");
    if (!prod) {
        texdump_test_hold_write(false);
        texpack_dump_quit();
        return fails != 0;
    }
    t0 = now_ms();
    while (!SDL_GetAtomicInt(&g_prod200_done) && now_ms() - t0 < 8000) SDL_Delay(2);
    bool done_while_parked = SDL_GetAtomicInt(&g_prod200_done) != 0;
    uint64_t prod_ms = now_ms() - t0;
    CHECK(done_while_parked,
          "200 enqueues entered while the write was parked, without waiting for its release "
          "(%llu ms, worst call %llu ms)%s",
          (unsigned long long)prod_ms, (unsigned long long)g_prod200_worst,
          done_while_parked ? "" : " -- timed out: an enqueue is waiting on the write lock");
    texdump_test_hold_write(false);
    SDL_WaitThread(prod, NULL);
    CHECK(wait_idle(30000), "the queue drained after releasing the parked write");
    char pt[1100];
    tex_path(pt, sizeof pt, 0xd000ull, 64, 64);
    CHECK(path_exists(pt), "the texture whose write was parked was saved whole after the release");
    int tmp = 0;
    int npng = count_pngs(&tmp);
    CHECK(npng == 201 && tmp == 0, "the parked texture plus the 200 queued ones were saved, no temporaries "
          "(pngs=%d of 201, tmp=%d)", npng, tmp);
    t0 = now_ms();
    texpack_dump_quit();
    CHECK(now_ms() - t0 < 4000, "quit is quick too (%llu ms)", (unsigned long long)(now_ms() - t0));
    return fails != 0;
}

static int scenario_many(void) {
    // (20000 tiny textures while the thread drains: no call may do unbounded work (no table rehash, no
    //  disk check), and the queue's job cap must refuse the overflow instead of admitting them all)
    static uint8_t px[16 * 16 * 4];
    memset(px, 0x5a, sizeof px);
    uint64_t worst = 0, total = 0;
    int slow = 0;
    const int N = 20000;
    for (int i = 0; i < N; i++) {
        uint64_t t0 = now_ms();
        texpack_dump_rgba(0x50000ull + (uint64_t)i, px, 16, 16, 0x25);
        uint64_t dt = now_ms() - t0;
        total += dt;
        if (dt > worst) worst = dt;
        if (dt >= 40) slow++;
    }
    printf("       -> %d enqueues of 16x16: worst call %llu ms, total %llu ms, %d slow\n", N,
           (unsigned long long)worst, (unsigned long long)total, slow);
    // (the 40 ms limit also has to hold on a loaded Windows, counted statistically: more than 5 calls
    //  over 40 ms per 1.000 is a failure (the allowance rounded up to whole calls, as in "main"), and the
    //  worst call is printed either way. The real blocking failure -- an enqueue waiting on the disk
    //  write -- is caught deterministically by "wlock".)
    int allowed_many = (5 * N + 999) / 1000;
    CHECK(slow <= allowed_many,
          "tiny-texture enqueues under 40 ms: %d slow of %d (allowed %d = 5 per 1000), worst %llu ms", slow, N,
          allowed_many, (unsigned long long)worst);
    uint64_t t0 = now_ms();
    texpack_dump_quit();
    uint64_t dt = now_ms() - t0;
    CHECK(dt < 4000, "quitting with a tiny-texture backlog took %llu ms (< 4000)", (unsigned long long)dt);
    int tmp = 0;
    count_pngs(&tmp);
    CHECK(tmp == 0, "no temporaries after quitting with a backlog (tmp=%d)", tmp);
    CHECK(wait_thread_dead(10000), "the dump thread stopped at quit");
    return fails != 0;
}

int main(int argc, char **argv) {
    if (argc < 3) { printf("usage: test_texdump <main|small|off> <data-root>\n"); return 2; }
    // (argv[2] comes from the shell as an MSYS path (/d/...); a native program cannot open it, so it is
    //  turned into a Windows path here: "/d/..." -> "d:/...". A path already native is left alone.)
    snprintf(g_root, sizeof g_root, "%s", argv[2]);
    if (g_root[0] == '/' && g_root[1] && g_root[2] == '/') {
        char tmp[1024];
        snprintf(tmp, sizeof tmp, "%c:%s", g_root[1], g_root + 2);
        snprintf(g_root, sizeof g_root, "%s", tmp);
#ifdef _WIN32
        _putenv_s("TEXDUMP_TESTROOT", g_root);
#else
        setenv("TEXDUMP_TESTROOT", g_root, 1);
#endif
    }
    if (!SDL_Init(0)) { printf("SDL_Init: %s\n", SDL_GetError()); return 2; }
    int rc;
    if (!strcmp(argv[1], "main")) rc = scenario_main();
    else if (!strcmp(argv[1], "small")) rc = scenario_small();
    else if (!strcmp(argv[1], "off")) rc = scenario_off();
    else if (!strcmp(argv[1], "race")) rc = scenario_race();
    else if (!strcmp(argv[1], "many")) rc = scenario_many();
    else if (!strcmp(argv[1], "marks")) rc = scenario_marks();
    else if (!strcmp(argv[1], "bigquit")) rc = scenario_bigquit();
    else if (!strcmp(argv[1], "wlock")) rc = scenario_wlock();
    else rc = 2;
    printf("%s\n", rc == 0 ? "PASS" : "FAIL");
    SDL_Quit();
    return rc;
}
