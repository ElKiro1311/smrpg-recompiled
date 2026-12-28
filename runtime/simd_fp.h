// FP helpers for one precision; included twice by simd.h (F = s/float, d/double). No include guard.
// Scalar entry points take/return T, vector ones VT (all lanes; callers zero the unused half for Q=0).

#define FN(x) SIMD_CAT(x, F)
#define SGN ((U)1 << (NB - 1))
#define EXPM ((((U)1 << EB) - 1) << MB)
#define QB ((U)1 << (MB - 1))
#define DNAN (EXPM | QB)
#define MINN ((U)1 << MB) // smallest normal
#define VK(v) ((VT){} + (T)(v))
#define K(v) ((T)(v))

SI U FN(fb)(T x) { U u; memcpy(&u, &x, sizeof u); return u; }
SI T FN(fv)(U u) { T x; memcpy(&x, &u, sizeof x); return x; }
SI int FN(isnan)(U u) { return (u & ~SGN) > EXPM; }
SI int FN(issnan)(U u) { return FN(isnan)(u) && !(u & QB); }
SI int FN(isqnan)(U u) { return FN(isnan)(u) && (u & QB); }
SI int FN(isinf)(U u) { return (u & ~SGN) == EXPM; }
SI int FN(iszero)(U u) { return !(u & ~SGN); }
SI int FN(isden)(U u) { return !(u & EXPM) && (u & ~SGN); }
SI T FN(flush)(T x) { U u = FN(fb)(x); return FN(isden)(u) ? FN(fv)(u & SGN) : x; }
SI T FN(fz)(Cpu *c, T x) { return __builtin_expect(c->fpcr & FPCR_FZ, 0) ? FN(flush)(x) : x; }
SI T FN(neg)(T x) { return FN(fv)(FN(fb)(x) ^ SGN); }

// FPProcessNaN(s): first signalling NaN (quietened), else first quiet NaN, else (invalid op) default NaN
SN T FN(nan1)(Cpu *c, T a) {
    U x = FN(fb)(a);
    if (!(c->fpcr & FPCR_DN) && FN(isnan)(x)) return FN(fv)(x | QB);
    return FN(fv)(DNAN);
}
SN T FN(nan2)(Cpu *c, T a, T b) {
    U x = FN(fb)(a), y = FN(fb)(b);
    if (!(c->fpcr & FPCR_DN)) {
        if (FN(issnan)(x)) return FN(fv)(x | QB);
        if (FN(issnan)(y)) return FN(fv)(y | QB);
        if (FN(isnan)(x)) return a;
        if (FN(isnan)(y)) return b;
    }
    return FN(fv)(DNAN);
}
SN T FN(nan3)(Cpu *c, T a, T b, T d) {
    U x = FN(fb)(a), y = FN(fb)(b), z = FN(fb)(d);
    if (!(c->fpcr & FPCR_DN)) {
        if (FN(issnan)(x)) return FN(fv)(x | QB);
        if (FN(issnan)(y)) return FN(fv)(y | QB);
        if (FN(issnan)(z)) return FN(fv)(z | QB);
        if (FN(isnan)(x)) return a;
        if (FN(isnan)(y)) return b;
        if (FN(isnan)(z)) return d;
    }
    return FN(fv)(DNAN);
}

// (x86 CPUs without FMA, which get the game code built for x86-64-v2 or x86-64: Sandy and Ivy Bridge, Xeon E5 v1/v2,
// Pentium and Celeron up to the 10th generation...) A fused multiply-add of floats has no instruction there:
// __builtin_elementwise_fma becomes a call to Windows' fmaf per lane, which then computes it in software, about 22
// times the FMA instruction (55.8 against 2.5 ns per 4 lanes, measured). In double precision the product of two
// floats is exact and the sum rounds once before the result rounds to float: the same bits in all but 2 of 80 million
// random lanes, and always in FRECPS/FRSQRTS's Newton steps (2 - a*b and 3 - a*b with a*b near 1 need at most 50 bits,
// so the double sum is exact), at 4.5 ns. SIMD_EXACT_FMA keeps the call (tests). Doubles keep it (few in the game), and
// so do the slow path below (FPCR rounding modes) and FPCR.FZ with round-to-nearest (it must stay bit-exact
// against the slow path, which the double rounding above is not, in rare lanes: cold() below does those).
#undef FFMA
#undef FFMA_INEXACT
#if defined(__x86_64__) && !defined(__FMA__) && !defined(SIMD_EXACT_FMA) && NB == 32
SI T FN(dfma)(T x, T y, T z) { return (T)((double)x * (double)y + (double)z); }
SI VT FN(vdfma)(VT x, VT y, VT z) {
    typedef double D4 __attribute__((vector_size(NL * 8)));
    D4 r = __builtin_convertvector(x, D4) * __builtin_convertvector(y, D4) + __builtin_convertvector(z, D4);
    return __builtin_convertvector(r, VT);
}
#define FFMA(x, y, z) _Generic((x), T: FN(dfma), VT: FN(vdfma))(x, y, z)
#define FFMA_INEXACT(op) ((op) == FOP_MADD || (op) == FOP_RECPS || (op) == FOP_RSQRTS)
#else
#define FFMA(x, y, z) __builtin_elementwise_fma(x, y, z)
#define FFMA_INEXACT(op) 0
#endif

// The arithmetic itself, for scalars (KK = K) and vectors (KK = VK), with FMA the multiply-add to use. MADD: a + b*d
// (a = addend). RECPS/RSQRTS get their first operand already negated (FPNeg happens before NaN processing).
#define FCALC(op, a, b, d, KK, FMA)                                                                       \
    ((op) == FOP_ADD ? (a) + (b) : (op) == FOP_SUB ? (a) - (b)                                     \
   : (op) == FOP_MUL || (op) == FOP_MULX ? (a) * (b) : (op) == FOP_NMUL ? -((a) * (b))              \
   : (op) == FOP_DIV ? (a) / (b) : (op) == FOP_ABD ? __builtin_elementwise_abs((a) - (b))          \
   : (op) == FOP_SQRT ? __builtin_elementwise_sqrt(a)                                              \
   : (op) == FOP_MADD ? FMA(b, d, a)                                         \
   : (op) == FOP_RECPS ? FMA(a, b, KK(2))                                    \
   : (op) == FOP_RSQRTS ? FMA(a, b, KK(3)) * KK(0.5) : (a))

// Lanes whose fast result needs fixing: NaN results (NaN operand or invalid op), RSQRTS overflow.
#define FBAD(op, r) ((op) == FOP_RSQRTS ? ((r) != (r)) | (__builtin_elementwise_abs(r) == K(INFINITY)) : (r) != (r))

// (3 + a*b) / 2 with one rounding (a already negated): halve a normal operand first, so a product beyond
// the format's range (which the fast path rounds to inf, or to the largest normal when rounding down) is exact.
SN T FN(rsqrts)(T a, T b) {
    if (__builtin_elementwise_abs(a) >= FN(fv)(2 * MINN)) return __builtin_elementwise_fma(a * K(0.5), b, K(1.5));
    if (__builtin_elementwise_abs(b) >= FN(fv)(2 * MINN)) return __builtin_elementwise_fma(a, b * K(0.5), K(1.5));
    return __builtin_elementwise_fma(a, b, K(3)) * K(0.5);
}

// ARM result for a lane flagged by FBAD (operands already flushed).
SN T FN(fix)(Cpu *c, int op, T a, T b, T d) {
    U x = FN(fb)(a), y = FN(fb)(b), z = FN(fb)(d);
    int nan = FN(isnan)(x) || FN(isnan)(y);
    switch (op) {
    case FOP_SQRT: return FN(nan1)(c, a); // NaN in, or negative -> default NaN
    case FOP_MADD:
        if (FN(isnan)(x) || FN(isnan)(y) || FN(isnan)(z)) {
            if (FN(isqnan)(x) && ((FN(isinf)(y) && FN(iszero)(z)) || (FN(iszero)(y) && FN(isinf)(z))))
                return FN(fv)(DNAN);
            return FN(nan3)(c, a, b, d);
        }
        return FN(fv)(DNAN);
    case FOP_MULX:
        if (!nan) return FN(fv)(((x ^ y) & SGN) | FN(fb)(K(2)));
        break;
    case FOP_RECPS:
        if (!nan) return K(2);
        break;
    case FOP_RSQRTS:
        if (!nan) {
            if ((FN(isinf)(x) && FN(iszero)(y)) || (FN(iszero)(x) && FN(isinf)(y))) return K(1.5);
            return FN(rsqrts)(a, b);
        }
        break;
    case FOP_NMUL: return FN(neg)(FN(nan2)(c, a, b));
    case FOP_ABD: return FN(fv)(FN(fb)(FN(nan2)(c, a, b)) & ~SGN);
    }
    return FN(nan2)(c, a, b);
}

// FMAX/FMIN/FMAXNM/FMINNM (operands already flushed)
SI T FN(minmax)(Cpu *c, int op, T a, T b) {
    U x = FN(fb)(a), y = FN(fb)(b);
    if (__builtin_expect(FN(isnan)(x) || FN(isnan)(y), 0)) {
        if (op == FOP_MAXNM || op == FOP_MINNM) {
            if (FN(isqnan)(x) && !FN(isnan)(y)) return b;
            if (FN(isqnan)(y) && !FN(isnan)(x)) return a;
        }
        return FN(nan2)(c, a, b);
    }
    if (op == FOP_MAX || op == FOP_MAXNM) return a == b ? FN(fv)(x & y) : a > b ? a : b;
    return a == b ? FN(fv)(x | y) : a < b ? a : b;
}
#define FMINMAX(op) ((op) >= FOP_MAX && (op) <= FOP_MINNM)

// FPCR.FZ / RMode path: flush inputs, round in the FPCR mode, flush tiny results (tininess is detected
// before rounding on ARM: a result rounded up to the smallest normal is recomputed toward zero).
SN T FN(slow)(Cpu *c, int op, T a, T b, T d) {
#pragma STDC FENV_ACCESS ON
    uint64_t fpcr = c->fpcr;
    if (fpcr & FPCR_FZ) a = FN(flush)(a), b = FN(flush)(b), d = FN(flush)(d);
    if (FMINMAX(op)) return FN(minmax)(c, op, a, b);
    int old = simd_host_round();
    simd_set_host_round(simd_fe_mode(fpcr));
    volatile T va = a, vb = b, vd = d;
    volatile T vr = op == FOP_RSQRTS ? FN(rsqrts)(va, vb) : FCALC(op, va, vb, vd, K, __builtin_elementwise_fma);
    T r = vr;
    if (FBAD(op, r)) vr = FN(fix)(c, op, a, b, d), r = vr;
    if ((fpcr & FPCR_FZ) && (FN(fb)(r) & ~SGN) <= MINN && !FN(iszero)(FN(fb)(r))) {
        if ((FN(fb)(r) & ~SGN) == MINN) {
            simd_set_host_round(FE_TOWARDZERO);
            volatile T vz = FCALC(op, va, vb, vd, K, __builtin_elementwise_fma);
            if ((FN(fb)(vz) & ~SGN) < MINN) r = FN(fv)(FN(fb)(r) & SGN);
        } else {
            r = FN(fv)(FN(fb)(r) & SGN);
        }
    }
    simd_set_host_round(old);
    return r;
}

// FPCR.FZ changes an operation only if it sees a subnormal (input or result) or a result rounded up to the
// smallest normal from a tiny value. Otherwise the bits are the ones without FZ, so the inline code only looks for
// those values and leaves the work to cold(), one copy per file instead of one per game operation (inline it added
// 37 % to the game code, #38). The operands are looked at before computing: a subnormal in the FPU costs a
// processor assist. The check, 0 < |x| <= smallest normal, is one unsigned comparison (zero wraps around to the top).
SI int FN(fzhit)(T x) { return (U)((FN(fb)(x) << 1) - 2) >> (MB + 1) == 0; }
// (the operands of a scalar operation at once, in one vector register: shorter and faster than one test each)
SI int FN(fzhit3)(T a, T b, T d) {
    typedef T T4 __attribute__((vector_size(4 * sizeof(T))));
    typedef U U4 __attribute__((vector_size(4 * sizeof(T))));
    T4 v = {a, b, d, 0};
    return __builtin_reduce_or(((((U4)v << 1) - 2) >> (MB + 1)) == 0) != 0;
}
// (d is the constant 0 except in MADD, and its test folds away; sqrt, max and min cannot produce a tiny result)
#define FZRES(op) ((op) != FOP_SQRT && !FMINMAX(op))

// What the inline code does not finish: RMode, NaN results and, under FZ, the values it flushes. FZ with
// round-to-nearest stays in the host's rounding, bit for bit like the slow path: flush the inputs (addend
// included), compute with an exact FMA, flush a subnormal result to signed zero, and send only a result equal to
// the smallest normal to the slow path (it may have rounded up from a pre-rounding tiny value, which ARM flushes
// but x86 does not).
SN T FN(cold)(Cpu *c, int op, T a, T b, T d) {
    uint64_t fpcr = c->fpcr;
    if (fpcr & FPCR_RM) return FN(slow)(c, op, a, b, d); // only RMode needs the host round
    if (!(fpcr & FPCR_FZ)) return FN(fix)(c, op, a, b, d); // (a NaN result, or RSQRTS overflow)
    a = FN(flush)(a), b = FN(flush)(b), d = FN(flush)(d);
    if (FMINMAX(op)) return FN(minmax)(c, op, a, b);
    T r = FCALC(op, a, b, d, K, __builtin_elementwise_fma);
    if (FBAD(op, r)) r = FN(fix)(c, op, a, b, d);
    U ru = FN(fb)(r);
    if ((ru & ~SGN) < MINN) return FN(fv)(ru & SGN);
    if ((ru & ~SGN) == MINN) return FN(slow)(c, op, a, b, d);
    return r;
}

// Scalar FP op (constant op folds the selection).
SI T FN(op)(Cpu *c, int op, T a, T b, T d) {
    uint64_t fpcr = c->fpcr;
    if (__builtin_expect(fpcr & FPCR_RM, 0)) return FN(cold)(c, op, a, b, d);
    if (FMINMAX(op)) {
        if ((fpcr & FPCR_FZ) && __builtin_expect(FN(fzhit)(a) | FN(fzhit)(b), 0)) return FN(cold)(c, op, a, b, d);
        return FN(minmax)(c, op, a, b);
    }
    if ((fpcr & FPCR_FZ) && (FFMA_INEXACT(op) || __builtin_expect(FN(fzhit3)(a, b, d), 0)))
        return FN(cold)(c, op, a, b, d);
    T r = FCALC(op, a, b, d, K, FFMA);
    if ((fpcr & FPCR_FZ) && FZRES(op) && __builtin_expect(FN(fzhit)(r), 0)) return FN(cold)(c, op, a, b, d);
    if (__builtin_expect(FBAD(op, r), 0)) return FN(cold)(c, op, a, b, d);
    return r;
}

SI VTU FN(vsel)(VTS m, VTU x, VTU y) { return (x & (VTU)m) | (y & ~(VTU)m); }

SI VT FN(vfz)(Cpu *c, VT a) {
    if (__builtin_expect(c->fpcr & FPCR_FZ, 0)) {
        VTU u = (VTU)a, mag = u & ~((VTU){} + SGN);
        VTS den = (mag != 0) & ((u & EXPM) == 0);
        a = (VT)FN(vsel)(den, u & SGN, u);
    }
    return a;
}

// fzhit() for lanes: the key of a lane it flags is below every other one, so the operands' minimum is enough
SI VTU FN(vfzkey)(VT x) { return ((VTU)x << 1) - 2; }
SI VTU FN(vmin)(VTU x, VTU y) { return __builtin_elementwise_min(x, y); }
SI int FN(vfzhit)(VTU key) { return __builtin_reduce_or((key >> (MB + 1)) == 0) != 0; }

// FMAX/FMIN/FMAXNM/FMINNM of lanes without NaNs
SI VT FN(vpick)(int op, VT a, VT b) {
    VTU x = (VTU)a, y = (VTU)b;
    if (op == FOP_MAX || op == FOP_MAXNM) return (VT)FN(vsel)(a > b, x, FN(vsel)(a == b, x & y, y));
    return (VT)FN(vsel)(a < b, x, FN(vsel)(a == b, x | y, y));
}

// Vector cold(): with FZ and round-to-nearest the lanes stay vectorial (flush inputs, exact FMA, flush
// subnormal results); RMode, a NaN, or a lane landing exactly on the smallest normal (possible pre-rounding
// tiny) runs all lanes through the scalar path.
SN VT FN(vcold)(Cpu *c, int op, VT a, VT b, VT d) {
    uint64_t fpcr = c->fpcr;
    VT r;
    if ((fpcr & (FPCR_FZ | FPCR_RM)) == FPCR_FZ) {
        a = FN(vfz)(c, a), b = FN(vfz)(c, b), d = FN(vfz)(c, d);
        if (FMINMAX(op)) {
            if (!__builtin_reduce_or((a != a) | (b != b))) return FN(vpick)(op, a, b);
        } else {
            r = FCALC(op, a, b, d, VK, __builtin_elementwise_fma);
            VTU ru = (VTU)r, mag = ru & ~((VTU){} + SGN);
            if (!__builtin_reduce_or(FBAD(op, r)) && !__builtin_reduce_or(mag == ((VTU){} + MINN))) {
                VTS den = (mag != 0) & (mag < ((VTU){} + MINN));
                return (VT)FN(vsel)(den, ru & ((VTU){} + SGN), ru);
            }
        }
    }
    for (int i = 0; i < NL; i++) r[i] = FN(op)(c, op, a[i], b[i], d[i]);
    return r;
}

// Vector FP op: native lanes; what needs more goes to vcold().
SI VT FN(vop)(Cpu *c, int op, VT a, VT b, VT d) {
    uint64_t fpcr = c->fpcr;
    if (__builtin_expect(fpcr & FPCR_RM, 0)) return FN(vcold)(c, op, a, b, d);
    if (FMINMAX(op)) {
        if ((fpcr & FPCR_FZ) && __builtin_expect(FN(vfzhit)(FN(vmin)(FN(vfzkey)(a), FN(vfzkey)(b))), 0))
            return FN(vcold)(c, op, a, b, d);
        if (__builtin_expect(__builtin_reduce_or((a != a) | (b != b)) != 0, 0)) return FN(vcold)(c, op, a, b, d);
        return FN(vpick)(op, a, b);
    }
    if ((fpcr & FPCR_FZ) && (FFMA_INEXACT(op) || __builtin_expect(FN(vfzhit)(FN(vmin)(FN(vfzkey)(a),
                                     FN(vmin)(FN(vfzkey)(b), FN(vfzkey)(d)))), 0)))
        return FN(vcold)(c, op, a, b, d);
    VT r = FCALC(op, a, b, d, VK, FFMA);
    if ((fpcr & FPCR_FZ) && FZRES(op) && __builtin_expect(FN(vfzhit)(FN(vfzkey)(r)), 0))
        return FN(vcold)(c, op, a, b, d);
    if (__builtin_expect(__builtin_reduce_or(FBAD(op, r)) != 0, 0)) return FN(vcold)(c, op, a, b, d);
    return r;
}

// ---- compares
SI uint64_t FN(cmp)(Cpu *c, T a, T b) { // FCMP NZCV
    a = FN(fz)(c, a), b = FN(fz)(c, b);
    return a == b ? 0x60000000ull : a < b ? 0x80000000ull : a > b ? 0x20000000ull : 0x30000000ull;
}
// FCMEQ/FCMGE/FCMGT/FACGE/FACGT (op 0..4)
SI VTU FN(vcmp)(Cpu *c, int op, VT a, VT b) {
    a = FN(vfz)(c, a), b = FN(vfz)(c, b);
    if (op >= 3) a = __builtin_elementwise_abs(a), b = __builtin_elementwise_abs(b);
    switch (op) {
    case 0: return (VTU)(a == b);
    case 1: case 3: return (VTU)(a >= b);
    default: return (VTU)(a > b);
    }
}

// ---- rounding to integral (FRINT*): rm 0 N, 1 P, 2 M, 3 Z, 4 A; 5 X / 6 I = FPCR mode
// (rint = ties-to-even: the host stays in round-to-nearest outside the slow paths; no roundeven in MinGW's CRT)
SI T FN(rnd)(T x, int rm) {
    switch (rm) {
    case 0: return __builtin_elementwise_rint(x);
    case 1: return __builtin_elementwise_ceil(x);
    case 2: return __builtin_elementwise_floor(x);
    case 3: return __builtin_elementwise_trunc(x);
    default: return __builtin_elementwise_round(x);
    }
}
SI T FN(frint)(Cpu *c, T x, int rm) {
    x = FN(fz)(c, x);
    if (rm >= 5) rm = (int)((c->fpcr >> 22) & 3);
    T r = FN(rnd)(x, rm);
    if (__builtin_expect(r != r, 0)) r = FN(nan1)(c, x);
    return r;
}
SI VT FN(vfrint)(Cpu *c, VT x, int rm) {
    x = FN(vfz)(c, x);
    if (rm >= 5) rm = (int)((c->fpcr >> 22) & 3);
    VT r;
    switch (rm) {
    case 0: r = __builtin_elementwise_rint(x); break;
    case 1: r = __builtin_elementwise_ceil(x); break;
    case 2: r = __builtin_elementwise_floor(x); break;
    case 3: r = __builtin_elementwise_trunc(x); break;
    default: r = __builtin_elementwise_round(x); break;
    }
    if (__builtin_expect(__builtin_reduce_or(r != r) != 0, 0))
        for (int i = 0; i < NL; i++)
            if (r[i] != r[i]) r[i] = FN(nan1)(c, x[i]);
    return r;
}

// ---- FP -> integer (FCVT[NPMZA][SU], fixed point): saturating, NaN -> 0. ib = 32/64.
SI uint64_t FN(toint)(Cpu *c, T x, int rm, int fbits, int ib, int uns) {
    x = FN(fz)(c, x);
    if (fbits) x = x * (T)(1ull << (fbits - 1)) * K(2);
    T r = FN(rnd)(x, rm);
    if (r != r) return 0;
    if (uns) {
        if (r <= K(0)) return 0;
        if (ib == 32) return r >= K(4294967296.0) ? 0xffffffffull : (uint32_t)r;
        return r >= K(18446744073709551616.0) ? ~0ull : (uint64_t)r;
    }
    if (ib == 32) return r >= K(2147483648.0) ? 0x7fffffffull : r < K(-2147483648.0) ? 0x80000000ull : (uint32_t)(int32_t)r;
    return r >= K(9223372036854775808.0) ? 0x7fffffffffffffffull : r < K(-9223372036854775808.0) ? 0x8000000000000000ull
                                                                                              : (uint64_t)(int64_t)r;
}

// ---- integer -> FP (SCVTF/UCVTF, fixed point), rounded in the FPCR mode
SN T FN(fromint_slow)(Cpu *c, uint64_t v, int ib, int uns, int fbits) {
#pragma STDC FENV_ACCESS ON
    int old = simd_host_round();
    simd_set_host_round(simd_fe_mode(c->fpcr));
    volatile uint64_t vv = v;
    volatile T r;
    if (uns) r = ib == 32 ? (T)(uint32_t)vv : (T)vv;
    else r = ib == 32 ? (T)(int32_t)vv : (T)(int64_t)vv;
    simd_set_host_round(old);
    T x = r;
    if (fbits) x = x / (T)(1ull << (fbits - 1)) / K(2);
    return x;
}
SI T FN(fromint)(Cpu *c, uint64_t v, int ib, int uns, int fbits) {
    if (__builtin_expect(c->fpcr & FPCR_RM, 0)) return FN(fromint_slow)(c, v, ib, uns, fbits);
    T r;
    if (uns) r = ib == 32 ? (T)(uint32_t)v : (T)v;
    else r = ib == 32 ? (T)(int32_t)v : (T)(int64_t)v;
    if (fbits) r = r / (T)(1ull << (fbits - 1)) / K(2);
    return r;
}

// ---- reciprocal estimates (bit-exact ARMv8.0 pseudocode)
SI T FN(recpe)(Cpu *c, T a) {
    U x = FN(fb)(FN(fz)(c, a)), s = x & SGN;
    if (FN(isnan)(x)) return FN(nan1)(c, a);
    if (FN(isinf)(x)) return FN(fv)(s);
    if (FN(iszero)(x)) return FN(fv)(s | EXPM);
    U mag = x & ~SGN;
    if (mag < ((U)1 << (MB - 2))) { // |x| < 2^(emin - 2): result overflows
        int rm = (c->fpcr >> 22) & 3;
        int inf = rm == 0 || (rm == 1 && !s) || (rm == 2 && s);
        return FN(fv)(s | (inf ? EXPM : EXPM - 1));
    }
    int64_t e = (int64_t)(mag >> MB);
    U frac = mag & (((U)1 << MB) - 1);
    if ((c->fpcr & FPCR_FZ) && e >= (int64_t)((1 << EB) - 3)) return FN(fv)(s); // result would be tiny
    if (e == 0) {
        if (!(frac >> (MB - 1))) e = -1, frac = (frac << 2) & (((U)1 << MB) - 1);
        else frac = (frac << 1) & (((U)1 << MB) - 1);
    }
    int scaled = 256 | (int)(frac >> (MB - 8));
    int64_t re = (int64_t)((1 << EB) - 3) - e;
    U est = (U)simd_recip_tab[scaled - 256]; // 8 fraction bits
    U f = est << (MB - 8);
    if (re == 0) f = (f >> 1) | ((U)1 << (MB - 1));
    else if (re == -1) f = (f >> 2) | ((U)1 << (MB - 2)), re = 0;
    return FN(fv)(s | ((U)re << MB) | f);
}
SI T FN(rsqrte)(Cpu *c, T a) {
    U x = FN(fb)(FN(fz)(c, a)), s = x & SGN;
    if (FN(isnan)(x)) return FN(nan1)(c, a);
    if (FN(iszero)(x)) return FN(fv)(s | EXPM);
    if (s) return FN(fv)(DNAN);
    if (FN(isinf)(x)) return K(0);
    int64_t e = (int64_t)(x >> MB);
    U frac = x & (((U)1 << MB) - 1);
    if (e == 0) {
        while (!(frac >> (MB - 1))) frac <<= 1, e--;
        frac = (frac << 1) & (((U)1 << MB) - 1);
    }
    int scaled = (e & 1) ? 128 | (int)(frac >> (MB - 7)) : 256 | (int)(frac >> (MB - 8));
    int64_t re = ((int64_t)(3 * ((1 << (EB - 1)) - 1) - 1) - e) / 2; // (380 - e) / 2, (3068 - e) / 2
    U est = (U)simd_rsqrt_tab[scaled - 128];
    return FN(fv)(((U)re << MB) | (est << (MB - 8)));
}
SI T FN(recpx)(Cpu *c, T a) {
    U x = FN(fb)(FN(fz)(c, a)), s = x & SGN;
    if (FN(isnan)(x)) return FN(nan1)(c, a);
    if (!(x & EXPM)) return FN(fv)(s | (EXPM - MINN));
    return FN(fv)(s | (~x & EXPM));
}

#undef FN
#undef SGN
#undef EXPM
#undef QB
#undef DNAN
#undef MINN
#undef VK
#undef K
#undef FZRES
