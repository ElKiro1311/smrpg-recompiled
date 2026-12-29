"""On a PC with an ARM processor the setup says so before it does anything (issue #27), and only the setup: the program
still starts. Windows only, no window is opened.

The installer is compiled here from tools/installer/installer.c into a scratch folder under build/, next to a copy of
build/smrpg-recomp.exe (`make build/smrpg-recomp.exe` first), laid out as the release RecompLauncher installs. An ARM
PC is pretended with SMRPG_TEST_NATIVE_MACHINE=arm64.

usage: python tools/test_arm_notice.py
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
EXE = ROOT / 'build/smrpg-recomp.exe'
MSYS = Path('C:/msys64/ucrt64/bin')
sys.stdout.reconfigure(encoding='utf-8', errors='replace')

EXIT_ARM = 4
EXIT_MISSING_FILES = 5  # (recomplauncher.json's exit_codes; not 3: abort() ends a fatal error with 3, issue #40)
NOTICE = {
    'en': "This PC has an ARM processor (a Snapdragon, for example), and the game can't be set up on it yet. You can "
          "set it up on a PC with an Intel or AMD processor and copy the whole folder here.",
    'es': 'Este PC tiene un procesador ARM (un Snapdragon, por ejemplo) y el juego todavía no se puede preparar en él. '
          'Puedes prepararlo en un PC con procesador Intel o AMD y copiar aquí la carpeta entera.',
}
failures = []


def check(what, ok, got=''):
    print(('ok    ' if ok else 'FAIL  ') + what)
    if not ok:
        failures.append(what)
        if got != '':
            print(f'      got: {got!r}')


def environment(arm, **more):
    """this PC's, without any switch of the port's left in it; arm: the setup and the program take the PC for ARM"""
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(('SMRPG_', 'LARECOMP_', 'LASRECOMP_', 'RECOMPLAUNCHER'))}
    env['PATH'] = str(MSYS) + os.pathsep + env.get('PATH', '')  # (the DLLs of a build from source)
    if arm:
        env['SMRPG_TEST_NATIVE_MACHINE'] = 'arm64'
    env.update(more)
    return env


def run(argv, arm, **more):
    start = time.monotonic()
    p = subprocess.run([str(a) for a in argv], env=environment(arm, **more), stdin=subprocess.DEVNULL,
                       capture_output=True, timeout=120, creationflags=subprocess.CREATE_NO_WINDOW)
    p.seconds = time.monotonic() - start
    p.out = p.stdout.decode('utf-8', 'replace').replace('\r', '')
    p.err = p.stderr.decode('utf-8', 'replace').replace('\r', '')
    return p


def put(path, data=b'x'):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def snapshot(folder):
    """every folder and file under it, each file with its size, date and contents"""
    if not folder.exists():
        return None
    got = {}
    for p in sorted(folder.rglob('*')):
        name = p.relative_to(folder).as_posix()
        if p.is_dir():
            got[name + '/'] = None
        else:
            s = p.stat()
            got[name] = (s.st_size, s.st_mtime_ns, hashlib.sha256(p.read_bytes()).hexdigest())
    return got


def differences(before, after):
    if before is None or after is None:
        return [] if before == after else ['the folder itself']
    return sorted(k for k in before.keys() | after.keys() if before.get(k, 0) != after.get(k, 0))


def compile_installer(work):
    clang = shutil.which('clang', path=str(MSYS)) or shutil.which('clang')
    if not clang:
        sys.exit('no clang (MSYS2 UCRT64, docs/BUILD-windows.md)')
    out = work / 'installer.exe'
    env = environment(False, TMP=str(work), TEMP=str(work))
    p = subprocess.run([clang, '-O2', '-Wall', '-Wno-unused-function', '-municode', '-mwindows',
                        '-DINSTALLER_VERSION="0.0.0-test"', str(ROOT / 'tools/installer/installer.c'), '-o', str(out),
                        '-static', '-lzstd', '-lcomctl32', '-lcomdlg32', '-lole32', '-luuid', '-lshell32', '-luser32',
                        '-lgdi32'], env=env, capture_output=True, text=True, errors='replace')
    if p.returncode:
        sys.exit('the installer does not compile:\n' + p.stderr)
    return out


def a_copy(folder):
    """as much of an extracted copy as it takes to get past the first look at it: the next thing the setup misses is
    exefs\\main.npdm (nothing of the game: a header with version 1.0.0's build ID)"""
    header = bytearray(0x100)
    header[:4] = b'NSO0'
    header[0x40:0x50] = bytes.fromhex('e968832cade2ad7cbd85b6c6dfe1d9c1')
    put(folder / 'exefs/main', bytes(header))
    put(folder / 'romfs/Data/file.bin')
    return folder


def an_installation(folder, program, installer):
    """the release's folder as RecompLauncher installs it: the program, and the setup as builder\\prepare.exe"""
    (folder / 'builder').mkdir(parents=True)
    shutil.copy2(program, folder / 'smrpg-recomp.exe')
    shutil.copy2(installer, folder / 'builder/prepare.exe')
    return folder


def a_set_up_game(folder):
    """what an earlier setup leaves in the installation (with the stamp that says "built already")"""
    a_copy(folder / 'extracted')
    put(folder / 'extracted/exefs/main.npdm')
    put(folder / 'extracted/lasgame.dll')
    put(folder / 'extracted/.builder/prepared.txt', b'0.0.0-test x86-64-v3\n')
    put(folder / 'install.log', b'12:00:00 ==== installer 0.0.0-test\n')
    put(folder / 'larecomp.ini', b'[settings]\nwindow_mode=window\n')
    put(folder / 'save/save_0/SMR_Save_Ver0011000')
    return folder


def refused(what, p, lang):
    """the windowless setup stopped at once, with its code and one line: the notice"""
    check(f'{what}: exit code {EXIT_ARM}', p.returncode == EXIT_ARM, p.returncode)
    check(f'{what}: the error line is the notice', p.out == f'error: {NOTICE[lang]}\n', p.out)
    check(f'{what}: at once', p.seconds < 30, p.seconds)


def unchanged(what, before, folder):
    d = differences(before, snapshot(folder))
    check(f'{what}: not a file more, less or changed', not d, d)


def tests(work):
    installer = compile_installer(work)
    copy = a_copy(work / 'copia de José')  # (spaces and an accent)

    for lang in ('en', 'es'):
        new = an_installation(work / f'n {lang}', EXE, installer)
        before = snapshot(new)
        p = run([new / 'smrpg-recomp.exe', '--prepare', f'--game={copy}', '--lang', lang], arm=True)
        refused(f'ARM, --prepare on a new installation ({lang})', p, lang)
        unchanged(f'ARM, --prepare on a new installation ({lang})', before, new)

        old = a_set_up_game(an_installation(work / f'o {lang}', EXE, installer))
        before = snapshot(old)
        for name, args in (('another copy', [f'--game={copy}']), ('no copy, as on an update', [])):
            p = run([old / 'smrpg-recomp.exe', '--prepare', *args, '--lang', lang], arm=True)
            refused(f'ARM, --prepare over a set up game, {name} ({lang})', p, lang)
            unchanged(f'ARM, --prepare over a set up game, {name} ({lang})', before, old)

    # the installer itself, told where to install: the folder is not even created
    for name, args in (('with its progress', ['--progress', '--lang', 'en']), ('silent', [])):
        never = work / f'no {len(args)}'
        p = run([installer, '--auto', '--hidden', '--no-shortcuts', f'--game={copy}', f'--dest={never}', *args],
                arm=True)
        check(f'ARM, the installer, {name}: exit code {EXIT_ARM}', p.returncode == EXIT_ARM, p.returncode)
        check(f'ARM, the installer, {name}: the folder is not created', not never.exists())
        if args:
            check(f'ARM, the installer, {name}: the notice', p.out == f'error: {NOTICE["en"]}\n', p.out)

    # asked to go on: past that point, and the log says so
    anyway = an_installation(work / 'go', EXE, installer)
    argv = [anyway / 'smrpg-recomp.exe', '--prepare', f'--game={copy}', '--lang', 'en']
    p = run(argv, arm=True, SMRPG_SETUP_ON_ARM='1')
    log = (anyway / 'install.log').read_text(encoding='utf-8') if (anyway / 'install.log').exists() else ''
    check('ARM with SMRPG_SETUP_ON_ARM=1: it looks at the copy', p.returncode == 1 and 'main.npdm' in p.out,
          (p.returncode, p.out))
    check('ARM with SMRPG_SETUP_ON_ARM=1: no notice', NOTICE['en'] not in p.out, p.out)
    check("ARM with SMRPG_SETUP_ON_ARM=1: the log says the processor and why it goes on",
          "this PC's processor: arm64 (SMRPG_SETUP_ON_ARM=1" in log, log)
    zero = an_installation(work / 'zero', EXE, installer)
    before = snapshot(zero)
    p = run([zero / 'smrpg-recomp.exe', '--prepare', f'--game={copy}', '--lang', 'en'], arm=True,
            SMRPG_SETUP_ON_ARM='0')
    refused('ARM with SMRPG_SETUP_ON_ARM=0', p, 'en')
    unchanged('ARM with SMRPG_SETUP_ON_ARM=0', before, zero)

    # nothing pretended (and an x64 PC pretended): as always
    for name, more in (('this PC', {}), ('x64', {'SMRPG_TEST_NATIVE_MACHINE': 'x64'})):
        usual = an_installation(work / f'u {len(more)}', EXE, installer)
        p = run([usual / 'smrpg-recomp.exe', '--prepare', f'--game={copy}', '--lang', 'en'], arm=False, **more)
        log = (usual / 'install.log').read_text(encoding='utf-8') if (usual / 'install.log').exists() else ''
        check(f'{name}: it looks at the copy', p.returncode == 1 and 'main.npdm' in p.out, (p.returncode, p.out))
        check(f'{name}: no word of ARM', 'ARM' not in p.out and 'SMRPG_SETUP_ON_ARM' not in log, (p.out, log))
        check(f'{name}: the log says x64', "this PC's processor: x64" in log, log)

    # the program on an ARM PC: it starts as anywhere else (here as far as looking for its game files, without any:
    # code EXIT_MISSING_FILES and no window), and its log says the real processor
    for arm, arch in ((True, 'arm64'), (False, 'x64')):
        data = work / f'data {arch}'
        data.mkdir()
        p = run([work / 'n en/smrpg-recomp.exe'], arm=arm, LARECOMP_NO_LAUNCHER='1', LARECOMP_DATA_ROOT=str(data))
        info = next((line for line in (p.err + p.out).split('\n') if line.startswith('[info] ')), '')
        check(f'the program on {arch}: it gets to its game files', p.returncode == EXIT_MISSING_FILES and 'no game files' in p.err,
              (p.returncode, p.err[-600:]))
        check(f'the program on {arch}: the log says {arch}', f', {arch})' in info, info or p.err[-600:])
        check(f'the program on {arch}: no notice', NOTICE['en'] not in p.out + p.err)

    codes = json.loads((ROOT / 'recomplauncher.json').read_text(encoding='utf-8'))['exit_codes']
    check(f'recomplauncher.json explains code {EXIT_ARM}', codes.get(str(EXIT_ARM)) == NOTICE['en'],
          codes.get(str(EXIT_ARM)))


def main():
    if os.name != 'nt':
        sys.exit('Windows only')
    if not EXE.exists():
        sys.exit(f'{EXE} is missing: make build/smrpg-recomp.exe first')
    # (short names all the way: the installer refuses an installation folder of more than 110 characters)
    work = Path(tempfile.mkdtemp(prefix='arm-', dir=ROOT / 'build'))
    try:
        tests(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)  # (this run's own scratch folder)
    print(f'{len(failures)} failures' if failures else 'all passed')
    sys.exit(1 if failures else 0)


main()
