#!/usr/bin/env python3
"""(SMRPG) Writes runtime/game_addresses/smrpg_<to>.h: every address of main 1.0.0 that the port names, and the same
place in another version of the game's main program.

Usage (build/gen-venv/Scripts/python.exe or tools/venv/bin/python):
  smrpg_versions.py OLD_GAME NEW_GAME [--to v1_0_1] [--check] [--il2cpp OLD_SCRIPT_JSON NEW_SCRIPT_JSON]
  smrpg_versions.py --sources   (no game files: every table has a row for each address SOURCES names; `make installer`)

OLD_GAME / NEW_GAME: folders with the extracted game files of 1.0.0 and of the other version (exefs/main, exefs/sdk);
their main build IDs must be the ones runtime/game_addresses/versions.h lists. The addresses are the ones written in
SOURCES (every 0x70xxxxxxxx and f_70xxxxxxxx, comments included): the game code builders rewrite
tools/game_overrides.c with the table for the copy being built (tools/game_addresses.py write_overrides),
tools/patches.py moves its SMRPG patches with it, and the runtime looks its own up (game_addresses.c smrpg_addr).
Nothing from the game files is written: only addresses.

How an address is mapped (anything else is an error, to be looked at by hand):
- code: inside a function whose code is the same in both builds (pc-relative immediates masked: tools/version_map.py),
  matched in address order, or else by being the only function with that code among those left unmatched in both
  (a function the compiler put somewhere else), or else by its neighbour: a short function whose code is not the only
  one like it goes with the function next to it, if the other build has the same code at the same distance. It moves
  with that function.
- data, read-only data, bss: through the code that refers to it. Every ADRP + ADD/LDR/STR in a matched function that
  forms exactly that address forms one address in the other build, and they must all agree; a string must read the
  same there.
- --il2cpp (Il2CppDumper's script.json of both builds): every address that is an IL2CPP method or metadata variable
  must also be where the other build's has the same name. A check only: the dumps are not needed to write the table.
Then generate and build the game code for the new version (`make gen` with its files) and play it.
"""
import argparse
import bisect
from collections import Counter, defaultdict
import json
import os
from pathlib import Path
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import version_map as vm  # noqa: E402
from game_addresses import TABLE_DIR, VERSIONS, version_for_build_id  # noqa: E402
from nso import Nso  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
# (path, the line its addresses start after: patches.py's first part is Link's Awakening's)
SOURCES = (('tools/game_overrides.c', None), ('tools/patches.py', '# ---- SMRPG'),
           ('runtime/hle/movie_fit.c', None), ('runtime/hle/battle_rate.c', None), ('runtime/hle/il2cpp_catch.c', None),
           ('runtime/hle/field_motion.c', None), ('runtime/hle/field_jump.c', None), ('runtime/hle/slow_hooks.c', None),
           ('runtime/hle/scene_walk.c', None), ('runtime/hle/camera_steps.c', None))
TOKEN = re.compile(r'(?<![0-9A-Za-z_])(?:0x|f_)(70[0-9a-f]{8})(?![0-9a-fA-F])')  # (a suffix such as ull is fine)
BASE = vm.MAIN_BASE


def source_addresses():
    found = {}
    for path, after in SOURCES:
        text = (ROOT / path).read_text(encoding='utf-8')
        if after:
            i = text.find(after)
            if i < 0:
                raise SystemExit(f'{path}: no "{after}" line')
            text = text[i:]
        for m in TOKEN.finditer(text):
            found.setdefault(int(m[1], 16), set()).add(path)
    return found


def text_words(n):
    lo, hi = n.text[0], n.text[0] + n.text[1]
    return struct.unpack(f'<{(hi - lo) // 4}I', bytes(n.image[lo:hi]))


def lo12(x, page):
    """The address that x (ADD immediate, or LDR/STR with an unsigned offset) forms with an ADRP's page, else None."""
    if (x & 0x7F800000) == 0x11000000:
        return page + (((x >> 10) & 0xFFF) << (12 if (x >> 22) & 1 else 0))
    if (x & 0x3B000000) == 0x39000000:
        size = x >> 30
        if (x >> 26) & 1 and size == 0 and (x >> 23) & 1:  # (a 128-bit SIMD access)
            size = 4
        return page + (((x >> 10) & 0xFFF) << size)
    return None


def adrp_page(y, pc):
    imm = ((y >> 5) & 0x7FFFF) << 2 | ((y >> 29) & 3)
    return (pc & ~0xFFF) + (vm.sext(imm, 21) << 12)


def adrp_refs(words):
    """{address: [pc of the instruction that completes it]}: ADRP followed (within 16 instructions) by an ADD or a
    load/store that uses its register."""
    refs = defaultdict(list)
    page = {}
    for i, x in enumerate(words):
        pc = i * 4
        if (x & 0x9F000000) == 0x90000000:
            page[x & 31] = (adrp_page(x, pc), pc)
            continue
        rn = (x >> 5) & 31
        if rn in page and pc - page[rn][1] <= 64:
            t = lo12(x, page[rn][0])
            if t is not None:
                refs[t].append(pc)
        # (an ADD or a load writes its own register: it holds no page any more)
        if (x & 0x7F800000) == 0x11000000 or ((x & 0x3B000000) == 0x39000000 and (x >> 22) & 3):
            page.pop(x & 31, None)
    return refs


def ref_target(words, pc):
    x = words[pc // 4]
    rn = (x >> 5) & 31
    for back in range(1, 17):
        p = pc - back * 4
        y = words[p // 4]
        if (y & 0x9F000000) == 0x90000000 and (y & 31) == rn:
            return lo12(x, adrp_page(y, p))
    return None


class Versions:
    def __init__(self, old_dir, new_dir):
        self.m = vm.Mapper(old_dir, new_dir)
        m = self.m
        # the functions the compiler moved: the same code, the only one with it among the unmatched of both builds
        _, sa = vm.functions(m.a)
        _, sb = vm.functions(m.b)
        left_a = [i for i, f in enumerate(m.starts_a) if f not in m.same]
        matched_b = set(m.same.values())
        left_b = [j for j, f in enumerate(m.starts_b) if f not in matched_b]
        ca, cb = Counter(sa[i] for i in left_a), Counter(sb[j] for j in left_b)
        in_b = {sb[j]: m.starts_b[j] for j in left_b if cb[sb[j]] == 1}
        self.moved = {m.starts_a[i]: in_b[sa[i]] for i in left_a if ca[sa[i]] == 1 and sa[i] in in_b}
        # and a short function whose code is not the only one like it: it goes with the function next to it, if the
        # other build has the same code at the same distance from where that one went (repeated to a fixed point)
        index_b = {f: j for j, f in enumerate(m.starts_b)}
        taken = matched_b | set(self.moved.values())
        grew = True
        while grew:
            grew = False
            for i in left_a:
                f = m.starts_a[i]
                if f in self.moved:
                    continue
                for k in (i - 1, i + 1):
                    if not 0 <= k < len(m.starts_a):
                        continue
                    g = self.function_map(m.starts_a[k])
                    if g is None:
                        continue
                    cand = f + (g - m.starts_a[k])
                    j = index_b.get(cand)
                    if j is not None and cand not in taken and sb[j] == sa[i]:
                        self.moved[f] = cand
                        taken.add(cand)
                        grew = True
                        break
        self.wa, self.wb = text_words(m.a), text_words(m.b)
        self.refs = adrp_refs(self.wa)

    def function_map(self, f):
        return self.m.same.get(f, self.moved.get(f))

    def code(self, o):
        m = self.m
        f = m.starts_a[bisect.bisect_right(m.starts_a, o) - 1]
        g = self.function_map(f)
        if g is None:
            return None, f'inside main+{f:#x}, a function that changed'
        return o + (g - f), 'code' + (' (a moved function)' if f in self.moved else '')

    def data(self, o):
        votes = Counter()
        for pc in self.refs.get(o, ()):
            f = self.m.starts_a[bisect.bisect_right(self.m.starts_a, pc) - 1]
            g = self.function_map(f)
            if g is not None:
                t = ref_target(self.wb, pc + (g - f))
                if t is not None:
                    votes[t] += 1
        if not votes:
            return None, 'no reference to it from code that is the same in both builds'
        if len(votes) > 1:
            return None, 'its references disagree: ' + ', '.join(f'{BASE + k:#x} x{n}' for k, n in votes.most_common(4))
        (t, n), = votes.items()
        a, b = self.m.a, self.m.b
        if a.rodata[0] <= o < a.rodata[0] + a.rodata[1]:
            s = bytes(a.image[o:o + 256]).split(b'\0')[0]
            if len(s) >= 4 and bytes(b.image[t:t + 256]).split(b'\0')[0] != s:
                return None, f'the string there ({s[:40]!r}) is not at {BASE + t:#x}'
        return t, f'data, {n} reference{"s" if n > 1 else ""}'

    def map(self, v):
        o = v - BASE
        a = self.m.a
        if not 0 <= o < a.size:
            return None, 'not inside main'
        if a.text[0] <= o < a.text[0] + a.text[1]:
            r, how = self.code(o)
        else:
            r, how = self.data(o)
        return (None if r is None else BASE + r), how


def il2cpp_names(path):
    d = json.loads(Path(path).read_text(encoding='utf-8'))
    by_addr, by_name = defaultdict(set), defaultdict(set)
    for m in d['ScriptMethod']:  # (the MethodInfo variables in a signature are named after their address: dropped)
        key = m['Name'] + '|' + re.sub(r'MethodInfo_[0-9A-F]+', 'MethodInfo', m['Signature'])
        by_addr[m['Address']].add(key)
        by_name[key].add(m['Address'])
    for m in d['ScriptMetadata'] + d['ScriptMetadataMethod']:
        by_addr[m['Address']].add(m['Name'])
        by_name[m['Name']].add(m['Address'])
    return by_addr, by_name


def il2cpp_check(rows, old_json, new_json):
    aa, _ = il2cpp_names(old_json)
    _, nb = il2cpp_names(new_json)
    seen = bad = 0
    for v, new, _how in rows:
        names = aa.get(v - BASE)
        if not names:
            continue
        there = set.intersection(*(nb.get(k, set()) for k in names))
        seen += 1
        if there != {new - BASE}:
            bad += 1
            print(f'  {v:#x} -> {new:#x}: {sorted(names)[0].split("|")[0]} is at '
                  f'{", ".join(hex(BASE + x) for x in sorted(there)) or "no place"} in the other build', file=sys.stderr)
    print(f'IL2CPP names: {seen} of the addresses are methods or metadata variables, {bad} disagree', file=sys.stderr)
    return bad == 0


def table_text(rows, to):
    label = VERSIONS[to][0]
    out = [f'// Generated by tools/smrpg_versions.py: every address of main 1.0.0 that the port names ({", ".join(p for p, _ in SOURCES)}',
           f'// - comments included), and the same place in SMRPG {label}. Only addresses. Do not edit: run the tool again',
           '// (--check compares). An X-macro list (no include guard): SMRPG_ADDR(1.0.0 address, ' + label + ' address).',
           f'// {len(rows)} addresses, {sum(1 for v, n, _ in rows if v != n)} of them elsewhere in {label}.']
    for v, new, how in rows:
        out.append(f'SMRPG_ADDR({v:#x}, {new:#x})  // {how}')
    return '\n'.join(out) + '\n'


def check_sources():
    """--sources: every smrpg_<version>.h has a row for each address SOURCES names, and none other. Without the game
    files, for `make installer`: an address added to the sources without running this tool again would stop that
    version's game code from building on the player's PC (game_addresses.smrpg_rewrite, patches.smrpg_patches)."""
    import game_addresses
    want, bad = set(source_addresses()), []
    for key in VERSIONS:
        if key == game_addresses.SMRPG_BASE_VERSION:
            continue
        name = f'smrpg_{key}.h'
        try:
            table = game_addresses.smrpg_map(key)
        except FileNotFoundError:
            bad.append(f'{name} is missing')
            continue
        have = set(table)
        if want - have:
            bad.append(f'{name} has no row for ' + ', '.join(f'{a:#x}' for a in sorted(want - have)))
        if have - want:
            bad.append(f'{name} has rows for addresses the sources no longer name: ' +
                       ', '.join(f'{a:#x}' for a in sorted(have - want)))
        if not want - have:
            # (patches.smrpg_patches puts each kind of patch at that version's site, kind by kind: a patch of a kind
            # it leaves out would be missing from that version's game code, with no error when it builds)
            import patches
            mapped = set(patches.smrpg_patches(key))
            left = sorted(a for a in patches.SMRPG_PATCHES if table[a] not in mapped)
            if left:
                bad.append(f'patches.smrpg_patches({key!r}) leaves out the patches at ' +
                           ', '.join(f'{a:#x}' for a in left))
    if bad:
        raise SystemExit('\n'.join(bad) + '\n(run tools/smrpg_versions.py <1.0.0 copy> <copy of that version> --to <version>)')
    print(f'smrpg_versions: the {len(want)} addresses the sources name are in every version\'s table', file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('old_game', type=Path, nargs='?')
    ap.add_argument('new_game', type=Path, nargs='?')
    ap.add_argument('--to', default='v1_0_1')
    ap.add_argument('--check', action='store_true', help='compare with the table there, write nothing')
    ap.add_argument('--il2cpp', nargs=2, metavar=('OLD_SCRIPT_JSON', 'NEW_SCRIPT_JSON'))
    ap.add_argument('--sources', action='store_true',
                    help='no game files: every table has a row for each address the sources name, and no other')
    args = ap.parse_args()
    if args.sources:
        return check_sources()
    if args.new_game is None:
        ap.error('OLD_GAME and NEW_GAME are needed (or --sources)')
    for key, folder in (('v1_0_0', args.old_game), (args.to, args.new_game)):
        bid = Nso(str(folder / 'exefs/main')).build_id
        if version_for_build_id(bid) != key:
            raise SystemExit(f'{folder}: main build ID {bid[:16]} is not {key} ({VERSIONS[key][0]})')
    ver = Versions(args.old_game, args.new_game)
    m = ver.m
    print(f'{len(m.starts_a)} / {len(m.starts_b)} functions: {len(m.same)} the same in address order, '
          f'{len(ver.moved)} moved; sdk {"identical" if m.sdk_same else "DIFFERENT"}', file=sys.stderr)
    rows, errors = [], []
    for v, paths in sorted(source_addresses().items()):
        new, how = ver.map(v)
        if new is None:
            errors.append(f'  {v:#x} ({", ".join(sorted(paths))}): {how}')
        else:
            rows.append((v, new, how))
    if errors:
        raise SystemExit('These addresses do not map; find them by hand:\n' + '\n'.join(errors))
    moved = Counter(n - v for v, n, _ in rows)
    print(f'{len(rows)} addresses; offsets: ' + ', '.join(f'{d:+#x} x{k}' for d, k in moved.most_common()), file=sys.stderr)
    if args.il2cpp and not il2cpp_check(rows, *args.il2cpp):
        raise SystemExit('IL2CPP names disagree with the table')
    if not m.sdk_same:
        raise SystemExit('The sdk differs between the builds: its addresses (and the generated sdk) need looking at')
    text = table_text(rows, args.to)
    dst = TABLE_DIR / f'smrpg_{args.to}.h'
    if args.check:
        if not dst.exists() or dst.read_text(encoding='utf-8') != text:
            raise SystemExit(f'Out of date: {dst.name} (run without --check)')
        print(f'{dst.name}: up to date', file=sys.stderr)
    else:
        dst.write_text(text, encoding='utf-8', newline='\n')
        print(f'{dst.name}: written', file=sys.stderr)


if __name__ == '__main__':
    main()
