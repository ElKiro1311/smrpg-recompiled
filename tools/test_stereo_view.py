"""The 3D modes' list, saved values and full-width side by side halves; no game files or player settings are used."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
with tempfile.TemporaryDirectory() as directory:
    directory = Path(directory)
    exe = directory / ('stereo-view-test.exe' if os.name == 'nt' else 'stereo-view-test')
    subprocess.run(shlex.split(os.environ.get('CC', 'clang')) +
                   ['-std=gnu11', '-Iruntime', 'runtime/settings.c', 'runtime/log_redact.c', 'runtime/cosmetic_colour.c',
                    'tools/test_stereo_view.c', '-o', str(exe), '-lm'], cwd=ROOT, check=True)
    subprocess.run([str(exe)], check=True)
    ini = directory / 'test.ini'
    # every saved value reads back as itself; anything else is "Off"
    for saved, read in [('0', 0), ('1', 1), ('2', 2), ('3', 3), ('4', 4), ('5', 0), ('-1', 0), ('', 0), ('sbs', 0)]:
        ini.write_text(f'stereo_mode = {saved}\n')
        subprocess.run([str(exe), str(read)], env=dict(os.environ, LARECOMP_SETTINGS=str(ini)), check=True,
                       capture_output=True)
        assert f'stereo_mode = {read}\n' in ini.read_text(), (saved, ini.read_text())
    print('saved values passed (0..4 as they are, others Off)')
