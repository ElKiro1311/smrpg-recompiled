// (SMRPG) A C# exception out of a script method that Unity called, caught where the game catches it on the Switch.
//
// The game is Unity with IL2CPP: a C# exception is a C++ throw of an Il2CppExceptionWrapper, and recompiled code can't
// unwind a throw to its catch (runtime/hle/warp.c rt_cxa_throw: every throw ended the game). Unity calls a script's
// Start, Update, a coroutine's next step... through IL2CPP's Runtime::Invoke (main 0x7000070e14), whose catch (its
// landing pad 0x7000070e78) takes any C# exception, hands it to Unity (*exc, through the GC's write barrier
// 0x70000c20e8) and returns NULL: Unity logs it and the game goes on. Issue #11: at the end of the mine cart ride, the
// scene outside Moleville's mine starts DukatiMountainOutLightController, whose Start (0x7001da0fe0) sets the
// intensity of its subLight, a light that scene never set: a NullReferenceException, caught there on the console;
// here the game closed (code 3).
//
// Runtime::Invoke calls InvokeWithThrow (0x7000070ec8), which calls the method's invoker with an indirect call (blr x8,
// so rt_dispatch) from one of three places: INVOKE_SITE_VOID / _REF / _VALUE are their return addresses. When that
// InvokeWithThrow was called by Runtime::Invoke (the return address in its frame is RUNTIME_INVOKE_RET), rt_dispatch
// hands the call to rt_il2cpp_invoke: a catch point (setjmp, and the guest registers a call keeps). A throw of an
// Il2CppExceptionWrapper goes back to the innermost catch point of its thread (rt_il2cpp_catch, from rt_cxa_throw: a
// longjmp, which drops recompiled code and HLE functions, as a reboot does: runtime/kernel.c) only if the console
// would run nothing in between: every frame of the guest's frame chain, from the throw up to the invoker call, must
// have no landing pad for its call in the game's own C++ unwind tables (MOD0's .eh_frame_hdr, the function's FDE, its
// LSDA: no cleanup - a destructor, a lock to give back - and no catch - a C# try/catch/finally, which IL2CPP turns
// into C++ catches), its function must keep a frame record, and the chain must reach that call (a call from the
// runtime's own code - guest_call, return address 0 - breaks it). Then the outcome is the console's: the method's
// frames are gone, and Runtime::Invoke returns NULL with the exception in *exc. (InvokeWithThrow itself goes on after
// the call as after a return, with an empty result - its result buffer zeroed - rather than being unwound: it has no
// landing pad at those calls either, and what it does next is box that result, which Unity doesn't read when *exc is
// set.)
// Anything else ends the game as before, with the reason in the log. LARECOMP_IL2CPP_CATCH=0: every throw ends it.
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game_addresses.h"
#include "../hle.h"

// main 1.0.0 (smrpg_addr: the same places in 1.0.1)
#define RUNTIME_INVOKE_RET 0x7000070e68ull  // Runtime::Invoke, after its call of InvokeWithThrow
#define INVOKE_SITE_VOID 0x7000070f1cull    // InvokeWithThrow, after its invoker call for a method returning nothing,
#define INVOKE_SITE_REF 0x7000070f48ull     //   a reference (its result at fp-0x10, zeroed before the call),
#define INVOKE_SITE_VALUE 0x7000071000ull   //   a value type (its result in a buffer at x20, the size of x19's class)
#define GC_WRITE_BARRIER 0x70000c20e8ull    // (void **slot, void *value): *slot = value, and the GC told

extern uint64_t g_invoke_site_lo, g_invoke_site_span;  // runtime/dispatch.c: rt_dispatch's range for those calls
GuestFn rt_dispatch_fn(Cpu *c);                         // runtime/dispatch.c: the function at c->pc

static int s_on;
static uint64_t s_ret, s_void, s_ref, s_value, s_barrier, s_free;
static uint64_t s_hdr[2];  // the .eh_frame_hdr of main and of sdk (0: none)
static const uint64_t s_null_ref[2];  // what a by-reference result points at when its method threw: null

typedef struct CatchPoint {
    jmp_buf jb;
    struct CatchPoint *prev;
    uint64_t site, method;  // the invoker call's return address; the MethodInfo it calls (x1)
    uint64_t x[13];         // x18..x30 at the call
    uint64_t sp, fpcr;
    __uint128_t v[8];       // v8..v15
    uint64_t thrown;        // (set by the throw) the Il2CppExceptionWrapper
} CatchPoint;
static __thread CatchPoint *t_catch;

static uint64_t eh_frame_hdr(uint64_t base) {  // (MOD0: +4 holds its offset; +0x10, its .eh_frame_hdr's)
    uint64_t mod = base + LD32(base + 4);
    if (LD32(mod) != 0x30444f4du) return 0;  // "MOD0"
    uint64_t hdr = mod + (uint64_t)(int64_t)(int32_t)LD32(mod + 0x10);
    // version 1; the table: a 4-byte count (udata4), entries of two 4-byte offsets from hdr (datarel | sdata4)
    return LD8(hdr) == 1 && LD8(hdr + 2) == 0x03 && LD8(hdr + 3) == 0x3b ? hdr : 0;
}

void rt_il2cpp_catch_init(void) {  // (runtime/dispatch.c dispatch_init: the game's version and modules are known)
    const char *e = getenv("LARECOMP_IL2CPP_CATCH");
    s_on = !g_game_las && !(e && atoi(e) == 0);
    if (!s_on) return;
    s_ret = smrpg_addr(RUNTIME_INVOKE_RET);
    s_void = smrpg_addr(INVOKE_SITE_VOID);
    s_ref = smrpg_addr(INVOKE_SITE_REF);
    s_value = smrpg_addr(INVOKE_SITE_VALUE);
    s_barrier = smrpg_addr(GC_WRITE_BARRIER);
    s_free = loader_find_symbol("__cxa_free_exception");
    s_hdr[0] = eh_frame_hdr(MAIN_BASE);
    s_hdr[1] = eh_frame_hdr(SDK_BASE);
    if (!s_ret || !s_void || !s_ref || !s_value || !s_barrier || !s_hdr[0]) {
        LOG("[throw] C# exceptions can't be caught where the console catches them (an address or table missing)\n");
        s_on = 0;
        return;
    }
    uint64_t lo = s_void, hi = s_void;
    if (s_ref < lo) lo = s_ref;
    if (s_value < lo) lo = s_value;
    if (s_ref > hi) hi = s_ref;
    if (s_value > hi) hi = s_value;
    g_invoke_site_span = hi - lo;
    g_invoke_site_lo = lo;
}

// ---------------------------------------------------------------- the game's C++ unwind tables (DWARF, LSDA)
static uint64_t uleb(uint64_t *p) {
    uint64_t r = 0;
    for (unsigned s = 0; s < 64; s += 7) {
        uint8_t b = LD8((*p)++);
        r |= (uint64_t)(b & 0x7f) << s;
        if (!(b & 0x80)) break;
    }
    return r;
}

static int64_t sleb(uint64_t *p) {
    uint64_t r = 0;
    unsigned s = 0;
    uint8_t b;
    do {
        b = LD8((*p)++);
        r |= (uint64_t)(b & 0x7f) << s;
        s += 7;
    } while ((b & 0x80) && s < 64);
    if ((b & 0x40) && s < 64) r |= ~0ull << s;
    return (int64_t)r;
}

// A DW_EH_PE-encoded value at *p (moves *p past it); false: an encoding this game doesn't use
static bool enc_read(uint64_t *p, uint8_t e, uint64_t *out) {
    uint64_t at = *p, v;
    switch (e & 0x0f) {
    case 0x00: case 0x04: case 0x0c: v = LD64(at); *p += 8; break;
    case 0x01: v = uleb(p); break;
    case 0x02: v = LD16(at); *p += 2; break;
    case 0x03: v = LD32(at); *p += 4; break;
    case 0x09: v = (uint64_t)sleb(p); break;
    case 0x0a: v = (uint64_t)(int64_t)(int16_t)LD16(at); *p += 2; break;
    case 0x0b: v = (uint64_t)(int64_t)(int32_t)LD32(at); *p += 4; break;
    default: return false;
    }
    switch (e & 0x70) {
    case 0x00: break;
    case 0x10: v += at; break;  // pc-relative
    default: return false;
    }
    if (e & 0x80) v = LD64(v);  // indirect
    *out = v;
    return true;
}

// What the console's unwinding runs in the frame of return address `ret`: NULL nothing (no LSDA, or no landing pad for
// that call), else what (a cleanup, a catch, std::terminate...), and *where the landing pad
static const char *frame_runs(uint64_t ret, uint64_t *where) {
    uint64_t ip = ret - 1, hdr = ip >= SDK_BASE ? s_hdr[1] : ip >= MAIN_BASE ? s_hdr[0] : 0;
    *where = 0;
    if (!hdr) return "code without unwind tables";
    uint32_t lo = 0, hi = LD32(hdr + 8);
    uint64_t table = hdr + 12;
    while (lo < hi) {  // the last entry starting at or before ip
        uint32_t mid = lo + (hi - lo) / 2;
        if (hdr + (uint64_t)(int64_t)(int32_t)LD32(table + 8ull * mid) <= ip) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return "code without unwind tables";
    uint64_t fde = hdr + (uint64_t)(int64_t)(int32_t)LD32(table + 8ull * (lo - 1) + 4);
    if (!LD32(fde) || LD32(fde) == 0xffffffffu) return "an unwind entry it can't read";
    uint64_t body = fde + 4, cie = body - LD32(body), p = cie + 8;  // (CIE: length, id, version...)
    uint8_t version = LD8(p++);
    char aug[8];
    int n = 0;
    while (LD8(p) && n < 7) aug[n++] = (char)LD8(p++);
    if (LD8(p++)) return "an unwind entry it can't read";
    aug[n] = 0;
    uleb(&p);  // (code alignment)
    sleb(&p);  // (data alignment)
    if (version == 1) p++;
    else uleb(&p);  // (return address register)
    uint8_t lsda_enc = 0xff, fde_enc = 0;
    if (aug[0] == 'z') {
        uleb(&p);
        for (int i = 1; aug[i]; i++) {
            uint64_t skip;
            if (aug[i] == 'P') {
                uint8_t pe = LD8(p++);
                if (!enc_read(&p, pe & 0x7f, &skip)) return "an unwind entry it can't read";
            } else if (aug[i] == 'L') lsda_enc = LD8(p++);
            else if (aug[i] == 'R') fde_enc = LD8(p++);
            else if (aug[i] != 'S' && aug[i] != 'B') return "an unwind entry it can't read";
        }
    } else if (aug[0]) return "an unwind entry it can't read";
    p = body + 4;
    uint64_t start, range, lsda = 0;
    if (!enc_read(&p, fde_enc, &start) || !enc_read(&p, fde_enc & 0x0f, &range)) return "an unwind entry it can't read";
    if (ip < start || ip - start >= range) return "code without unwind tables";
    // The frame chain is exact through this function only if it keeps its frame record at x29 (an `add x29, sp, #n`
    // before the call): a few hundred of the game's functions, library code built without frame pointers, don't, and
    // through one of them the chain would skip its caller's frame.
    uint64_t at = start, call = ip - 3;
    while (at < call && at - start < 4 * 256 && (LD32(at) & 0xffc003ffu) != 0x910003fdu) at += 4;
    if (at >= call || at - start >= 4 * 256) {
        *where = start;
        return "no frame record (the frame chain would skip its caller)";
    }
    if (aug[0] == 'z') {
        uleb(&p);  // (augmentation data length)
        uint64_t q = p, raw;
        if (lsda_enc != 0xff) {  // (as libunwind: a zero before relocation means no LSDA)
            if (!enc_read(&q, lsda_enc & 0x0f, &raw)) return "an unwind entry it can't read";
            q = p;
            if (raw && !enc_read(&q, lsda_enc, &lsda)) return "an unwind entry it can't read";
        }
    }
    if (!lsda) return NULL;
    // The LSDA: landing pad base, type table, call-site table (start, length, landing pad, action), as
    // __gxx_personality_v0 reads it
    p = lsda;
    uint8_t lp_enc = LD8(p++);
    uint64_t lpstart = start;
    if (lp_enc != 0xff && !enc_read(&p, lp_enc, &lpstart)) return "an unwind entry it can't read";
    if (LD8(p++) != 0xff) uleb(&p);  // (the type table's offset)
    uint8_t cs_enc = LD8(p++);
    uint64_t cs_len = uleb(&p), end = p + cs_len, off = ip - start;
    while (p < end) {
        uint64_t s, len, lp;
        if (!enc_read(&p, cs_enc, &s) || !enc_read(&p, cs_enc, &len) || !enc_read(&p, cs_enc, &lp))
            return "an unwind entry it can't read";
        uint64_t action = uleb(&p);
        if (off < s) break;
        if (off - s < len) {
            if (!lp) return NULL;
            *where = lpstart + lp;
            return action ? "a catch (a C# try/catch/finally, or the C++ one)" : "a cleanup (a destructor)";
        }
    }
    return "no entry for that call (the console would call std::terminate)";
}

// ---------------------------------------------------------------- the throw's description
static bool guest_ptr(uint64_t p) { return p >= GUEST_LO && p < GUEST_HI && !(p & 7); }

static const char *guest_str(uint64_t p) {  // a C string of the game's (metadata names), "?" if not one
    return p >= GUEST_LO && p < GUEST_HI ? (const char *)(uintptr_t)p : "?";
}

// " System.NullReferenceException ("message")" for the Il2CppExceptionWrapper `thrown`, "" if it isn't readable
void rt_il2cpp_describe(uint64_t thrown, char *out, size_t size) {
    out[0] = 0;
    uint64_t ex = guest_ptr(thrown) ? LD64(thrown) : 0, k = guest_ptr(ex) ? LD64(ex) : 0;
    if (!guest_ptr(k)) return;
    const char *ns = guest_str(LD64(k + 0x18));  // (Il2CppClass: +0x10 name, +0x18 namespace)
    int n = snprintf(out, size, " %.60s%s%.80s", ns, *ns ? "." : "", guest_str(LD64(k + 0x10)));
    uint64_t msg = LD64(ex + 0x18);  // (System.Exception._message; a string: +0x10 its length, +0x14 UTF-16)
    if (n < 0 || (size_t)n + 8 >= size || !guest_ptr(msg)) return;
    int32_t len = (int32_t)LD32(msg + 0x10);
    size_t at = (size_t)n;
    out[at++] = ' ', out[at++] = '(', out[at++] = '"';
    for (int32_t i = 0; i < len && i < 200 && at + 6 < size; i++) {
        uint16_t ch = LD16(msg + 0x14 + 2ull * (uint64_t)i);
        out[at++] = ch >= 0x20 && ch < 0x7f ? (char)ch : '?';
    }
    out[at++] = '"', out[at++] = ')', out[at] = 0;
}

// ---------------------------------------------------------------- catch points
// (rt_dispatch) an indirect call whose return address is in [g_invoke_site_lo, + g_invoke_site_span]: an invoker call
// of InvokeWithThrow, a catch point when Runtime::Invoke called that InvokeWithThrow
void rt_il2cpp_invoke(Cpu *c) {
    GuestFn f = rt_dispatch_fn(c);
    uint64_t site = c->x[30];
    CatchPoint *in = t_catch;
    if ((site != s_void && site != s_ref && site != s_value) || LD64(c->x[29] + 8) != s_ret ||
        (in && in->site == site && in->x[29 - 18] == c->x[29] && in->sp == c->sp)) {
        f(c);  // (the last: the invoker's tail call of the method, x30 still the site: its call's catch point has it)
        return;
    }
    CatchPoint cp;
    cp.prev = t_catch;
    cp.site = site;
    cp.method = c->x[1];
    memcpy(cp.x, &c->x[18], sizeof cp.x);
    cp.sp = c->sp;
    cp.fpcr = c->fpcr;
    memcpy(cp.v, &c->v[8], sizeof cp.v);
    cp.thrown = 0;
    t_catch = &cp;
    if (!setjmp(cp.jb)) {
        f(c);
        t_catch = cp.prev;
        return;
    }
    // Caught (rt_il2cpp_catch): the call returns, as Runtime::Invoke's catch would have it
    volatile CatchPoint *vp = &cp;
    t_catch = vp->prev;
    memcpy(&c->x[18], (const void *)vp->x, sizeof cp.x);  // (x30: the return address, as after the call)
    c->sp = vp->sp;
    c->fpcr = vp->fpcr;
    memcpy(&c->v[8], (const void *)vp->v, sizeof cp.v);
    uint64_t fp = c->x[29], thrown = vp->thrown;
    if (site == s_ref) {  // (x23: the MethodInfo; +0x28 its return type, whose +0xb bit 5 says "by reference")
        uint64_t type = LD64(c->x[23] + 0x28);
        if (guest_ptr(type) && (LD8(type + 0xb) & 0x20)) ST64(fp - 0x10, (uint64_t)(uintptr_t)s_null_ref);
    } else if (site == s_value) {  // (x19: the result's class, +0xf8 its instance size; x20: the buffer)
        uint64_t size = ((uint64_t)LD32(c->x[19] + 0xf8) - 1) & ~0xfull;
        if (size <= 0x10000) memset((void *)(uintptr_t)c->x[20], 0, size);
    }
    uint64_t exc = LD64(fp + 0x38);  // (Runtime::Invoke's exc, its x19, kept by InvokeWithThrow at fp + 0x38)
    if (exc) {
        c->x[0] = exc, c->x[1] = LD64(thrown);
        guest_call(c, s_barrier);
    }
    if (s_free) {  // (what its catch's __cxa_end_catch does with the wrapper)
        c->x[0] = thrown;
        guest_call(c, s_free);
    }
    c->x[0] = 0;
}

// (runtime/hle/warp.c rt_cxa_throw) a throw of type `type` (its type_info's name): back to the innermost catch point,
// no return, if the console's catch there is the one that takes it with nothing run on the way; else why not
const char *rt_il2cpp_catch(Cpu *c, const char *type) {
    static char why[200];
    if (!s_on) return "C# exceptions aren't caught here (LARECOMP_IL2CPP_CATCH=0, or this game version)";
    if (strcmp(type, "22Il2CppExceptionWrapper")) return "not a C# exception";
    CatchPoint *cp = t_catch;
    if (!cp) return "not under a call of Unity's (IL2CPP's Runtime::Invoke) on this thread";
    uint64_t ret = c->x[30], fp = c->x[29], top = cp->x[29 - 18], chain[16];
    int depth = 0;
    for (; depth < 64; depth++) {
        uint64_t where;
        const char *runs = frame_runs(ret, &where);
        if (runs) {
            snprintf(why, sizeof why, "the frame of %llx has %s (%llx) for it", (unsigned long long)ret, runs,
                     (unsigned long long)where);
            return why;
        }
        if (depth < 16) chain[depth] = ret;
        if (!guest_ptr(fp)) return "the guest's frame chain breaks before Unity's call";
        uint64_t up = LD64(fp), next = LD64(fp + 8);
        if (up == top && next == cp->site) break;
        ret = next, fp = up;
    }
    if (depth == 64) return "the guest's frame chain doesn't reach Unity's call";
    static _Atomic unsigned count;
    unsigned nth = ++count;
    if (nth <= 20 || !(nth & (nth - 1))) {
        char what[320], frames[16 * 11 + 1] = "";
        rt_il2cpp_describe(c->x[0], what, sizeof what);
        for (int i = 0; i <= depth && i < 16; i++)
            snprintf(frames + strlen(frames), sizeof frames - strlen(frames), " %llx", (unsigned long long)chain[i]);
        uint64_t m = cp->method, k = guest_ptr(m) ? LD64(m + 0x20) : 0;  // (MethodInfo: +0x18 name, +0x20 class)
        LOG("[throw] C# exception%s out of %s.%s, caught where the game catches it on the Switch (IL2CPP's "
            "Runtime::Invoke, for Unity): the game goes on (%u so far)\n", what,
            guest_ptr(k) ? guest_str(LD64(k + 0x10)) : "?", guest_ptr(m) ? guest_str(LD64(m + 0x18)) : "?", nth);
        LOG("[throw]   frames:%s\n", frames);
    }
    cp->thrown = c->x[0];
    longjmp(cp->jb, 1);
}
