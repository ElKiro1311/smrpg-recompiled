"""FPCR.FZ fast path (runtime/simd_fp.h, simd_d2s in runtime/simd.h) against the slow path, bitwise.

Compiles tools/test_fpcr_fz.c (fixed-seed random and special operands: +-0, smallest/largest subnormals,
smallest normal and neighbours, results either side of it, infinities, quiet and signalling NaNs) for
x86-64-v3 and for the basic x86-64-v2 level, where the fused ops must still be exact (no FMA instruction).
The C test also proves that ordinary numbers under FZ no longer enter the slow path: with the host
rounding up, the fast result follows the host while the slow path would force round-to-nearest, so this
script fails on the code before the FZ fast path. `--bench` instead times FZ against the forced slow path
(FZ with round-to-positive, which always takes the slow path).
"""
import os
import platform
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
bench = '--bench' in sys.argv


def compiler():
    env = os.environ.get('CC', '')
    cands = shlex.split(env) if env else []
    if cands:
        return cands
    for name in ('clang', 'gcc', 'cc'):
        p = shutil.which(name)
        if p:
            return [p]
    for extra in (r'C:\msys64\ucrt64\bin\clang.exe', r'C:\msys64\ucrt64\bin\gcc.exe',
                  r'C:\msys64\mingw64\bin\clang.exe', r'C:\msys64\mingw64\bin\gcc.exe'):
        if Path(extra).exists():
            return [extra]
    return ['clang']


def main():
    cc = compiler()
    x86 = platform.machine().lower() in ('amd64', 'x86_64', '')
    levels = [['-march=x86-64-v3'], ['-march=x86-64-v2']] if x86 else [[]]
    if bench:
        levels = levels[:1]
    failed = 0
    with tempfile.TemporaryDirectory() as directory:
        for li, flags in enumerate(levels):
            exe = Path(directory) / (f'fztest{li}.exe' if os.name == 'nt' else f'fztest{li}')
            opt = '-O2' if bench else '-O1'
            cmd = cc + ['-std=gnu11', opt, '-fno-strict-aliasing'] + flags + \
                ['tools/test_fpcr_fz.c', '-o', str(exe)] + ([] if os.name == 'nt' else ['-lm'])
            print('+', ' '.join(cmd), flush=True)
            subprocess.run(cmd, cwd=ROOT, check=True)
            args = [str(exe)] + (['bench'] if bench else [])
            env = dict(os.environ)
            bindir = str(Path(cc[0]).resolve().parent)
            if Path(cc[0]).exists():
                env['PATH'] = bindir + os.pathsep + env.get('PATH', '')
            r = subprocess.run(args, capture_output=True, text=True, timeout=600, env=env)
            print(r.stdout, end='')
            if r.returncode:
                print(r.stderr[-2000:], file=sys.stderr)
                print(f'level {flags or "plain"}: FAIL ({r.returncode})')
                failed += 1
            else:
                print(f'level {flags or "plain"}: ok')
    if failed:
        print(f'{failed} level(s) failed')
        return 1
    print('PASS: FPCR.FZ fast path matches the slow path' if not bench else 'bench done')
    return 0


if __name__ == '__main__':
    sys.exit(main())
