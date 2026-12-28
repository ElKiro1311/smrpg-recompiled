// FPCR.FZ must not force the slow path for round-to-nearest arithmetic: the fast path flushes subnormal
// inputs, flushes subnormal results and defers only a result equal to the smallest normal (which may have
// been rounded up from a pre-rounding tiny value) to the slow path. Everything here compares the public
// op against slow_s/slow_d (the reference) bitwise, scalar and vector, float and double. The host must be
// in round-to-nearest, as the lowering assumes everywhere else; one section checks that the slow path is
// really not entered for ordinary numbers (the slow path would force round-to-nearest on the host).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../runtime/simd.h"

static int fails, total, shown;
static uint64_t rngs = 0x9e3779b97f4a7c15ull;
static uint64_t xr(void) { uint64_t x = rngs; x ^= x >> 12; x ^= x << 25; x ^= x >> 27; rngs = x; return x * 0x2545f4914f6cdd1dull; }
static void fail(const char *what, int op, uint64_t a, uint64_t b, uint64_t d, uint64_t got, uint64_t want) {
    fails++;
    if (shown++ < 25) printf("FAIL %s op=%d a=%llx b=%llx d=%llx got=%llx want=%llx\n", what, op,
                             (unsigned long long)a, (unsigned long long)b, (unsigned long long)d,
                             (unsigned long long)got, (unsigned long long)want);
}
static const uint32_t sp32[] = {0, 0x80000000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0xffc00000u, 0x7fa00001u,
    0xff812345u, 0x7f800001u, 1, 0x80000001u, 0x007fffffu, 0x807fffffu, 0x00400000u, 0x00800000u, 0x80800000u,
    0x00800001u, 0x007ffffeu, 0x7f7fffffu, 0xff7fffffu, 0x3f800000u, 0xbf800000u, 0x3f000000u, 0x40000000u,
    0x40400000u, 0x3fc00000u, 0xbfc00000u, 0x3f7fffffu, 0x3f800001u, 0x01000000u, 0x00010000u, 0x7e7fffffu};
static const uint64_t sp64[] = {0, 0x8000000000000000ull, 0x7ff0000000000000ull, 0xfff0000000000000ull,
    0x7ff8000000000000ull, 0xfff8000000000000ull, 0x7ff4000000000001ull, 0xfff0000000012345ull,
    0x7ff0000000000001ull, 1, 0x8000000000000001ull, 0x000fffffffffffffull, 0x800fffffffffffffull,
    0x0008000000000000ull, 0x0010000000000000ull, 0x8010000000000000ull, 0x0010000000000001ull,
    0x000ffffffffffffeull, 0x7fefffffffffffffull, 0xffefffffffffffffull, 0x3ff0000000000000ull,
    0xbff0000000000000ull, 0x3fe0000000000000ull, 0x4000000000000000ull, 0x4008000000000000ull,
    0x3ff8000000000000ull, 0xbff8000000000000ull, 0x3fefffffffffffffull, 0x3ff0000000000001ull,
    0x0020000000000000ull, 0x0001000000000000ull, 0x7fdfffffffffffffull};
#define NSP32 (sizeof sp32 / sizeof *sp32)
#define NSP64 (sizeof sp64 / sizeof *sp64)
static uint32_t rf32(void) {
    uint64_t r = xr(); int k = (int)(r % 100);
    if (k < 25) return sp32[(r >> 8) % NSP32];
    if (k < 78) { // exponent near emin: tiny results and the smallest-normal boundary are frequent
        int e = 127 + (int)((r >> 16) % 9) - 4;
        uint32_t m = (k < 55) ? (uint32_t)(xr() % (1u << 23)) : (uint32_t)xr();
        return (uint32_t)(((r >> 63) << 31) | ((uint32_t)e << 23) | (m & 0x7fffff));
    }
    return (uint32_t)xr();
}
static uint64_t rf64(void) {
    uint64_t r = xr(); int k = (int)(r % 100);
    if (k < 25) return sp64[(r >> 8) % NSP64];
    if (k < 78) {
        int e = 1023 + (int)((r >> 16) % 9) - 4;
        uint64_t m = (k < 55) ? (xr() % (1ull << 52)) : xr();
        return ((r >> 63) << 63) | ((uint64_t)e << 52) | (m & 0xfffffffffffffull);
    }
    return xr();
}
static const int allops[] = {FOP_ADD, FOP_SUB, FOP_MUL, FOP_MULX, FOP_NMUL, FOP_DIV, FOP_ABD, FOP_SQRT,
                             FOP_MADD, FOP_RECPS, FOP_RSQRTS, FOP_MAX, FOP_MIN, FOP_MAXNM, FOP_MINNM};
static void chk_s(int op, uint32_t ab, uint32_t bb, uint32_t db, uint64_t fpcr) {
    Cpu c = {0}; c.fpcr = fpcr; total++;
    uint32_t want = fb_s(slow_s(&c, op, fv_s(ab), fv_s(bb), fv_s(db)));
    uint32_t got = fb_s(op_s(&c, op, fv_s(ab), fv_s(bb), fv_s(db)));
    if (got != want) fail("s", op, ab, bb, db, got, want);
}
static void chk_d(int op, uint64_t ab, uint64_t bb, uint64_t db, uint64_t fpcr) {
    Cpu c = {0}; c.fpcr = fpcr; total++;
    uint64_t want = fb_d(slow_d(&c, op, fv_d(ab), fv_d(bb), fv_d(db)));
    uint64_t got = fb_d(op_d(&c, op, fv_d(ab), fv_d(bb), fv_d(db)));
    if (got != want) fail("d", op, ab, bb, db, got, want);
}
static void chk_vs(int op, const uint32_t *a, const uint32_t *b, const uint32_t *d, uint64_t fpcr) {
    Cpu c = {0}; c.fpcr = fpcr; total++;
    vf32 va, vb, vd, got; memcpy(&va, a, 16); memcpy(&vb, b, 16); memcpy(&vd, d, 16);
    got = vop_s(&c, op, va, vb, vd);
    uint32_t gb[4]; memcpy(gb, &got, 16);
    for (int i = 0; i < 4; i++) {
        uint32_t want = fb_s(slow_s(&c, op, fv_s(a[i]), fv_s(b[i]), fv_s(d[i])));
        if (gb[i] != want) fail("vs lane", op, a[i], b[i], d[i], gb[i], want);
    }
}
static void chk_vd(int op, const uint64_t *a, const uint64_t *b, const uint64_t *d, uint64_t fpcr) {
    Cpu c = {0}; c.fpcr = fpcr; total++;
    vf64 va, vb, vd, got; memcpy(&va, a, 16); memcpy(&vb, b, 16); memcpy(&vd, d, 16);
    got = vop_d(&c, op, va, vb, vd);
    uint64_t gb[2]; memcpy(gb, &got, 16);
    for (int i = 0; i < 2; i++) {
        uint64_t want = fb_d(slow_d(&c, op, fv_d(a[i]), fv_d(b[i]), fv_d(d[i])));
        if (gb[i] != want) fail("vd lane", op, a[i], b[i], d[i], gb[i], want);
    }
}
static void exp_s(int op, uint32_t a, uint32_t b, uint32_t d, uint32_t want) {
    Cpu c = {0}; c.fpcr = FPCR_FZ; total++;
    uint32_t got = fb_s(op_s(&c, op, fv_s(a), fv_s(b), fv_s(d)));
    if (got != want) fail("explicit s", op, a, b, d, got, want);
}
static void exp_d(int op, uint64_t a, uint64_t b, uint64_t d, uint64_t want) {
    Cpu c = {0}; c.fpcr = FPCR_FZ; total++;
    uint64_t got = fb_d(op_d(&c, op, fv_d(a), fv_d(b), fv_d(d)));
    if (got != want) fail("explicit d", op, a, b, d, got, want);
}
static uint32_t ref_d2s(uint64_t fpcr, uint64_t u) { // FCVT double->single, round-to-nearest, FZ/DN as in fpcr
    if ((fpcr & FPCR_FZ) && isden_d(u)) u &= 0x8000000000000000ull;
    if (isnan_d(u)) {
        if (fpcr & FPCR_DN) return 0x7fc00000u;
        return (uint32_t)(u >> 63) << 31 | 0x7fc00000u | (uint32_t)((u >> 29) & 0x3fffff);
    }
    double x = fv_d(u);
    if ((fpcr & FPCR_FZ) && x != 0 && __builtin_fabs(x) < 0x1p-126) return (uint32_t)(u >> 63) << 31;
    return fb_s((float)x);
}
static void chk_d2s(uint64_t u, uint64_t fpcr) {
    Cpu c = {0}; c.fpcr = fpcr; total++;
    uint32_t got = fb_s(simd_d2s(&c, fv_d(u)));
    uint32_t want = ref_d2s(fpcr, u);
    if (got != want) fail("d2s", -1, u, fpcr, 0, got, want);
}
// Normal operands whose result is tiny or right at the smallest normal: the only case where FZ changes a result
// without a subnormal input (rf32/rf64 stay around 1.0 and almost never get there). Class 0: both tiny (add, sub,
// abd, the addend of madd); 1: factors whose product is tiny; 2: dividend and divisor whose quotient is tiny.
static uint32_t nm32(int e) { uint64_t r = xr(); return (uint32_t)((r >> 63) << 31 | (uint64_t)e << 23 | (r & 0x7fffff)); }
static uint64_t nm64(int e) { uint64_t r = xr(); return r >> 63 << 63 | (uint64_t)e << 52 | (r & 0xfffffffffffffull); }
static int rnd_in(int lo, int hi) { return lo + (int)(xr() % (uint64_t)(hi - lo + 1)); }
static void tiny32(int cls, uint32_t *a, uint32_t *b, uint32_t *d) {
    int e = rnd_in(40, 70);
    *d = nm32(rnd_in(1, 3));
    if (cls == 0) *a = nm32(rnd_in(1, 3)), *b = nm32(rnd_in(1, 3));
    else if (cls == 1) *a = nm32(rnd_in(1, 3)), *b = nm32(e), *d = nm32(128 - e + rnd_in(-3, 3));
    else *a = nm32(e), *b = nm32(e + 126 + rnd_in(-3, 3));
    if (cls == 1 && (xr() & 1)) *a = nm32(e), *b = nm32(128 - e + rnd_in(-3, 3)); // (the pair in a*b, for MUL)
}
static void tiny64(int cls, uint64_t *a, uint64_t *b, uint64_t *d) {
    int e = rnd_in(400, 600);
    *d = nm64(rnd_in(1, 3));
    if (cls == 0) *a = nm64(rnd_in(1, 3)), *b = nm64(rnd_in(1, 3));
    else if (cls == 1) *a = nm64(rnd_in(1, 3)), *b = nm64(e), *d = nm64(1024 - e + rnd_in(-3, 3));
    else *a = nm64(e), *b = nm64(e + 1022 + rnd_in(-3, 3));
    if (cls == 1 && (xr() & 1)) *a = nm64(e), *b = nm64(1024 - e + rnd_in(-3, 3));
}
// The forms the generated code uses, with a constant operation (so the tests fold as in the game).
#define SITE(OP)                                                                                                      \
    static void site_##OP(const uint32_t *a, const uint32_t *b, const uint32_t *d) {                                  \
        Cpu cpu = {0}, *c = &cpu; c->fpcr = FPCR_FZ;                                                                  \
        memcpy(&c->v[1], a, 16), memcpy(&c->v[2], b, 16), memcpy(&c->v[3], d, 16);                                    \
        if (FOP_##OP == FOP_MADD) fp_fma_s(c, 0, 0, 0, 1, 2, 3); else fp_op_s(c, FOP_##OP, 0, 1, 2);                  \
        uint32_t got = (uint32_t)c->v[0];                                                                             \
        uint32_t x = FOP_##OP == FOP_MADD ? d[0] : a[0], y = FOP_##OP == FOP_MADD ? a[0] : b[0];                      \
        uint32_t z = FOP_##OP == FOP_MADD ? b[0] : 0;                                                                 \
        uint32_t want = fb_s(slow_s(c, FOP_##OP, fv_s(x), fv_s(y), fv_s(z)));                                         \
        total++; if (got != want) fail("site s", FOP_##OP, x, y, z, got, want);                                       \
        if (FOP_##OP == FOP_MADD) SV_FOP_S(FOP_##OP, 1, 0, VREG(vf32, 1), VREG(vf32, 2), VREG(vf32, 3));              \
        else SV_FOP_S(FOP_##OP, 1, 0, VREG(vf32, 1), VREG(vf32, 2), (vf32){});                                        \
        uint32_t gv[4]; memcpy(gv, &c->v[0], 16);                                                                     \
        for (int i = 0; i < 4; i++) {                                                                                 \
            uint32_t vx = a[i], vy = b[i], vz = FOP_##OP == FOP_MADD ? d[i] : 0; /* (MADD: vx is the addend) */       \
            want = fb_s(slow_s(c, FOP_##OP, fv_s(vx), fv_s(vy), fv_s(vz)));                                           \
            total++; if (gv[i] != want) fail("site vs", FOP_##OP, vx, vy, vz, gv[i], want);                           \
        }                                                                                                             \
    }
SITE(ADD) SITE(SUB) SITE(MUL) SITE(DIV) SITE(MADD) SITE(ABD) SITE(MAX)
static void tiny_results(void) {
    const uint32_t MN = 0x00800000u;
    exp_s(FOP_MUL, 0x1c800000u, 0x1c800000u, 0, 0);                      // 2^-70 * 2^-70: normals in, tiny out
    exp_s(FOP_MUL, 0x9c800000u, 0x1c800000u, 0, 0x80000000u);
    exp_s(FOP_SUB, 0x00c00000u, MN, 0, 0);                               // 1.5*MINN - MINN
    exp_s(FOP_ADD, 0x80c00000u, MN, 0, 0x80000000u);
    exp_s(FOP_DIV, 0x0d800000u, 0x53800000u, 0, 0);                      // 2^-100 / 2^40
    exp_s(FOP_MADD, 0x80c00000u, MN, 0x3f800000u, 0x80000000u);          // -1.5*MINN + MINN*1 = -MINN/2: -0
    exp_d(FOP_MUL, 0x1f50000000000000ull, 0x1f50000000000000ull, 0, 0);  // 2^-522 * 2^-522
    exp_d(FOP_SUB, 0x0018000000000000ull, 0x0010000000000000ull, 0, 0);
    exp_d(FOP_MADD, 0x8018000000000000ull, 0x0010000000000000ull, 0x3ff0000000000000ull, 0x8000000000000000ull);
    for (int i = 0; i < 6000; i++)
        for (unsigned oi = 0; oi < sizeof allops / sizeof *allops; oi++) {
            int op = allops[oi];
            uint32_t a[4], b[4], d[4];
            uint64_t a2[2], b2[2], d2[2];
            for (int l = 0; l < 4; l++) tiny32((i + l / 2) % 3, &a[l], &b[l], &d[l]);
            for (int l = 0; l < 2; l++) tiny64((i + l) % 3, &a2[l], &b2[l], &d2[l]);
            chk_s(op, a[0], b[0], d[0], FPCR_FZ);
            chk_d(op, a2[0], b2[0], d2[0], FPCR_FZ);
            chk_vs(op, a, b, d, FPCR_FZ);
            chk_vd(op, a2, b2, d2, FPCR_FZ);
            if (i % 3 == 0 && oi == 0) {
                for (int cls = 0; cls < 3; cls++) {
                    for (int l = 0; l < 4; l++) tiny32(cls, &a[l], &b[l], &d[l]);
                    site_ADD(a, b, d), site_SUB(a, b, d), site_MUL(a, b, d), site_DIV(a, b, d), site_MADD(a, b, d),
                        site_ABD(a, b, d), site_MAX(a, b, d);
                }
            }
        }
}
static void explicit_cases(void) {
    const uint32_t MN = 0x00800000u, LS = 0x007fffffu;                    // smallest normal, largest subnormal
    const uint64_t MNd = 0x0010000000000000ull;
    exp_s(FOP_MUL, 0x3f7fffffu, MN, 0, 0);                                // (1-2^-24)*MINN: tie rounds up to MINN, FZ flushes
    exp_s(FOP_MUL, 0xbf7fffffu, MN, 0, 0x80000000u);
    exp_s(FOP_MUL, 0x3f800001u, MN, 0, MN + 1);                           // (1+2^-23)*MINN is the next normal: kept
    exp_s(FOP_MUL, MN, 0x3f000000u, 0, 0);                                // MINN*0.5 is subnormal: flushed
    exp_s(FOP_MUL, 0x80800000u, 0x3f000000u, 0, 0x80000000u);
    exp_s(FOP_DIV, MN, 0x3f800001u, 0, 0);                                // MINN/(1+2^-23) lands below MINN: flushed
    exp_s(FOP_MADD, 0x807fffffu, 0x3f800000u, MN, MN);                    // subnormal addend flushes to -0 first
    exp_s(FOP_MADD, 0, 0x3f7fffffu, MN, 0);                               // fused product ties up to MINN: flushed
    exp_s(FOP_SQRT, 0x807fffffu, 0, 0, 0x80000000u);                      // sqrt(-subnormal) = sqrt(-0) = -0 under FZ
    exp_s(FOP_SQRT, MN, 0, 0, 0x20000000u);                               // sqrt(2^-126) = 2^-63
    exp_s(FOP_ADD, 0x80000001u, 0x80000001u, 0, 0x80000000u);              // -tiny + -tiny = -0 + -0
    exp_s(FOP_SUB, MN, MN, 0, 0);
    exp_s(FOP_DIV, 0, 0, 0, 0x7fc00000u);                                 // flushed 0/0: default NaN
    exp_s(FOP_MUL, 0x7f800000u, 0, 0, 0x7fc00000u);                       // inf*0
    exp_s(FOP_ADD, 0x7f800000u, 0xff800000u, 0, 0x7fc00000u);              // inf-inf
    exp_s(FOP_MAX, 0x80000000u, 0, 0, 0);                                 // MAX(-0,+0) = +0
    exp_s(FOP_MIN, 0x80000000u, 0, 0, 0x80000000u);                       // MIN(-0,+0) = -0
    exp_s(FOP_MAX, MN, LS, 0, MN);                                        // LS flushes to +0
    exp_s(FOP_MAXNM, LS, 0x3f800000u, 0, 0x3f800000u);
    exp_d(FOP_MUL, 0x3fefffffffffffffull, MNd, 0, 0);                     // (1-2^-53)*MINN ties up to MINN: flushed
    exp_d(FOP_MUL, 0x3ff0000000000001ull, MNd, 0, MNd + 1);
    exp_d(FOP_MUL, MNd, 0x3fe0000000000000ull, 0, 0);
    exp_d(FOP_MADD, 0x800fffffffffffffull, 0x3ff0000000000000ull, MNd, MNd);
    exp_d(FOP_SQRT, 0x8000000000000001ull, 0, 0, 0x8000000000000000ull);
    exp_d(FOP_DIV, 0, 0, 0, 0x7ff8000000000000ull);
    exp_d(FOP_MIN, 0, 0x8000000000000000ull, 0, 0x8000000000000000ull);
    Cpu c = {0}; c.fpcr = FPCR_FZ; total++;                              // d2s boundary cases
    volatile double tie = 0x1p-126 * (1.0 - 0x1p-24), nn = fv_d(0x3810000000000000ull); // exactly 2^-126
    if (fb_s(simd_d2s(&c, tie)) != 0) fail("d2s tie", -1, fb_d(tie), 0, 0, fb_s(simd_d2s(&c, tie)), 0);
    if (fb_s(simd_d2s(&c, -tie)) != 0x80000000u) fail("d2s -tie", -1, fb_d(-tie), 0, 0, fb_s(simd_d2s(&c, -tie)), 0x80000000u);
    if (fb_s(simd_d2s(&c, nn)) != MN) fail("d2s MINN", -1, 0x3810000000000000ull, 0, 0, fb_s(simd_d2s(&c, nn)), MN);
}
// The slow path forces the host into the guest mode (round-to-nearest here); the fast path leaves the host
// alone. With the host rounding up, a fast FZ operation follows the host, a slow one does not.
static void probe_no_slow(void) {
    Cpu c = {0}; c.fpcr = FPCR_FZ;
    fesetround(FE_UPWARD);
    volatile float one = 1.0f, eps = 0x1p-24f;
    volatile double done = 1.0, deps = 0x1p-53;
    total++;
    if (fb_s(op_s(&c, FOP_ADD, one, eps, 0)) != 0x3f800001u) fail("probe s ADD entered slow?", FOP_ADD, fb_s(one), fb_s(eps), 0, fb_s(op_s(&c, FOP_ADD, one, eps, 0)), 0x3f800001u);
    total++;
    if (fb_d(op_d(&c, FOP_ADD, done, deps, 0)) != 0x3ff0000000000001ull) fail("probe d ADD entered slow?", FOP_ADD, fb_d(done), fb_d(deps), 0, fb_d(op_d(&c, FOP_ADD, done, deps, 0)), 0x3ff0000000000001ull);
    total++;
    if (fb_s(simd_d2s(&c, 1.0 + deps)) != 0x3f800001u) fail("probe d2s entered slow?", -1, 0, 0, 0, fb_s(simd_d2s(&c, 1.0 + deps)), 0x3f800001u);
    {   // vector: 1 + 2^-24 in every lane
        vf32 a, b; volatile float av[4] = {1, 1, 1, 1}, bv[4] = {0x1p-24f, 0x1p-24f, 0x1p-24f, 0x1p-24f}; // volatile: no compile-time folding (which assumes RN)
        float A[4], B[4]; for (int i = 0; i < 4; i++) A[i] = av[i], B[i] = bv[i];
        memcpy(&a, A, 16); memcpy(&b, B, 16);
        uint32_t gb[4]; vf32 r = vop_s(&c, FOP_ADD, a, b, a); memcpy(gb, &r, 16);
        total++;
        if (gb[0] != 0x3f800001u || gb[3] != 0x3f800001u) fail("probe vs ADD entered slow?", FOP_ADD, gb[0], gb[3], 0, gb[0], 0x3f800001u);
    }
    fesetround(FE_TONEAREST);
}
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void bench_lane_s(const char *name, int op) {
    enum { N = 262144 };
    static float A[N], B[N], D[N];
    for (int i = 0; i < N; i++) { A[i] = 1.0f + (i & 1023) * 0.001f; B[i] = 0.5f + (i & 63) * 0.01f; D[i] = 0.25f; }
    const uint64_t modes[2] = {FPCR_FZ, FPCR_FZ | FPCR_RM | (1u << 22)}; // FPCR.FZ vs forced slow (FZ+RP)
    for (int m = 0; m < 2; m++) {
        Cpu c = {0}; c.fpcr = modes[m]; uint64_t acc = 0; double best = 1e100; // best of 3 passes (first warms up)
        for (int rep = 0; rep < 3; rep++) {
            double t0 = now_s();
            for (int i = 0; i < N; i++) acc += fb_s(op_s(&c, op, A[i], B[i], D[i]));
            double dt = now_s() - t0; if (dt < best) best = dt;
        }
        printf("bench scalar %-8s %s: %.2f ns/op (acc=%llx)\n", name, m ? "slow(RP+FZ) " : "FZ           ", best * 1e9 / N, (unsigned long long)acc);
    }
}
static void bench_lane_vs(const char *name, int op) {
    enum { N = 262144 };
    static vf32 A[N / 4], B[N / 4], D[N / 4];
    float av[4] = {1.0f, 1.25f, 1.5f, 1.75f}, bv[4] = {0.5f, 0.625f, 0.75f, 0.875f}, dv[4] = {0.25f, 0.25f, 0.25f, 0.25f};
    for (int i = 0; i < N / 4; i++) { memcpy(&A[i], av, 16); memcpy(&B[i], bv, 16); memcpy(&D[i], dv, 16); }
    const uint64_t modes[2] = {FPCR_FZ, FPCR_FZ | FPCR_RM | (1u << 22)};
    for (int m = 0; m < 2; m++) {
        Cpu c = {0}; c.fpcr = modes[m]; uint64_t acc = 0; double best = 1e100;
        for (int rep = 0; rep < 3; rep++) {
            double t0 = now_s();
            for (int i = 0; i < N / 4; i++) { vf32 r = vop_s(&c, op, A[i], B[i], D[i]); uint32_t gb[4]; memcpy(gb, &r, 16); acc += gb[0] + gb[1] + gb[2] + gb[3]; }
            double dt = now_s() - t0; if (dt < best) best = dt;
        }
        printf("bench vector %-8s %s: %.2f ns/vector-op (acc=%llx)\n", name, m ? "slow(RP+FZ) " : "FZ           ", best * 1e9 / (N / 4), (unsigned long long)acc);
    }
}
static int run_bench(void) {
    fesetround(FE_TONEAREST);
    bench_lane_s("ADD", FOP_ADD); bench_lane_s("MUL", FOP_MUL); bench_lane_s("MADD", FOP_MADD);
    bench_lane_s("DIV", FOP_DIV); bench_lane_s("SQRT", FOP_SQRT); bench_lane_s("MAX", FOP_MAX);
    bench_lane_vs("ADD", FOP_ADD); bench_lane_vs("MUL", FOP_MUL); bench_lane_vs("MADD", FOP_MADD);
    bench_lane_vs("MAX", FOP_MAX);
    return 0;
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "bench")) return run_bench();
    fesetround(FE_TONEAREST);
    explicit_cases();
    for (unsigned oi = 0; oi < sizeof allops / sizeof *allops; oi++) {
        int op = allops[oi];
        for (unsigned i = 0; i < NSP32; i++) for (unsigned j = 0; j < NSP32; j++) chk_s(op, sp32[i], sp32[j], sp32[(i + j) % NSP32], FPCR_FZ);
        for (unsigned i = 0; i < NSP64; i++) for (unsigned j = 0; j < NSP64; j++) chk_d(op, sp64[i], sp64[j], sp64[(i + j) % NSP64], FPCR_FZ);
        for (int i = 0; i < 6000; i++) chk_s(op, rf32(), rf32(), rf32(), FPCR_FZ);
        for (int i = 0; i < 6000; i++) chk_d(op, rf64(), rf64(), rf64(), FPCR_FZ);
        for (int i = 0; i < 800; i++) { // vector, same operands per lane
            uint32_t a[4], b[4], d[4]; for (int l = 0; l < 4; l++) { a[l] = rf32(); b[l] = rf32(); d[l] = rf32(); }
            chk_vs(op, a, b, d, FPCR_FZ);
            uint64_t a2[2], b2[2], d2[2]; for (int l = 0; l < 2; l++) { a2[l] = rf64(); b2[l] = rf64(); d2[l] = rf64(); }
            chk_vd(op, a2, b2, d2, FPCR_FZ);
        }
        for (int i = 0; i < 300; i++) chk_s(op, rf32(), rf32(), rf32(), FPCR_FZ | FPCR_DN); // default-NaN variant
        for (int i = 0; i < 300; i++) chk_d(op, rf64(), rf64(), rf64(), FPCR_FZ | FPCR_DN);
        for (unsigned rm = 0; rm < 4; rm++) // other rounding modes stay on the slow path, must still match it
            for (int i = 0; i < 200; i++) chk_s(op, rf32(), rf32(), rf32(), FPCR_FZ | (rm << 22));
    }
    for (unsigned i = 0; i < NSP64; i++) chk_d2s(sp64[i], FPCR_FZ);
    for (int i = 0; i < 30000; i++) chk_d2s(rf64(), FPCR_FZ);
    for (int i = 0; i < 2000; i++) chk_d2s(rf64(), FPCR_FZ | FPCR_DN);
    tiny_results();
    probe_no_slow();
    printf("%d checks, %d failures\n", total, fails);
    if (fails) { puts("FAIL: FPCR.FZ fast path"); return 1; }
    puts("PASS: FPCR.FZ fast path matches the slow path bitwise");
    return 0;
}
