// Threaded ASTC decode test (tools/test_astc_threads.sh drives this binary once per
// LARECOMP_ASTC_THREADS value). Modes:
//   check [seed]     random blocks at every block size, sRGB and linear, odd image sizes;
//                    byte-for-byte against a sequential reference built on astc_decode_block,
//                    with a guard zone around the destination that must stay untouched
//   conc  [seed]     two caller threads decoding at the same time, many rounds
//   many  [seed]     10000 small/medium textures in a row
//   bench <bw> <bh>  decode throughput of a 2048x2048 texture, MB/s of input blocks
//   bench1 <nblocks> median microseconds of one 4x4 decode of nblocks blocks (threshold sizing)
//   entries [seed]   worker entries (ASTC_POOL_STATS counter in astc.c) for 500 back-to-back
//                    8192-block decodes: a worker must enter each job at most once, so with
//                    8 threads (7 workers) the count cannot exceed 500*7
//   stall [seed]     half the cores busy-spinning while medium textures decode back to back;
//                    prints the worst single-call time in microseconds. Fails only on a wrong
//                    byte (a hang is caught by the caller's timeout), never on the time itself.
// Each mode prints PASS/FAIL lines and returns nonzero on failure; "all" runs check+conc+many.
#include "../runtime/nvn/astc.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

// Stub for astc.c's core count (runtime/platform.c provides the real one in the game).
int plat_cpu_count(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (int)si.dwNumberOfProcessors;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 0;
#endif
}

static const int k_sizes[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6},
                                   {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
#define GUARD 512
#define GUARD_BYTE 0xA5

static uint64_t g_rng;
static uint64_t rnd64(void) {
    uint64_t z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// Sequential reference: the pre-threading astc_decode_ldr loop, rebuilt on astc_decode_block.
static void ref_decode_ldr(const uint8_t *blocks, uint32_t w, uint32_t h, uint32_t bw, uint32_t bh, int srgb,
                           uint8_t *out) {
    uint32_t bx = (w + bw - 1) / bw, by = (h + bh - 1) / bh;
    uint8_t tmp[12 * 12 * 4];
    for (uint32_t j = 0; j < by; j++) {
        for (uint32_t i = 0; i < bx; i++) {
            const uint8_t *src = blocks + 16 * ((size_t)j * bx + i);
            uint32_t x0 = i * bw, y0 = j * bh;
            uint32_t cw = w - x0 < bw ? w - x0 : bw, ch = h - y0 < bh ? h - y0 : bh;
            uint8_t *dst = w == bw && ch == bh ? out + (size_t)y0 * w * 4 : tmp;
            astc_decode_block(src, bw, bh, srgb != 0, dst);
            if (dst == tmp) {
                for (uint32_t y = 0; y < ch; y++)
                    memcpy(out + ((size_t)(y0 + y) * w + x0) * 4, tmp + y * bw * 4, cw * 4);
            }
        }
    }
}

// Destination wrapped in guard zones filled with GUARD_BYTE; the interior starts as 0x3C so a
// pixel the decoder never wrote shows up as a mismatch.
static uint8_t *guarded_out(size_t bytes, uint8_t **base_out) {
    uint8_t *base = malloc(bytes + 2 * GUARD);
    memset(base, GUARD_BYTE, bytes + 2 * GUARD);
    memset(base + GUARD, 0x3C, bytes);
    *base_out = base;
    return base + GUARD;
}

static int guards_ok(const uint8_t *base, size_t bytes) {
    for (int i = 0; i < GUARD; i++)
        if (base[i] != GUARD_BYTE || base[GUARD + bytes + i] != GUARD_BYTE) return 0;
    return 1;
}

static int g_failures;

static void run_case(const uint8_t *blocks, uint32_t w, uint32_t h, uint32_t bw, uint32_t bh, int srgb,
                     const char *what) {
    size_t bytes = (size_t)w * h * 4;
    uint8_t *base = NULL;
    uint8_t *out = guarded_out(bytes, &base);
    uint8_t *ref = malloc(bytes);
    ref_decode_ldr(blocks, w, h, bw, bh, srgb, ref);
    astc_decode_ldr(blocks, w, h, bw, bh, srgb != 0, out);
    if (!guards_ok(base, bytes)) {
        printf("FAIL %s: guard zone overwritten\n", what);
        g_failures++;
    }
    if (memcmp(out, ref, bytes)) {
        size_t i = 0;
        while (i < bytes && out[i] == ref[i]) i++;
        printf("FAIL %s: byte %zu differs (got %02x, want %02x)\n", what, i, out[i], ref[i]);
        g_failures++;
    }
    free(base);
    free(ref);
}

static void fill_random_blocks(uint8_t *blocks, size_t nblocks) {
    for (size_t i = 0; i < nblocks; i++) {
        uint64_t lo = rnd64(), hi = rnd64();
        memcpy(blocks + 16 * i, &lo, 8);
        memcpy(blocks + 16 * i + 8, &hi, 8);
    }
}

static void decode_random_case(uint32_t w, uint32_t h, uint32_t bw, uint32_t bh, int srgb, const char *what) {
    size_t nblocks = (size_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh);
    uint8_t *blocks = malloc(nblocks * 16);
    fill_random_blocks(blocks, nblocks);
    char label[96];
    snprintf(label, sizeof label, "%s %dx%d blocks %dx%d %s", what, w, h, bw, bh, srgb ? "srgb" : "linear");
    run_case(blocks, w, h, bw, bh, srgb, label);
    free(blocks);
}

static int mode_check(uint64_t seed) {
    static const uint32_t odd[][2] = {{1, 1}, {7, 5}, {3, 17}, {19, 3}, {1023, 517}};
    for (int s = 0; s < 14; s++) {
        uint32_t bw = (uint32_t)k_sizes[s][0], bh = (uint32_t)k_sizes[s][1];
        g_rng = seed * 1000003ull + (uint64_t)s * 7919;
        for (int srgb = 0; srgb < 2; srgb++) {
            decode_random_case(211, 157, bw, bh, srgb, "base");        // medium, cuts blocks
            decode_random_case(bw, 100 + bh, bw, bh, srgb, "1-col");   // width == bw (in place)
            decode_random_case(300, bh, bw, bh, srgb, "1-row");        // a single block row
            for (size_t d = 0; d < sizeof odd / sizeof odd[0]; d++)
                decode_random_case(odd[d][0], odd[d][1], bw, bh, srgb, "odd");
        }
        if (g_failures) { printf("check: FAILURES so far\n"); return 1; }
    }
    // 2048x2048 for three block sizes (the --speed sizes), both modes
    static const int big_sizes[3] = {0, 4, 7};  // 4x4, 6x6, 8x8
    for (int i = 0; i < 3; i++) {
        int s = big_sizes[i];
        g_rng = seed * 31 + (uint64_t)s;
        for (int srgb = 0; srgb < 2; srgb++)
            decode_random_case(2048, 2048, (uint32_t)k_sizes[s][0], (uint32_t)k_sizes[s][1], srgb, "big");
    }
    printf(g_failures ? "check: FAIL\n" : "check: PASS\n");
    return g_failures != 0;
}

// ---- concurrent callers ----

typedef struct {
    uint8_t *blocks;
    uint32_t w, h, bw, bh;
    int srgb;
    uint8_t *ref;
    int iters;
    int bad;
} ConcArg;

static void *conc_worker(void *p) {
    ConcArg *a = (ConcArg *)p;
    size_t bytes = (size_t)a->w * a->h * 4;
    for (int it = 0; it < a->iters && !a->bad; it++) {
        uint8_t *base = NULL;
        uint8_t *out = guarded_out(bytes, &base);
        astc_decode_ldr(a->blocks, a->w, a->h, a->bw, a->bh, a->srgb != 0, out);
        if (!guards_ok(base, bytes) || memcmp(out, a->ref, bytes)) a->bad = 1;
        free(base);
    }
    return NULL;
}

static int mode_conc(uint64_t seed) {
    ConcArg a[2] = {{0}};
    pthread_t th[2];
    const uint32_t dims[2][4] = {{512, 384, 6, 6}, {384, 512, 8, 5}};  // w, h, bw, bh
    for (int t = 0; t < 2; t++) {
        a[t].w = dims[t][0]; a[t].h = dims[t][1]; a[t].bw = dims[t][2]; a[t].bh = dims[t][3];
        a[t].srgb = t;
        a[t].iters = 150;
        size_t nblocks = (size_t)((a[t].w + a[t].bw - 1) / a[t].bw) * ((a[t].h + a[t].bh - 1) / a[t].bh);
        a[t].blocks = malloc(nblocks * 16);
        g_rng = seed * 131 + (uint64_t)t * 977;
        fill_random_blocks(a[t].blocks, nblocks);
        a[t].ref = malloc((size_t)a[t].w * a[t].h * 4);
        ref_decode_ldr(a[t].blocks, a[t].w, a[t].h, a[t].bw, a[t].bh, a[t].srgb, a[t].ref);
    }
    for (int t = 0; t < 2; t++) pthread_create(&th[t], NULL, conc_worker, &a[t]);
    for (int t = 0; t < 2; t++) pthread_join(th[t], NULL);
    int bad = a[0].bad || a[1].bad;
    printf(bad ? "conc: FAIL\n" : "conc: PASS (2 callers x %d rounds)\n", a[0].iters);
    for (int t = 0; t < 2; t++) { free(a[t].blocks); free(a[t].ref); }
    return bad;
}

// ---- many small/medium textures in a row ----

static int mode_many(uint64_t seed) {
    static const uint32_t dims[][2] = {{16, 16}, {63, 41}, {128, 128}, {200, 150}, {31, 7}, {96, 64}, {255, 33}, {17, 260}};
    g_rng = seed * 104729;
    for (int i = 0; i < 10000 && !g_failures; i++) {
        int s = (int)(rnd64() % 14);
        uint32_t bw = (uint32_t)k_sizes[s][0], bh = (uint32_t)k_sizes[s][1];
        uint32_t w = dims[rnd64() % (sizeof dims / sizeof dims[0])][0];
        uint32_t h = dims[rnd64() % (sizeof dims / sizeof dims[0])][1];
        size_t nblocks = (size_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh);
        uint8_t *blocks = malloc(nblocks * 16);
        fill_random_blocks(blocks, nblocks);
        run_case(blocks, w, h, bw, bh, (int)(rnd64() & 1), "many");
        free(blocks);
    }
    printf(g_failures ? "many: FAIL\n" : "many: PASS (10000 textures)\n");
    return g_failures != 0;
}

// ---- bench: one 2048x2048 decode, repeated; prints input MB/s ----

static double now_sec(void) {
#ifdef _WIN32
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

static int mode_bench(uint32_t bw, uint32_t bh) {
    uint32_t w = 2048, h = 2048;
    size_t nblocks = (size_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh);
    uint8_t *blocks = malloc(nblocks * 16);
    uint8_t *out = malloc((size_t)w * h * 4);
    g_rng = 424242;
    fill_random_blocks(blocks, nblocks);
    astc_decode_ldr(blocks, w, h, bw, bh, false, out);  // warm up (pool creation, page faults)
    double t0 = now_sec();
    long reps = 0;
    double secs = 0;
    do {
        astc_decode_ldr(blocks, w, h, bw, bh, false, out);
        reps++;
        secs = now_sec() - t0;
    } while (secs < 0.5);
    double mbps = (double)nblocks * 16 * (double)reps / secs / 1e6;
    printf("%.2f\n", mbps);
    free(blocks);
    free(out);
    return 0;
}

// ---- bench1: median time of a single decode, for the small-texture threshold ----

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

// One 4x4 texture with exactly nblocks blocks.
static int mode_bench1(uint32_t nblocks) {
    uint32_t w = 0, h = 0;
    switch (nblocks) {
    case 256: w = 64; h = 64; break;
    case 512: w = 128; h = 64; break;
    case 1024: w = 128; h = 128; break;
    case 2048: w = 256; h = 128; break;
    case 4096: w = 256; h = 256; break;
    case 8192: w = 512; h = 256; break;
    default: fprintf(stderr, "bench1: unsupported block count %u\n", nblocks); return 2;
    }
    uint8_t *blocks = malloc((size_t)nblocks * 16);
    uint8_t *out = malloc((size_t)w * h * 4);
    g_rng = 777;
    fill_random_blocks(blocks, nblocks);
    for (int i = 0; i < 20; i++) astc_decode_ldr(blocks, w, h, 4, 4, false, out);  // warm up
    enum { SAMPLES = 201 };
    double *times = malloc(SAMPLES * sizeof(double));
    for (int i = 0; i < SAMPLES; i++) {
        double t0 = now_sec();
        astc_decode_ldr(blocks, w, h, 4, 4, false, out);
        times[i] = (now_sec() - t0) * 1e6;
    }
    qsort(times, SAMPLES, sizeof(double), cmp_double);
    printf("%.1f\n", times[SAMPLES / 2]);
    free(times);
    free(blocks);
    free(out);
    return 0;
}

// ---- entries: each worker must enter each job at most once ----

#ifdef ASTC_POOL_STATS
extern uint64_t astc_pool_entries;  // defined in astc.c only under ASTC_POOL_STATS
#endif

static int mode_entries(uint64_t seed) {
#ifdef ASTC_POOL_STATS
    uint32_t w = 512, h = 256, bw = 4, bh = 4;  // (512/4)*(256/4) = 8192 blocks
    enum { NTEX = 500, NWORKERS = 7 };          // LARECOMP_ASTC_THREADS=8 -> 7 workers
    size_t nblocks = (size_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh);
    size_t bytes = (size_t)w * h * 4;
    uint8_t *blocks = malloc(nblocks * 16);
    uint8_t *out = malloc(bytes);
    uint8_t *ref = malloc(bytes);
    g_rng = seed * 40503 + 8192;
    fill_random_blocks(blocks, nblocks);
    ref_decode_ldr(blocks, w, h, bw, bh, 0, ref);
    astc_decode_ldr(blocks, w, h, bw, bh, false, out);  // warm up (pool creation)
    int bad = memcmp(out, ref, bytes) != 0;
    astc_pool_entries = 0;  // pool idle here: the warm-up caller already waited for active == 0
    for (int i = 0; i < NTEX && !bad; i++) {
        memset(out, 0x3C, bytes);
        astc_decode_ldr(blocks, w, h, bw, bh, false, out);
        if (memcmp(out, ref, bytes)) bad = 1;
    }
    uint64_t entries = astc_pool_entries;
    uint64_t limit = (uint64_t)NTEX * NWORKERS;
    printf("entries: %llu worker entries for %d textures of %zu blocks (limit %llu)\n",
           (unsigned long long)entries, NTEX, nblocks, (unsigned long long)limit);
    int ok = !bad && entries <= limit;
    printf(ok ? "entries: PASS\n" : "entries: FAIL\n");
    free(blocks);
    free(out);
    free(ref);
    return ok ? 0 : 1;
#else
    (void)seed;
    fprintf(stderr, "entries: needs -DASTC_POOL_STATS (tools/test_astc_threads.sh passes it)\n");
    return 2;
#endif
}

// ---- stall: worst single call while half the cores spin ----

static volatile int g_spin_stop;
static void *spin_worker(void *arg) {
    (void)arg;
    volatile uint64_t x = 1;
    while (!g_spin_stop) x = x * 2862933555777941757ull + 3037000493ull;
    return NULL;
}

static int mode_stall(uint64_t seed) {
    int cores = plat_cpu_count();
    int nspin = cores / 2;
    if (nspin < 1) nspin = 1;
    static const struct { uint32_t w, h, bw, bh; } tex[4] = {
        {256, 256, 4, 4},   // 4096 blocks
        {384, 256, 6, 6},   // 64x43 = 2752 blocks
        {512, 384, 8, 8},   // 3072 blocks
        {320, 320, 5, 5},   // 4096 blocks
    };
    enum { NTEX = 4, CALLS = 300 };
    static uint8_t *blocks[NTEX], *out[NTEX], *ref[NTEX];
    for (int t = 0; t < NTEX; t++) {
        size_t nb = (size_t)((tex[t].w + tex[t].bw - 1) / tex[t].bw) * ((tex[t].h + tex[t].bh - 1) / tex[t].bh);
        size_t bytes = (size_t)tex[t].w * tex[t].h * 4;
        blocks[t] = malloc(nb * 16);
        out[t] = malloc(bytes);
        ref[t] = malloc(bytes);
        g_rng = seed * 2654435761ull + (uint64_t)t * 40503;
        fill_random_blocks(blocks[t], nb);
        ref_decode_ldr(blocks[t], tex[t].w, tex[t].h, tex[t].bw, tex[t].bh, 0, ref[t]);
        astc_decode_ldr(blocks[t], tex[t].w, tex[t].h, tex[t].bw, tex[t].bh, false, out[t]);  // warm the pool
    }
    g_spin_stop = 0;
    pthread_t th[32];
    int created = 0;
    for (int i = 0; i < nspin && i < 32; i++)
        if (pthread_create(&th[created], NULL, spin_worker, NULL) == 0) created++;
    double worst = 0;
    int worst_at = -1, over5ms = 0;
    int bad = 0;
    for (int i = 0; i < CALLS && !bad; i++) {
        int t = i % NTEX;
        memset(out[t], 0x3C, (size_t)tex[t].w * tex[t].h * 4);
        double t0 = now_sec();
        astc_decode_ldr(blocks[t], tex[t].w, tex[t].h, tex[t].bw, tex[t].bh, false, out[t]);
        double dt = (now_sec() - t0) * 1e6;
        if (dt > worst) { worst = dt; worst_at = i; }
        if (dt > 5000) over5ms++;
        if (memcmp(out[t], ref[t], (size_t)tex[t].w * tex[t].h * 4)) bad = 1;
    }
    g_spin_stop = 1;
    for (int i = 0; i < created; i++) pthread_join(th[i], NULL);
    for (int t = 0; t < NTEX; t++) { free(blocks[t]); free(out[t]); free(ref[t]); }
    printf("stall: max_us=%.0f at_call=%d over5ms=%d spinners=%d calls=%d\n", worst, worst_at, over5ms, created, CALLS);
    printf(bad ? "stall: FAIL (byte differs)\n" : "stall: PASS\n");
    return bad;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: check|conc|many|bench|bench1|entries|stall|all [seed]\n"); return 2; }
    uint64_t seed = argc > 2 ? strtoull(argv[2], 0, 10) : 1;
    if (!strcmp(argv[1], "check")) return mode_check(seed);
    if (!strcmp(argv[1], "conc")) return mode_conc(seed);
    if (!strcmp(argv[1], "many")) return mode_many(seed);
    if (!strcmp(argv[1], "bench") && argc > 3) return mode_bench((uint32_t)atoi(argv[2]), (uint32_t)atoi(argv[3]));
    if (!strcmp(argv[1], "bench1") && argc > 2) return mode_bench1((uint32_t)atoi(argv[2]));
    if (!strcmp(argv[1], "entries")) return mode_entries(seed);
    if (!strcmp(argv[1], "stall")) return mode_stall(seed);
    if (!strcmp(argv[1], "all")) {
        int bad = mode_check(seed) | mode_conc(seed) | mode_many(seed);
        printf(bad ? "FAILURES\n" : "ALL PASS\n");
        return bad;
    }
    fprintf(stderr, "bad arguments\n");
    return 2;
}

