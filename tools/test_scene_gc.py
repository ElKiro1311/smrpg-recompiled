"""The stop at a scene change (issue #29). No game files. Two parts:
- the functions written for speed (tools/lifter.py emit_function_fast, tools/patches.py SMRPG_FAST: the garbage
  collector's mark loop) give the same registers, flags and memory as the plain translation: an invented guest function
  with what the mark loop has (a loop, prefetches, a jump table, calls, a call through a register, both kinds of tail
  call, flags that a callee leaves behind) is translated both ways, compiled and run on random data;
- our field walk for UnloadUnusedAssets (runtime/hle/scene_walk.c) on an invented set of classes and objects: which
  references it hands to the game, in which order; that a class is asked about once; and when it leaves the work to
  the game's code."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
MSYS = Path('C:/msys64/ucrt64/bin')  # (the Windows toolchain, when clang is not on the PATH)
sys.path.insert(0, str(ROOT / 'tools'))
sys.dont_write_bytecode = True

import lifter  # noqa: E402
import patches  # noqa: E402

BASE = 0x7000000000
HELPER = BASE + 0x1000  # a function outside the one under test
TABLE = BASE + 0x800  # its jump table (4 bytes)


def assemble(program):
    """[(label or None, word or f(pc, labels))] -> (words, {label: address})"""
    labels = {name: BASE + 4 * i for i, (name, _) in enumerate(program) if name}
    words = [w(BASE + 4 * i, labels) if callable(w) else w for i, (_, w) in enumerate(program)]
    return words, labels


def b(name):
    return lambda pc, at: 0x14000000 | (((at[name] - pc) >> 2) & 0x3FFFFFF)


def b_cs(name):
    return lambda pc, at: 0x54000002 | ((((at[name] - pc) >> 2) & 0x7FFFF) << 5)


def cbz(rt, name):
    return lambda pc, at: 0xB4000000 | ((((at[name] - pc) >> 2) & 0x7FFFF) << 5) | rt


def tbz0(rt, name):
    return lambda pc, at: 0x36000000 | ((((at[name] - pc) >> 2) & 0x3FFF) << 5) | rt


def adr(rd, name):
    def word(pc, at):
        off = (at[name] - pc) & 0x1FFFFF
        return 0x10000000 | ((off & 3) << 29) | ((off >> 2) << 5) | rd
    return word


def helper_call(link):
    return lambda pc, at: (0x94000000 if link else 0x14000000) | (((HELPER - pc) >> 2) & 0x3FFFFFF)


# x0: values, x1: how many, x2: where the running total goes, x3: the jump table, x4: which way out when x1 is 0
PROGRAM = [
    (None, 0xD10103FF),                  # sub sp, sp, #0x40
    (None, 0xF9001BFE),                  # str x30, [sp, #0x30]
    (None, 0xD2800013),                  # mov x19, #0
    (None, 0xD2800014),                  # mov x20, #0
    (None, cbz(1, 'empty')),             # cbz x1, empty
    ('loop', 0xEB01029F),                # cmp x20, x1
    (None, b_cs('done')),                # b.hs done
    (None, 0xF8747808),                  # ldr x8, [x0, x20, lsl #3]
    (None, 0xF9802000),                  # prfm pldl1keep, [x0, #64]
    (None, 0xF89F8000),                  # prfum pldl1keep, [x0, #-8]
    (None, 0x92400509),                  # and x9, x8, #3
    (None, 0xAA0303EC),                  # mov x12, x3
    (None, 0x3869698B),                  # ldrb w11, [x12, x9]
    (None, adr(10, 'case0')),            # adr x10, case0
    (None, 0x8B0B094B),                  # add x11, x10, x11, lsl #2
    ('br', 0xD61F0160),                  # br x11
    ('case0', 0x8B480A73),               # add x19, x19, x8, lsr #2
    (None, b('next')),
    ('case1', helper_call(True)),        # bl helper
    (None, 0x9A9F17EF),                  # cset x15, eq          (the flags the helper left)
    (None, 0x8B0F0273),                  # add x19, x19, x15
    (None, b('next')),
    ('case2', 0xD292000D),               # mov x13, #0x9000
    (None, 0xD63F01A0),                  # blr x13
    (None, b('next')),
    ('case3', 0xF101911F),               # cmp x8, #100
    (None, 0x9A9F810E),                  # csel x14, x8, xzr, hi
    (None, 0x8B0E0273),                  # add x19, x19, x14
    ('next', 0x91000694),                # add x20, x20, #1
    (None, 0xF8347853),                  # str x19, [x2, x20, lsl #3]
    (None, b('loop')),
    ('done', 0xF9401BFE),                # ldr x30, [sp, #0x30]
    (None, 0xAA1303E0),                  # mov x0, x19
    (None, 0x910103FF),                  # add sp, sp, #0x40
    (None, 0xD65F03C0),                  # ret
    ('empty', 0x910103FF),               # add sp, sp, #0x40
    (None, tbz0(4, 'through')),          # tbz x4, #0, through
    (None, helper_call(False)),          # b helper
    ('through', 0xD292000D),             # mov x13, #0x9000
    (None, 0xD61F01A0),                  # br x13
]


def plain(words):
    """The function as gen.py translates it: every register in *c, a label at every instruction."""
    lift = lifter.Lifter(BASE, 'c')
    end = BASE + 4 * len(words)
    out = ['void f_plain(Cpu *c) {']
    for i, w in enumerate(words):
        a = BASE + 4 * i
        ins = lift.lift(w, a)

        def jump(t):
            return f'goto L_{t:x};' if BASE <= t < end else 'f_helper(c); return;'

        if ins.kind == 'op':
            code = ins.code
        elif ins.kind == 'b':
            code = jump(ins.target)
        elif ins.kind == 'bcond':
            code = f'if ({ins.cond}) {{ {jump(ins.target)} }}'
        elif ins.kind == 'bl':
            code = f'c->x[30] = {lifter.hx(a + 4)}; f_helper(c);'
        elif ins.kind == 'blr':
            code = f'c->pc = {ins.target}; c->x[30] = {lifter.hx(a + 4)}; rt_dispatch(c);'
        elif ins.kind == 'br':
            cases = ' '.join(f'case {lifter.hx(t)}: goto L_{t:x};' for t in range(BASE, end, 4))
            code = f'switch ({ins.target}) {{ {cases} default: break; }} c->pc = {ins.target}; rt_dispatch(c); return;'
        elif ins.kind == 'ret':
            code = 'return;'
        else:
            raise AssertionError(f'{a:#x}: {ins.kind}')
        out.append(f'L_{a:x}:; {code}')
    out.append('}')
    return out


HARNESS = r'''
#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>

volatile int g_fnprof;
void fnprof_hit(uint64_t a, uint64_t lr, uint64_t x0) { (void)a; (void)lr; (void)x0; }
static unsigned calls;
void f_helper(Cpu *c) {  // reads and writes registers, flags and the stack, as a guest callee does
    calls++;
    ST64(c->sp + 8, c->x[30] + c->x[20]);
    c->x[19] = c->x[19] * 3 + c->x[8];
    c->x[9] ^= 0x55;
    c->nzcv = (c->x[8] & 4) ? 1ull << 30 : 1ull << 29;
}
void rt_dispatch(Cpu *c) {
    calls++;
    c->x[19] += c->pc ^ c->x[30];
    c->x[21] += 1;
    c->nzcv = 1ull << 31;
}
void rt_udf(Cpu *c, uint64_t pc) { (void)c; printf("udf %llx\n", (unsigned long long)pc); exit(3); }
'''

MAIN = r'''
static uint64_t seed = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed; }

static uint64_t values[72], totals[72], stack[32], kept_totals[72], kept_stack[32];

int main(void) {
    static const unsigned counts[] = {0, 1, 2, 7, 64};
    unsigned done = 0, total_calls = 0;
    for (int round = 0; round < 400; round++) {
        unsigned n = counts[round % 5];
        for (unsigned i = 0; i < 72; i++) values[i] = round & 1 ? rnd() % 256 : rnd();
        Cpu start = {0};
        for (int r = 0; r < 31; r++) start.x[r] = rnd();
        start.x[0] = (uint64_t)(values + 8);
        start.x[1] = n;
        start.x[2] = (uint64_t)totals;
        start.x[3] = (uint64_t)table;
        start.sp = (uint64_t)(stack + 24);
        start.nzcv = rnd() & 0xf0000000ull;
        Cpu a = start, z = start;
        memset(totals, 0, sizeof totals), memset(stack, 0, sizeof stack), calls = 0;
        f_plain(&a);
        unsigned a_calls = calls;
        memcpy(kept_totals, totals, sizeof totals), memcpy(kept_stack, stack, sizeof stack);
        memset(totals, 0, sizeof totals), memset(stack, 0, sizeof stack), calls = 0;
        FAST(&z);
        for (int r = 0; r < 31; r++)
            if (a.x[r] != z.x[r]) return printf("round %d n %u: x%d %llx != %llx\n", round, n, r,
                                                (unsigned long long)a.x[r], (unsigned long long)z.x[r]), 1;
        if (a.sp != z.sp || a.nzcv != z.nzcv) return printf("round %d n %u: sp or flags\n", round, n), 1;
        if (memcmp(kept_totals, totals, sizeof totals) || memcmp(kept_stack, stack, sizeof stack))
            return printf("round %d n %u: memory\n", round, n), 1;
        if (a_calls != calls) return printf("round %d n %u: calls %u != %u\n", round, n, a_calls, calls), 1;
        done++, total_calls += calls;
    }
    printf("ok %u rounds, %u calls\n", done, total_calls);
    return 0;
}
'''


WALK_HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cpu.h"

volatile int g_fnprof;
void fnprof_hit(uint64_t a, uint64_t lr, uint64_t x0) { (void)a; (void)lr; (void)x0; }
int g_gc_plain;
void rt_udf(Cpu *c, uint64_t pc) { (void)c; (void)pc; __builtin_trap(); }

#include "game_addresses.h"
#include "hle.h"

// ---- the invented game: classes, types, objects
static uint8_t heap[1 << 16];
static size_t top;
static uint64_t make(size_t n) {
    uint64_t at = (uint64_t)(uintptr_t)(heap + top);
    top += (n + 15) & ~(size_t)15;
    return at;
}
static uint64_t metadata[2], classes[32];
static unsigned nclasses, asked_fields, game_walks;
static uint64_t found[64];
static unsigned nfound;

static uint64_t klass(uint64_t parent, unsigned flags, int value_type) {
    uint64_t k = make(0x140);
    ST64(k + 0x10, make(16));
    ST32(k + 0x28, value_type ? 0x80110000u : 0x120000u);
    ST64(k + 0x58, parent);
    ST64(k + 0x80, make(16 * 0x20));
    ST16(k + 0x120, 0);
    ST8(k + 0x132, flags);
    classes[nclasses++] = k;
    return k;
}
static uint64_t handle(uint64_t k) {  // the metadata's definition of a class
    for (unsigned i = 0; i < nclasses; i++)
        if (classes[i] == k) return metadata[0] + LD32(metadata[1] + 0xa0) + 0x58ull * i;
    return 0;
}
static uint64_t type(unsigned code, unsigned attrs, uint64_t data) {
    uint64_t t = make(16);
    ST64(t, data);
    ST32(t + 8, attrs | code << 16);
    return t;
}
static uint64_t generic(uint64_t definition, uint64_t made) {  // Il2CppGenericClass
    uint64_t g = make(0x20);
    ST64(g, type(0x12, 0, handle(definition)));
    ST64(g + 0x18, made);
    return g;
}
static void field(uint64_t k, uint64_t t, int off) {
    unsigned n = LD16(k + 0x120);
    uint64_t f = LD64(k + 0x80) + 0x20 * n;
    ST64(f + 8, t);
    ST32(f + 0x18, off);
    ST16(k + 0x120, n + 1);
}

// ---- the game's functions the walk calls
static void next_field(Cpu *c) {
    uint64_t k = c->x[0], iter = c->x[1], at = LD64(iter);
    uint64_t first = LD64(k + 0x80), end = first + 0x20ull * LD16(k + 0x120);
    asked_fields++;
    at = at ? at + 0x20 : first;
    ST64(iter, at);
    c->x[0] = at < end ? at : 0;
}
static void type_class(Cpu *c) { c->x[0] = classes[(uint32_t)c->x[0]]; }
static void can_hold(Cpu *c) {  // a struct whose class can hold references
    uint64_t t = c->x[0], code = (LD32(t + 8) >> 16) & 0xff, k = 0;
    if (code == 0x11) k = classes[(LD64(t) - handle(classes[0])) / 0x58];
    if (code == 0x15) k = LD64(LD64(t) + 0x18);
    c->x[0] = k && (LD32(k + 0x28) >> 31) && (LD8(k + 0x132) & 2);
}
static void object_found(Cpu *c) {
    uint64_t v = c->x[0];
    found[nfound++] = v;
    ST64(v, LD64(v) | 1);  // marked
    c->x[0] = 1;
}
static void game_walk(Cpu *c);

uint64_t smrpg_addr(uint64_t a) { return a == 0x7003a9d780ull ? (uint64_t)(uintptr_t)metadata : a; }
GuestFn dispatch_lookup(uint64_t a) {
    return a == 0x7000069634ull ? game_walk : a == 0x700005a4ecull ? next_field
         : a == 0x7000064c70ull ? type_class : a == 0x700006997cull ? can_hold
         : a == 0x700006981cull ? object_found : NULL;
}

#include "hle/scene_walk.c"

static void game_walk(Cpu *c) {  // the generated f_7000069634: ours first, the game's code if ours says no
    if (smrpg_walk_fields(c)) return;
    game_walks++;
    c->x[0] = 0;
}
'''

WALK_MAIN = r'''
static uint64_t obj(uint64_t k) {
    uint64_t o = make(0x80);
    ST64(o, k);
    return o;
}

static int run(Cpu *c, uint64_t o, uint64_t k) {
    c->x[0] = o, c->x[1] = 0, c->x[2] = k, c->x[3] = 0x1234;
    nfound = 0;
    return smrpg_walk_fields(c);
}

static void unmark(const uint64_t *o, int n) {
    for (int i = 0; i < n; i++) ST64(o[i], LD64(o[i]) & ~1ull);
}

#define CHECK(x) do { if (!(x)) return printf("line %d: %s (found %u)\n", __LINE__, #x, nfound), 1; } while (0)

int main(void) {
    static uint64_t stack[64];
    metadata[0] = make(0x100), metadata[1] = make(0x100);
    ST32(metadata[1] + 0xa0, 0x40);

    uint64_t leaf = klass(0, 0, 0), plain_struct = klass(0, 0, 1);  // classes[0], [1]
    uint64_t inner = klass(0, 2, 1), made = klass(0, 2, 1), list_def = klass(0, 0, 0), pair_def = klass(0, 0, 1);
    uint64_t base = klass(0, 2, 0), derived = klass(base, 2, 0);

    field(base, type(0x12, 0, 0), 0x10);               // a reference in the parent
    field(base, type(0x12, 0x10, 0), 0x18);            // static: skipped
    field(inner, type(0x1c, 0, 0), 0x18);              // (a struct's offsets count the header it does not have)
    field(made, type(0x08, 0, 0), 0x10);               // an int
    field(made, type(0x12, 0, 0), 0x18);
    field(derived, type(0x0e, 0, 0), 0x20);            // string: skipped
    field(derived, type(0x1d, 0, 0), 0x28);            // array
    field(derived, type(0x11, 0, handle(inner)), 0x30);                      // struct with a reference at +8
    field(derived, type(0x15, 0, generic(pair_def, made)), 0x40);            // generic struct: ref at +8
    field(derived, type(0x15, 0, generic(list_def, leaf)), 0x50);            // generic class: a reference
    field(derived, type(0x12, 0x40, 0), 0x58);                               // literal: skipped
    field(derived, type(0x12, 0, 0), -1);                                    // thread static: skipped
    field(derived, type(0x12, 0, 0), 0x60);                                  // null
    field(derived, type(0x12, 0, 0), 0x68);                                  // already marked
    field(derived, type(0x11, 0, handle(plain_struct)), 0x70);               // struct without references
    field(derived, type(0x08, 0, 0), 0x78);                                  // int

    uint64_t o = obj(derived), r[6];
    for (int i = 0; i < 6; i++) r[i] = obj(leaf);
    uint64_t never = obj(leaf);  // (unmarked, held by the static and the literal: must not be handed over)
    ST64(o + 0x10, r[0]), ST64(o + 0x18, never), ST64(o + 0x20, r[5]), ST64(o + 0x28, r[1]);
    ST64(o + 0x30 + 8, r[2]), ST64(o + 0x40 + 8, r[3]), ST64(o + 0x50, r[4]), ST64(o + 0x58, never);
    ST64(o + 0x68, r[5]), ST64(o + 0x70, r[5]), ST64(o + 0x78, r[5]);
    ST64(r[5], leaf | 1);

    Cpu c = {0};
    c.sp = (uint64_t)(uintptr_t)(stack + 64);
    smrpg_walk_init();
    CHECK(run(&c, o, derived) == 1);
    // the class's own fields first, in order, a struct's inside at its place; then the parent's
    CHECK(nfound == 5 && found[0] == r[1] && found[1] == r[2] && found[2] == r[3] && found[3] == r[4] && found[4] == r[0]);
    CHECK(c.x[0] == 1 && c.sp == (uint64_t)(uintptr_t)(stack + 64) && !game_walks);

    unsigned asked = asked_fields;
    unmark(r, 5);
    CHECK(run(&c, o, derived) == 1 && nfound == 5 && found[4] == r[0]);
    CHECK(asked_fields == asked);                      // asked once
    CHECK(run(&c, o, derived) == 1 && nfound == 0 && c.x[0] == 0);   // all marked: nothing added

    unmark(r, 5);
    smrpg_walk_forget();                               // a new unload: asked again
    CHECK(run(&c, o, derived) == 1 && nfound == 5 && asked_fields == 2 * asked);

    g_gc_plain = 1;
    CHECK(run(&c, o, derived) == 0 && nfound == 0);    // LARECOMP_GC_PLAIN: the game's code
    g_gc_plain = 0;

    unmark(r, 5);
    uint64_t extra = obj(leaf);
    ST64(o + 8, extra);
    field(base, type(0x12, 0, 0), 0x08);               // not the class it was: left to the game until the next unload
    CHECK(run(&c, o, derived) == 0 && nfound == 0);
    CHECK(c.x[0] == o && c.x[1] == 0 && c.x[2] == derived && c.x[3] == 0x1234);
    smrpg_walk_forget();
    CHECK(run(&c, o, derived) == 1 && nfound == 6 && found[5] == extra);

    uint64_t odd = klass(0, 2, 0);                     // a field this code does not expect: the game's walk
    field(odd, type(0x12, 0x20000000u, 0), 0x10);
    CHECK(run(&c, obj(odd), odd) == 0 && c.x[2] == odd);
    uint64_t holder = klass(0, 2, 0), strange = klass(0, 2, 1);  // the same inside a struct: the game walks the struct
    field(strange, type(0x12, 0x20000000u, 0), 0x10);
    field(holder, type(0x11, 0, handle(strange)), 0x10);
    CHECK(run(&c, obj(holder), holder) == 1 && game_walks == 1);

    CHECK(run(&c, obj(leaf), leaf) == 0);              // no references in it: the game's code says so
    printf("ok\n");
    return 0;
}
'''


def walk_test(clang, env):
    with tempfile.TemporaryDirectory() as tmp:
        c, exe = Path(tmp) / 'scene_walk.c', Path(tmp) / 'scene_walk.exe'
        c.write_text(WALK_HARNESS + WALK_MAIN, encoding='utf-8')
        for opt in ('-O1', '-O2'):
            subprocess.run([clang, opt, '-fno-strict-aliasing', '-Wno-unused-label', '-I', str(ROOT / 'runtime'),
                            str(c), '-o', str(exe)], check=True, env=env)
            run = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
            print(f'walk {opt}: {run.stdout.strip()}')
            if run.returncode:
                sys.exit(f'test_scene_gc: FAILED (walk {opt}) {run.stderr}')


def main():
    words, labels = assemble(PROGRAM)
    image = bytearray(0x804)
    image[:4 * len(words)] = struct.pack(f'<{len(words)}I', *words)
    table = [(labels[f'case{i}'] - labels['case0']) >> 2 for i in range(4)]
    image[TABLE - BASE:TABLE - BASE + 4] = bytes(table)
    entry, end = BASE, BASE + 4 * len(words)

    lift = lifter.Lifter(BASE, 'c')
    fast, refs = lifter.emit_function_fast(lift, image, entry, end, {labels['br']: (labels['case0'], TABLE, 4)},
                                           lambda a: 'f_helper' if a == HELPER else f'f_{a:x}',
                                           lambda a: a == HELPER or entry <= a < end)
    assert refs == {HELPER}, refs
    assert not lift.prefetch, 'the lifter must go back to dropping PRFM'
    text = '\n'.join(fast)
    assert text.count('__builtin_prefetch') == 2, 'both prefetches must reach the C code'
    assert 'PRFM' not in text

    source = (HARNESS + '\n'.join(plain(words)) + '\n' + text + '\n'
              + f'static const uint8_t table[4] = {{{", ".join(map(str, table))}}};\n'
              + f'#define FAST f_{entry:x}\n' + MAIN)

    clang = shutil.which('clang') or shutil.which('clang', path=str(MSYS))
    if not clang:
        sys.exit('test_scene_gc: clang not found')
    env = dict(os.environ, PATH=str(Path(clang).parent) + os.pathsep + os.environ.get('PATH', ''))
    with tempfile.TemporaryDirectory() as tmp:
        c, exe = Path(tmp) / 'scene_gc.c', Path(tmp) / 'scene_gc.exe'
        c.write_text(source, encoding='utf-8')
        for opt in ('-O1', '-O2'):  # (-O1: what the game code is built with)
            subprocess.run([clang, opt, '-fno-strict-aliasing', '-Wno-unused-label', '-I', str(ROOT / 'runtime'),
                            str(c), '-o', str(exe)], check=True, env=env)
            run = subprocess.run([str(exe)], capture_output=True, text=True, env=env)
            print(f'{opt}: {run.stdout.strip()}')
            if run.returncode:
                sys.exit(f'test_scene_gc: FAILED ({opt}) {run.stderr}')

    walk_test(clang, env)

    # the game's own tables: one entry per version, every address moved
    for version in ('v1_0_1',):
        moved = patches.smrpg_fast(version)
        assert len(moved) == len(patches.SMRPG_FAST) >= 1
        assert len(patches.smrpg_native(version)) == len(patches.SMRPG_NATIVE) >= 1
    print('test_scene_gc: ok')


if __name__ == '__main__':
    main()
