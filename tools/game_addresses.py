"""Read the game-address tables also included by the C/C++ runtime.

runtime/game_addresses/versions.h lists the supported game versions by the main program's build ID; each has its own
patches_<key>.h (used by the patch generator) and runtime_<key>.h (runtime only, so adding one does not invalidate
generated code). The headers are the authoritative data; no generated copy or Python address list needs updating
alongside them.

ADDRESS is empty until a version is selected (select_version / select_build_id): the patch tables in patches.py are
built from it on import, so select first. An unknown build ID is an error: there is no fallback table.
"""
import os
from pathlib import Path
import re
import sys
from types import SimpleNamespace


class UnknownGameVersion(Exception):
    pass


def load_table(path):
    values = {}
    for line in Path(path).read_text(encoding='utf-8').splitlines():
        if not line.startswith('GA_ADDR'):
            continue
        match = re.fullmatch(r'GA_ADDR\(([A-Z][A-Z0-9_]*),\s+(0x[0-9a-f]+)\)', line)
        if not match or match[1] in values:
            raise ValueError(f'Invalid or duplicate game-address definition: {line}')
        values[match[1]] = int(match[2], 16)
    # NOTE(SMRPG): an empty table is allowed (e.g. a game version with no patches yet);
    # a wrong include path still fails loudly at the consumer, which indexes ADDRESS by name.
    return values


def load_versions(path):
    """{key: (label, build ID as 40 upper-case hex digits)} from versions.h, in file order."""
    versions = {}
    for line in Path(path).read_text(encoding='utf-8').splitlines():
        if not line.startswith('GA_VERSION'):
            continue
        match = re.fullmatch(r'GA_VERSION\((v\d+_\d+_\d+),\s+"([^"]+)",\s+"([0-9A-Fa-f]{32,40})"\)', line)
        if not match or match[1] in versions:
            raise ValueError(f'Invalid or duplicate game version: {line}')
        versions[match[1]] = (match[2], match[3])
    if not versions:
        raise ValueError('No game versions')
    return versions


_root = Path(sys._MEIPASS) if hasattr(sys, '_MEIPASS') else Path(__file__).resolve().parent.parent
TABLE_DIR = _root / 'runtime/game_addresses'
VERSIONS = load_versions(TABLE_DIR / 'versions.h')
GAME = 'smrpg'  # NOTE(SMRPG): this fork lifts SMRPG; 'las' enables LAS's hand-written patches/hooks


def table_path(key, kind='patches'):
    return TABLE_DIR / f'{kind}_{key}.h'


def version_for_build_id(build_id):
    """The version key for a main build ID (hex, any case; Nso.build_id strips trailing zero bytes)."""
    want = build_id.upper()
    padded = want.ljust(64, '0')  # (the header's 32-byte field: a 20-byte ID, zero-filled)
    for key, (label, bid) in VERSIONS.items():
        if padded == bid.upper().ljust(64, '0') and not padded[40:].strip('0'):
            return key
    supported = ', '.join(f'{label} ({bid[:16]})' for label, bid in VERSIONS.values())
    raise UnknownGameVersion(f'These game files are an unsupported version of the game (main build ID '
                             f'{want[:16] or "missing"}). Supported: {supported}.')


class _AddrNS(SimpleNamespace):
    """ADDRESS with a default of 0 for names absent from the selected table.

    NOTE(SMRPG): tools/patches.py reads dozens of LAS-specific addresses eagerly at import;
    with a minimal (patches-free) table those names are absent. Missing names read as 0 so
    the import succeeds and PATCHES registers only at address 0 (never a real function).
    The generated C is unaffected: it uses the GA_ADDR tables (.h), which stay strict.
    """
    def __getattr__(self, name):
        if name.isupper():
            return 0
        raise AttributeError(name)


ADDRESS = _AddrNS()
SELECTED = None


def select_version(key):
    """Fill ADDRESS from patches_<key>.h (in place: modules that imported it see the new values)."""
    global SELECTED
    if key not in VERSIONS:
        raise UnknownGameVersion(f'Unknown game version {key}')
    ADDRESS.__dict__.clear()
    ADDRESS.__dict__.update(load_table(table_path(key)))
    SELECTED = key
    return key


def select_build_id(build_id):
    return select_version(version_for_build_id(build_id))


def addr_text(code):
    """Expand @NAME@ as hex digits inside generated-C addresses, symbols or labels."""
    return re.sub(r'@([A-Z][A-Z0-9_]*)@', lambda m: f'{getattr(ADDRESS, m[1]):x}', code)


# (SMRPG) This port names the game's addresses as they are in 1.0.0 (tools/game_overrides.c, tools/patches.py's SMRPG
# part, a few in the runtime). smrpg_<key>.h has each of them in another version (tools/smrpg_versions.py writes it);
# 1.0.0 has no table: its addresses are the ones written.
SMRPG_BASE_VERSION = 'v1_0_0'
SMRPG_TOKEN = re.compile(r'(?<![0-9A-Za-z_])(0x|f_)(70[0-9a-f]{8})(?![0-9a-fA-F])')


def smrpg_map(key):
    """{1.0.0 address: the same place in version <key>}, or None for 1.0.0 (nothing moves)."""
    if key == SMRPG_BASE_VERSION:
        return None
    path = TABLE_DIR / f'smrpg_{key}.h'
    table = {}
    for line in path.read_text(encoding='utf-8').splitlines():
        if not line.startswith('SMRPG_ADDR'):
            continue
        match = re.match(r'SMRPG_ADDR\((0x70[0-9a-f]{8}), (0x70[0-9a-f]{8})\)', line)
        if not match or int(match[1], 16) in table:
            raise ValueError(f'{path.name}: invalid or duplicate line: {line}')
        table[int(match[1], 16)] = int(match[2], 16)
    if not table:
        raise ValueError(f'{path.name}: no addresses')
    return table


def smrpg_rewrite(text, key, what):
    """text with every 1.0.0 address in it (0x70xxxxxxxx, f_70xxxxxxxx) moved to version <key>: the same text for 1.0.0.
    An address the table does not have stops it (the tool writes the table from these same files: run it again)."""
    table = smrpg_map(key)
    if table is None:
        return text
    missing = sorted({int(m[2], 16) for m in SMRPG_TOKEN.finditer(text)} - set(table))
    if missing:
        raise SystemExit(f'{what}: {len(missing)} address(es) not in smrpg_{key}.h, which tools/smrpg_versions.py '
                         f'writes: ' + ', '.join(f'{a:#x}' for a in missing[:8]))
    return SMRPG_TOKEN.sub(lambda m: f'{m[1]}{table[int(m[2], 16)]:010x}', text)


def write_overrides(src, main_path, out, log=None):
    """SRC (tools/game_overrides.c) with its 1.0.0 addresses moved to the game version of MAIN (an exefs/main, or the
    main_build_id.txt that gen.py writes), written to OUT: the same text for 1.0.0. The game code builders compile OUT
    in its place (the Makefile, tools/installer/game_builder.cpp, runtime/gamebuild.c through gen.py --write-overrides),
    so that its replacements are the functions they replace in the copy being built. OUT is only rewritten if it
    changes."""
    with open(main_path, 'rb') as f:
        head = f.read(0x60)
    build_id = head[0x40:0x60].rstrip(bytes(1)).hex() if head[:4] == b'NSO0' else head.decode('ascii', 'replace').strip()
    try:
        key = version_for_build_id(build_id)
    except UnknownGameVersion as e:
        raise SystemExit(f'game_overrides: {e}')
    with open(src, encoding='utf-8', newline='') as f:
        text = smrpg_rewrite(f.read(), key, 'game_overrides.c')
    print(f'game_overrides: game version {VERSIONS[key][0]}', file=log or sys.stderr)
    try:
        with open(out, encoding='utf-8', newline='') as f:
            if f.read() == text:
                return
    except FileNotFoundError:
        pass
    with open(out + '.tmp', 'w', encoding='utf-8', newline='') as f:
        f.write(text)
    os.replace(out + '.tmp', out)
