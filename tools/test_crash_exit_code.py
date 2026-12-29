"""Issue #40: a lost GPU must not be summarised as missing game files.

A run that ends with

    FATAL: r failed: -4 (record.c:...)
    [crash] Your graphics stopped

shows that dialog, correct as far as it goes. But a fatal error ends in abort()
(runtime/dispatch.c rt_fatal_trace, after the dialog), and on Windows the C runtime
ends an abort with exit code 3 - the code main() also returned when the game files
or the game code were missing at startup, and the code recomplauncher.json mapped
to "run the setup again". RecompLauncher summarises a run by that exit code, so a
lost GPU read as a broken installation.

This test pins both sides, with no game files, saves or GPU:

- the GPU-lost log tail above goes through the real rt_crash_explain
  (runtime/crash_explain.c, as tools/test_fatal_msg.py drives it): the dialog says
  the graphics stopped and never mentions missing files or setting up again;
- the exit code a fatal error actually ends with (a compiled abort() probe, run
  here) summarises under recomplauncher.json's exit_codes to nothing about missing
  files or running the setup again;
- a start with no game files (the real build/smrpg-recomp.exe in an empty data
  folder, as tools/test_arm_notice.py runs it) still exits with the code whose
  summary says the files are missing and to run the setup again, and that code is
  not the abort code;
- a run that stops because game files are missing midway (the explainer with the
  RomFS count short of the game's) still explains that files are missing and to
  set the game up again.

usage: python tools/test_crash_exit_code.py   (make build/smrpg-recomp.exe first)
"""
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
EXE = ROOT / 'build/smrpg-recomp.exe'
WINDOWS = os.name == 'nt'
MSYS = Path('C:/msys64/ucrt64/bin')  # (the Windows toolchain, when clang is not on the PATH)
failures = []
count = 0

MISSING_SUMMARY = 'The game files or the game code are missing from the installation: run the setup again.'


def check(what, cond, detail=''):
    global count
    count += 1
    print(('ok    ' if cond else 'FAIL  ') + what)
    if not cond:
        failures.append(what)
        if detail != '':
            print(f'      got: {detail!r}')


def build(tmp, name, sources, env):
    compiler = os.environ.get('CC') or (shutil.which('clang') and 'clang') or (MSYS / 'clang.exe').as_posix()
    exe = tmp / (name + ('.exe' if WINDOWS else ''))
    subprocess.run(shlex.split(compiler) + ['-std=gnu11', '-O1', '-Wall', '-Wno-unused-function', '-Iruntime']
                   + [str(s) for s in sources] + ['-o', str(exe), '-lpthread'], cwd=ROOT, check=True, env=env)
    return exe


# the real text chooser (runtime/crash_explain.c), driven like tools/test_fatal_msg.py, plus the RomFS count
EXPLAINER = r'''
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "game_addresses.h"
void rt_fatal_msg(const char *fmt, ...);
void rt_crash_explain(char *out, size_t n, const char *log_path);
extern int rt_romfs_files;
void rt_logf(const char *fmt, ...) {  // (the [crash] log line: not stdout, diagnostics keep it)
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}
bool plat_module_name(uint64_t pc, char *out, size_t n) { return false; }
const char *rt_host_fn_name(uint64_t pc, uint64_t *offset) { return NULL; }
const GameVersion *game_version(void) { return NULL; }
uint64_t game_romfs_bytes(const GameVersion *v) { return 0; }
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    rt_romfs_files = atoi(argv[2]);  // (files the RomFS held when the run stopped; -1: not read)
    rt_fatal_msg("%s", argv[1]);  // (what FATAL(...) stored: the message, without the "FATAL:" log prefix)
    char out[2048];
    rt_crash_explain(out, sizeof out, argc > 3 ? argv[3] : "");
    fputs(out, stdout);
    return 0;
}
'''

ABORT_PROBE = r'''
#include <stdlib.h>
#include <crtdbg.h>
int main(void) {
    // (plat_init in runtime/platform/windows.c: abort() without the CRT's own dialog or error report)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    abort();  // (what rt_fatal_trace ends a fatal error with, after the dialog)
    return 0;
}
'''

# a log that ends as the player's did (issue #40): the submission failed with the device lost
GPU_LOG_TAIL = 'FATAL: r failed: -4 (record.c:123)\n[crash] Your graphics stopped\n'
REINSTALL_WORDS = ('missing', 'run the setup', 'set them up again', 'installer')


def main():
    if not WINDOWS:
        sys.exit('Windows only (the abort exit code it pins is the Windows CRT one)')
    if not EXE.exists():
        sys.exit(f'{EXE} is missing: make build/smrpg-recomp.exe first')
    env = dict(os.environ)
    if MSYS.is_dir():  # (also for the runs: the programs need the toolchain's DLLs - first, as in
        # tools/test_arm_notice.py: another SDL3.dll earlier in the PATH (a tool's own copy) would load instead)
        env['PATH'] = str(MSYS) + os.pathsep + os.environ.get('PATH', '')
    (ROOT / 'build').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='crash-exit-', dir=ROOT / 'build') as directory:
        tmp = Path(directory)
        env['TMP'] = env['TEMP'] = env['TMPDIR'] = str(tmp)  # (the compiler's temporary files, here)

        (tmp / 'explain.c').write_text(EXPLAINER, encoding='utf-8')
        explainer = build(tmp, 'explain', ['runtime/crash_explain.c', tmp / 'explain.c'], env)
        (tmp / 'abort.c').write_text(ABORT_PROBE, encoding='utf-8')
        abort_probe = build(tmp, 'abort', [tmp / 'abort.c'], env)

        def explain(line, romfs_files):
            r = subprocess.run([str(explainer), line, str(romfs_files), 'lasrecomp.log'], capture_output=True,
                               text=True, env=env, timeout=20)
            if r.returncode != 0:
                failures.append(f'explain {line!r}: exit {r.returncode}, stderr {r.stderr!r}')
                return ''
            return r.stdout

        def summary_for(code):
            """RecompLauncher's summary of a run: recomplauncher.json's text for its exit code (none if unmapped)"""
            return exit_codes.get(str(code), '')

        exit_codes = json.loads((ROOT / 'recomplauncher.json').read_text(encoding='utf-8'))['exit_codes']

        # the GPU-lost tail: the fatal line as written by VK_CHECK (runtime/nvn/vulkan/vk.h), RomFS whole
        fatal_line = GPU_LOG_TAIL.splitlines()[0][len('FATAL: '):]
        out = explain(fatal_line, -1)
        check('graphics lost: the dialog says the graphics stopped', out.startswith('Your graphics stopped'), out)
        check('graphics lost: the dialog never sends the player to reinstall',
              not any(w in out.lower() for w in REINSTALL_WORDS), out)

        # a fatal error ends in abort(): that exit code must not summarise as missing files
        probe = subprocess.run([str(abort_probe)], capture_output=True, env=env, timeout=20,
                               creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        abort_code = probe.returncode
        check('fatal error: abort() here ends with a code', abort_code != 0, abort_code)
        summary = summary_for(abort_code)
        check(f'graphics lost: exit code {abort_code} does not summarise as missing files',
              'missing' not in summary and 'setup again' not in summary, summary)

        # files missing at startup still get the reinstall summary, with their own code
        data = tmp / 'empty data'
        data.mkdir()
        run_env = {k: v for k, v in env.items()
                   if not k.upper().startswith(('SMRPG_', 'LARECOMP_', 'LASRECOMP_', 'RECOMPLAUNCHER'))}
        run_env.update(LARECOMP_NO_LAUNCHER='1', LARECOMP_DATA_ROOT=str(data))
        p = subprocess.run([str(EXE)], env=run_env, stdin=subprocess.DEVNULL, capture_output=True, timeout=120,
                           creationflags=subprocess.CREATE_NO_WINDOW)
        err = p.stderr.decode('utf-8', 'replace')
        check('files missing at startup: the program says so and stops before the game',
              'no game files' in err or 'no game code library' in err, err[-600:])
        check('files missing at startup: its code is not the abort code', p.returncode != abort_code,
              (p.returncode, abort_code))
        check('files missing at startup: its summary still says to run the setup again',
              summary_for(p.returncode) == MISSING_SUMMARY, (p.returncode, summary_for(p.returncode)))
        check('files missing at startup: no other code carries that summary',
              [c for c, text in exit_codes.items() if text == MISSING_SUMMARY] == [str(p.returncode)],
              exit_codes)

        # files missing midway still get the reinstall advice in the dialog
        out = explain('something else broke', 1000)
        check('files missing midway: the dialog says the game files are incomplete',
              out.startswith('Your game files are incomplete'), out)
        check('files missing midway: the dialog still says to set the game up again',
              'set them up again' in out, out)

    if failures:
        print(f'{len(failures)} failures of {count} checks')
        return 1
    print(f'PASS: {count} checks (a lost GPU never summarises as missing files; missing files still do)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
