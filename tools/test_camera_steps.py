"""The camera moves of field scripts (runtime/hle/camera_steps.c) against the game's own counting, without the game
(tools/test_camera_steps.c): a chain of moves takes the same frames and ends in the same place as the game's, and moves
evenly on each frame; a lone move is left as it was. With LARECOMP_CAMERA_STEPS=0 (the game's moves) it fails."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
env = dict(os.environ)
if os.name == 'nt' and not env.get('CC') and not shutil.which('clang'):
    env['PATH'] = r'C:\msys64\ucrt64\bin;' + env.get('PATH', '')
cc = shlex.split(env['CC']) if env.get('CC') else [shutil.which('clang', path=env.get('PATH')) or 'clang']
with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / ('camera-steps-test.exe' if os.name == 'nt' else 'camera-steps-test')
    subprocess.run(cc + ['-std=gnu11', '-O1', '-w', '-D_FILE_OFFSET_BITS=64', '-Iruntime', 'tools/test_camera_steps.c',
                         'runtime/hle/camera_steps.c', 'runtime/log_redact.c', '-o', str(exe)],
                   cwd=ROOT, check=True, env=dict(env, TMP=directory, TEMP=directory, TMPDIR=directory))
    r = subprocess.run([str(exe)], env=env, capture_output=True, text=True)
    print(r.stdout, end='')
    if r.returncode and '-v' in sys.argv:
        print(r.stderr, end='')
    sys.exit(1 if r.returncode else 0)
