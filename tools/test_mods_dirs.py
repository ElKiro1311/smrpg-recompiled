"""Mods lookup paths (runtime/services/fs.c): data folder, AppImage directory on Linux ($APPIMAGE), and the
executable's directory (rt_resource).

Compiles the mods lookup section of runtime/services/fs.c with stub rt_data_root / rt_resource / LOG and runs it
against temporary folders:
  - data folder mods/ is checked first
  - on Linux, mods/ next to $APPIMAGE is checked even when rt_resource() points inside a temporary mount
  - on Linux, when $APPIMAGE is unset (tar.xz), rt_resource() (usr/bin/mods) is checked after the data folder
  - duplicate directories are not scanned twice
  - a linked folder (junction on Windows, symlink on Linux) pointing to the same mods/ folder is not scanned twice
  - a single "[mods] checked: ..." log line lists every checked folder

usage: python tools/test_mods_dirs.py
"""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
WINDOWS = os.name == 'nt'
MSYS = Path('C:/msys64/ucrt64/bin')

HARNESS = r'''
#include <dirent.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#endif

static const char *g_data_root;
static const char *g_resource_mods;
static char g_log[8192];

static const char *rt_data_root(void) { return g_data_root; }
static bool rt_resource(const char *name, const char *dev_rel, char *out, size_t n) {
    (void)dev_rel;
    if (!name || strcmp(name, "mods") != 0 || !g_resource_mods || !*g_resource_mods) return false;
    struct stat sb;
    if (stat(g_resource_mods, &sb) != 0) return false;
    return (size_t)snprintf(out, n, "%s", g_resource_mods) < n;
}
#define LOG(...) do { \
    size_t _u = strlen(g_log); \
    snprintf(g_log + _u, sizeof g_log - _u, __VA_ARGS__); \
} while (0)

#include "paths_same_dir.inc"
#include "mods_slice.inc"

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    g_data_root = argv[1][0] ? argv[1] : NULL;
    g_resource_mods = argv[2][0] ? argv[2] : NULL;
    g_log[0] = 0;

    char *romfs[MODS_MAX], *names[MODS_MAX];
    int n = mods_find(romfs, names, MODS_MAX);
    printf("COUNT %d\n", n);
    for (int i = 0; i < n; i++) {
        printf("MOD %s %s\n", names[i], romfs[i]);
        free(romfs[i]);
        free(names[i]);
    }
    fputs(g_log, stdout);
    return 0;
}
'''


def extract_mods_slice() -> str:
    src = (ROOT / 'runtime/services/fs.c').read_text(encoding='utf-8')
    start_marker = '// ------------------------------------------------------------------ mods (SMRPG)'
    end_marker = '// (SMRPG) The file on this PC'
    a = src.index(start_marker)
    b = src.index(end_marker, a)
    return src[a:b]


def extract_paths_same_dir_slice() -> str:
    src = (ROOT / 'runtime/paths.c').read_text(encoding='utf-8')
    if 'bool rt_same_dir(' not in src:
        return ''
    # Reuse resolve(), path_eq() and rt_same_dir() straight from runtime/paths.c.
    win_start = '#ifdef _WIN32\n#define SEP "\\\\"\n'
    a = src.index(win_start)
    b = src.index('\nstatic bool is_dir(', a)
    resolve_block = src[a:b]
    fn_start = src.index('bool rt_same_dir(')
    fn_end = src.index('\n}\n', fn_start) + 3
    return resolve_block + '\n' + src[fn_start:fn_end]


def make_dir_link(link: Path, target: Path):
    if WINDOWS:
        subprocess.run(['cmd', '/c', 'mklink', '/J', str(link), str(target)], check=True, capture_output=True)
    else:
        os.symlink(target, link)


def remove_dir_link(link: Path):
    if not link.exists() and not link.is_symlink():
        return
    if WINDOWS:
        os.rmdir(link)
    else:
        link.unlink()


def make_mod(root: Path, name: str):
    (root / name / 'romfs' / 'Data').mkdir(parents=True, exist_ok=True)
    (root / name / 'romfs' / 'Data' / 'test.bin').write_bytes(b'ok')


def main() -> int:
    (ROOT / 'build').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='mods-dirs-', dir=ROOT / 'build') as td:
        tmp = Path(td)
        (tmp / 'paths_same_dir.inc').write_text(extract_paths_same_dir_slice(), encoding='utf-8')
        (tmp / 'mods_slice.inc').write_text(extract_mods_slice(), encoding='utf-8')
        (tmp / 'driver.c').write_text(HARNESS, encoding='utf-8')

        exe = tmp / ('driver.exe' if WINDOWS else 'driver')
        compiler = os.environ.get('CC') or (shutil.which('clang') and 'clang') or (MSYS / 'clang.exe').as_posix()
        if WINDOWS and MSYS.is_dir():
            os.environ['PATH'] = os.environ.get('PATH', '') + os.pathsep + str(MSYS)
        flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-I' + str(tmp), str(tmp / 'driver.c'), '-o', str(exe)]
        # On Windows we can force __linux__ off (default); on Linux __linux__ is defined natively.
        subprocess.run(shlex.split(compiler) + flags, check=True)

        def run_case(data_root: Path, resource_mods: Path | None, appimage: str | None = None):
            env = dict(os.environ)
            if appimage is None:
                env.pop('APPIMAGE', None)
            else:
                env['APPIMAGE'] = appimage
            r = subprocess.run(
                [str(exe), str(data_root), str(resource_mods) if resource_mods else ''],
                cwd=data_root,
                env=env,
                capture_output=True,
                text=True,
                check=True,
            )
            lines = r.stdout.splitlines()
            count = int(lines[0].split()[1])
            mods = [tuple(l.split(' ', 2)[1:]) for l in lines[1:1 + count]]
            log = lines[1 + count:]
            return mods, log

        data = tmp / 'data'
        data.mkdir()
        app_dir = tmp / 'app folder'
        app_dir.mkdir()
        tar_bin = tmp / 'tarball/usr/bin'
        tar_bin.mkdir(parents=True)
        make_mod(app_dir / 'mods', 'AppImageMod')
        make_mod(tar_bin / 'mods', 'TarMod')

        failures = []

        # Case 1: checked log line is emitted
        mods, log = run_case(data, None, None)
        checked = [l for l in log if l.startswith('[mods] checked: ')]
        if len(checked) != 1:
            failures.append(f'expected 1 "[mods] checked:" line, got {checked!r} (all log: {log!r})')

        # Case 2: tar.xz fallback (rt_resource -> usr/bin/mods)
        mods, log = run_case(data, tar_bin / 'mods', None)
        names = [m[0] for m in mods]
        if names != ['TarMod']:
            failures.append(f'tar.xz fallback: expected [TarMod], got {names}')

        # Case 3: data folder has precedence over tar.xz / beside
        make_mod(data / 'mods', 'DataMod')
        mods, log = run_case(data, tar_bin / 'mods', None)
        names = [m[0] for m in mods]
        if names != ['DataMod', 'TarMod']:
            failures.append(f'data precedence: expected [DataMod, TarMod], got {names}')

        # Case 4: duplicate directory (data_root/mods == resource_mods) is not listed twice
        mods, log = run_case(data, data / 'mods', None)
        names = [m[0] for m in mods]
        if names != ['DataMod']:
            failures.append(f'duplicate dir: expected [DataMod], got {names}')

        # Case 5: linked mods/ folder (junction on Windows, symlink on Linux) pointing to data/mods is not listed twice;
        # a link pointing to a different folder is still scanned.
        link_same_root = tmp / 'linked_same'
        link_same_root.mkdir()
        link_same = link_same_root / 'mods'
        link_other_root = tmp / 'linked_other'
        link_other_root.mkdir()
        link_other = link_other_root / 'mods'
        try:
            make_dir_link(link_same, data / 'mods')
            make_dir_link(link_other, tar_bin / 'mods')

            mods, log = run_case(data, link_same, None)
            names = [m[0] for m in mods]
            if names != ['DataMod']:
                failures.append(f'linked resource mods to data: expected [DataMod], got {names} (log: {log!r})')

            mods, log = run_case(data, link_other, None)
            names = [m[0] for m in mods]
            if names != ['DataMod', 'TarMod']:
                failures.append(f'linked resource mods to other: expected [DataMod, TarMod], got {names} (log: {log!r})')

            # Case 6: Linux AppImage ($APPIMAGE points to the real AppImage file)
            if not WINDOWS:
                empty_data = tmp / 'empty_data'
                empty_data.mkdir()
                ai_path = str(app_dir / 'SMRPG-Recomp.AppImage')
                mods, log = run_case(empty_data, None, ai_path)
                names = [m[0] for m in mods]
                if names != ['AppImageMod']:
                    failures.append(f'AppImage mods: expected [AppImageMod], got {names} (log: {log!r})')
                checked = [l for l in log if l.startswith('[mods] checked: ')]
                if not checked or str(app_dir / 'mods') not in checked[0]:
                    failures.append(f'AppImage log line missing appimage mods dir: {checked!r}')

                # Data folder comes before AppImage mods/
                mods, log = run_case(data, None, ai_path)
                names = [m[0] for m in mods]
                if names != ['DataMod', 'AppImageMod']:
                    failures.append(f'AppImage precedence: expected [DataMod, AppImageMod], got {names}')

                # Same folder for data and AppImage: not duplicated
                mods, log = run_case(app_dir, None, ai_path)
                names = [m[0] for m in mods]
                if names != ['AppImageMod']:
                    failures.append(f'AppImage duplicate: expected [AppImageMod], got {names}')

                # Symlink next to AppImage pointing to data/mods: not duplicated (issue #41)
                linked_ai = str(link_same_root / 'SMRPG-Recomp.AppImage')
                mods, log = run_case(data, None, linked_ai)
                names = [m[0] for m in mods]
                if names != ['DataMod']:
                    failures.append(f'AppImage symlink to data: expected [DataMod], got {names} (log: {log!r})')
        finally:
            remove_dir_link(link_same)
            remove_dir_link(link_other)

        if failures:
            for f in failures:
                print('FAIL:', f)
            return 1
        print('PASS: mods lookup dirs' + (' (Windows subset)' if WINDOWS else ' (Linux)'))
        return 0


if __name__ == '__main__':
    sys.exit(main())
