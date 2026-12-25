"""The slow-frame log (runtime/nvn/slowframe.c) against an invented series of frames (tools/test_slow_frame_log.c):
which frames get a line and what it says. No game files. -v: the whole log of each run."""
import difflib
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
MSYS = Path('C:/msys64/ucrt64/bin')  # (the Windows toolchain, when clang is not on the PATH)


def line(frame, ms, place, load=False, threads=True, over=1):
    head = 'threads: ' if over == 1 else f'threads (over {over} frames): '
    who = f'{head}UnityMain 12 ms, Loading.AsyncRead 4 ms, Job.Worker 1 1 ms, ' if threads else ''
    return (f'[slow] frame {frame} {ms} ms in {place}{" (load)" if load else ""}: 0 submissions, gpu wait 2 ms, '
            f'screen wait 1 ms, game cpu 5 ms, {who}queue wait 0 ms, vsync/pace wait 0 ms, present 3 ms')


# (frames are numbered from 1, as the series presents them; the 24 ms one before the first line is under 25 ms)
PLAYING = [
    '-- start',
    '[scene] d01f1b',
    '-- normal',
    '-- 30 ms playing',
    line(203, 30, 'd01f1b'),
    '-- another scene: 40 ms, then 60 ms',
    '[scene] d02f1a',
    line(215, 60, 'd02f1a', load=True),
    '-- a battle',
    '[scene] d02f1a/battle-12',
    line(616, 30, 'd02f1a/battle-12'),
    '-- the battle ends',
    '[scene] d02f1a',
    '-- 190 ms',
    line(618, 190, 'd02f1a'),
    '-- 25 slow frames in a row',
    *[line(n, 30, 'd02f1a') for n in range(4319, 4339)],  # (20 of the 25; the other 5 in the summary)
    '[slow] 5 more slow frames in the last minute, not logged (5 past the limit of 20 lines)',
    '-- 120 FPS aimed at: 13 ms',
    line(8044, 13, 'd02f1a'),
    '-- the reader stalled',
    line(8046, 31, 'd02f1a', threads=False),  # (written by the third frame: its threads were never read)
    line(8045, 30, 'd02f1a'),
    line(8047, 32, 'd02f1a', over=2),  # (read after the reader was let go: the second and third frames' time)
    '-- a wait with the settings panel up: 10 s, then a 30 ms frame',
    line(8049, 30, 'd02f1a'),
    '-- a collection',
    '[gc] 12 ms (leaving battle)',
    '-- the screen, per window of the fps line: 25 waits of 40 ms',
    ', screen wait 1000ms, present 0ms, acquire blocked 25',
    ', screen wait 0ms, present 0ms, acquire blocked 0',
]


def forced(lines, limit):
    """What LARECOMP_SLOW_FRAME_MS=<limit> leaves of them."""
    keep = []
    for s in lines:
        if s.startswith('[slow]') and not (limit and ' 190 ms ' in s):
            continue
        keep.append(s)
    return keep


compiler = os.environ.get('CC') or (shutil.which('clang') and 'clang') or (MSYS / 'clang.exe').as_posix()
path = dict(os.environ)
if os.name == 'nt' and MSYS.is_dir():
    path['PATH'] = os.environ.get('PATH', '') + os.pathsep + str(MSYS)
(ROOT / 'build').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT / 'build') as directory:  # (the compiler's temporary files too)
    path['TMP'] = path['TEMP'] = path['TMPDIR'] = directory
    exe = Path(directory) / ('smrpg-recomp.exe' if os.name == 'nt' else 'slow-frame-test')
    subprocess.run(shlex.split(compiler) + ['-std=gnu11', '-O1', '-Iruntime', 'runtime/nvn/slowframe.c',
                                            'runtime/log_redact.c', 'tools/test_slow_frame_log.c', '-o', str(exe), '-lpthread'],
                   cwd=ROOT, check=True, env=path)
    failed = 0
    for name, value, want in (('the default limits', None, PLAYING),
                              ('LARECOMP_SLOW_FRAME_MS=100', '100', forced(PLAYING, 100)),
                              ('LARECOMP_SLOW_FRAME_MS=0', '0', forced(PLAYING, 0))):
        env = {k: v for k, v in path.items() if not k.startswith('LARECOMP_')}
        if value is not None:
            env['LARECOMP_SLOW_FRAME_MS'] = value
        # (the timeout: a frame that waits for the stalled reader never returns)
        got = subprocess.run([str(exe)], check=True, capture_output=True, text=True, env=env, timeout=60).stderr.splitlines()
        if '-v' in sys.argv:
            print('\n'.join(got))
        if got != want:
            failed += 1
            print(f'FAIL: {name}')
            print('\n'.join(difflib.unified_diff(want, got, 'expected', 'log', lineterm='')))
        else:
            print(f'ok: {name} ({sum(s.startswith("[slow]") for s in got)} [slow] lines)')
    sys.exit(1 if failed else 0)
