"""Issue #37: the crash dialog must say what happened when graphics fail. No game files, saves or GPU.

Every graphics FATAL line, as the program itself writes it (the VK_CHECK macro and the call sites are taken from
runtime/nvn/vulkan/vk.h, exec.c, record.c and device.c, and the direct FATAL format strings from the same files),
goes into the real rt_crash_explain (runtime/crash_explain.c, via rt_fatal_msg), and the text it chooses is checked.

Vulkan result codes: -1 (out of host memory) and -2 (out of device memory) are out of memory. -4 (device lost) is
not: on AMD Linux (RADV) any failed submission returns -4, even one that ran out of memory, so the dialog must not
claim the GPU died nor send the player to update the driver as if that were the fix.
"""
import ast
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
VK = ROOT / 'runtime/nvn/vulkan'
WINDOWS = os.name == 'nt'
MSYS = Path('C:/msys64/ucrt64/bin')  # (the Windows toolchain, when clang is not on the PATH)
failures = []
count = 0


def check(what, cond, detail=''):
    global count
    count += 1
    if not cond:
        failures.append(f'{what}: {detail}' if detail else what)


def build(tmp, name, sources, env):
    compiler = os.environ.get('CC') or (shutil.which('clang') and 'clang') or (MSYS / 'clang.exe').as_posix()
    exe = tmp / (name + ('.exe' if WINDOWS else ''))
    subprocess.run(shlex.split(compiler) + ['-std=gnu11', '-O1', '-Wall', '-Wno-unused-function', '-Iruntime']
                   + [str(s) for s in sources] + ['-o', str(exe), '-lpthread'], cwd=ROOT, check=True, env=env)
    return exe


def source(name):
    return (VK / name).read_text(encoding='utf-8')


def function(path, start, end='\n}\n'):
    s = (ROOT / path).read_text(encoding='utf-8')
    if start not in s:
        failures.append(f'{path}: without `{start}`')
        return None
    a = s.index(start)
    return s[a:s.index(end, a) + len(end)]


def vk_check_expr(path, fn):
    """The exact expression inside VK_CHECK(<fn>(...)) in path, taken from the file (not retyped)."""
    m = re.search(r'VK_CHECK\((' + re.escape(fn) + r'(?:[^()]|\([^()]*\))*)\)\s*;', (ROOT / path).read_text(encoding='utf-8'))
    if not m:
        failures.append(f'{path}: VK_CHECK({fn}(...)) not found')
        return None
    return m.group(1)


def fatal_format(path, marker):
    """The first FATAL("...") format in path containing marker, decoded from the C literal in the file."""
    for raw in re.findall(r'FATAL\("((?:[^"\\]|\\.)*)"', (ROOT / path).read_text(encoding='utf-8')):
        text = ast.literal_eval('"' + raw + '"')
        if marker in text:
            return text
    failures.append(f'{path}: FATAL with `{marker}` not found')
    return None


def fill(fmt, *values):
    """A FATAL format with sample values in place of %llu / %d, in order."""
    it = iter(values)
    return re.sub(r'%ll[du]|%d', lambda m: str(next(it)), fmt).replace('%%', '%')


# ------------------------------------------------------------------ the lines, as written by the program
GENERATOR = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
typedef int VkResult;
enum { VK_SUCCESS = 0, VK_ERROR_DEVICE_LOST = -4 };
#define FATAL(...) do { fprintf(stdout, "FATAL " __VA_ARGS__); fflush(stdout); _Exit(17); } while (0)
void vk_device_fault_report(void) {}
static struct { int dev, timeline; void *vma; } g_vk;
static int code_;
static int vkGetSemaphoreCounterValue(int dev, int sem, uint64_t *v) { *v = 0; return code_; }
static int vmaCreateBuffer(void *a, void *b, void *c, void *d, void *e, void *f) { return code_; }
@MACRO@
int main(int argc, char **argv) {
    code_ = atoi(argv[2]);
    uint64_t v = 0;
    VkResult r = (VkResult)code_;
    int bi, ai, buf, mem, info;
    if (!strcmp(argv[1], "query")) VK_CHECK(@QUERY@);
    else if (!strcmp(argv[1], "submit")) VK_CHECK(@SUBMIT@);
    else if (!strcmp(argv[1], "buffer")) VK_CHECK(@BUFFER@);
    return 0;  // (the FATAL above ends the process first, as in the game)
}
'''

# ------------------------------------------------------------------ the real text chooser
EXPLAINER = r'''
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "game_addresses.h"
void rt_fatal_msg(const char *fmt, ...);
void rt_crash_explain(char *out, size_t n, const char *log_path);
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
    if (argc < 2) return 2;
    rt_fatal_msg("%s", argv[1]);  // (what FATAL(...) stored: the message, without the "FATAL:" log prefix)
    char out[2048];
    rt_crash_explain(out, sizeof out, argc > 2 ? argv[2] : "");
    fputs(out, stdout);
    return 0;
}
'''

HEDGED = 'stopped responding or rejected'
OOM_TIP = 'lower resolution'
LOG_TIP = 'entire lasrecomp.log'


def generated_line(tmp, env, macro, exprs, mode, code):
    src = (GENERATOR.replace('@MACRO@', macro).replace('@QUERY@', exprs['query'])
           .replace('@SUBMIT@', exprs['submit']).replace('@BUFFER@', exprs['buffer']))
    (tmp / 'lines.c').write_text(src, encoding='utf-8')
    exe = build(tmp, 'lines', [tmp / 'lines.c'], env)
    r = subprocess.run([str(exe), mode, str(code)], capture_output=True, text=True, env=env, timeout=20)
    if r.returncode != 17 or not r.stdout.startswith('FATAL '):
        failures.append(f'generator {mode} {code}: exit {r.returncode}, out {r.stdout!r}')
        return None
    return r.stdout[len('FATAL '):].rstrip('\n')


def main():
    env = dict(os.environ)
    if WINDOWS and MSYS.is_dir():  # (also for the runs: the programs need the toolchain's DLLs)
        env['PATH'] = os.environ.get('PATH', '') + os.pathsep + str(MSYS)
    (ROOT / 'build').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='fatal-msg-', dir=ROOT / 'build') as directory:
        tmp = Path(directory)
        env['TMP'] = env['TEMP'] = env['TMPDIR'] = str(tmp)  # (the compiler's temporary files, here)

        macro = function('runtime/nvn/vulkan/vk.h', '#define VK_CHECK(x)', '} } while (0)\n')
        exprs = {'query': vk_check_expr('runtime/nvn/vulkan/exec.c', 'vkGetSemaphoreCounterValue'),
                 'submit': None, 'buffer': vk_check_expr('runtime/nvn/vulkan/exec.c', 'vmaCreateBuffer')}
        m = re.search(r'VK_CHECK\((r)\)\s*;', source('record.c'))
        if m:
            exprs['submit'] = m.group(1)
        else:
            failures.append('record.c: VK_CHECK(r) not found')
        formats = {name: fatal_format(path, marker) for name, path, marker in [
            ('wait', 'runtime/nvn/vulkan/exec.c', 'vkWaitSemaphores:'),
            ('timeout', 'runtime/nvn/vulkan/exec.c', 'did not finish submission'),
            ('uploads', 'runtime/nvn/vulkan/exec.c', 'ran out of memory for uploads'),
            ('present', 'runtime/nvn/vulkan/record.c', 'vkQueuePresentKHR: device lost'),
            ('instance', 'runtime/nvn/vulkan/device.c', 'vkCreateInstance:'),
            ('nodev', 'runtime/nvn/vulkan/device.c', 'no Vulkan device'),
            ('oldapi', 'runtime/nvn/vulkan/device.c', 'no Vulkan 1.3 device'),
            ('olderloader', 'runtime/nvn/vulkan/device.c', 'vulkan-1.dll is older'),
            ('queue', 'runtime/nvn/vulkan/device.c', 'no graphics+present queue'),
        ]}
        if None in (macro, *exprs.values(), *formats.values()):
            return report()

        (tmp / 'explain.c').write_text(EXPLAINER, encoding='utf-8')
        explainer = build(tmp, 'explain', ['runtime/crash_explain.c', tmp / 'explain.c'], env)

        def explain(line):
            r = subprocess.run([str(explainer), line, 'lasrecomp.log'], capture_output=True, text=True,
                               env=env, timeout=20)
            if r.returncode != 0:
                failures.append(f'explain {line!r}: exit {r.returncode}, stderr {r.stderr!r}')
                return ''
            return r.stdout

        def hedged(what, line):
            out = explain(line)
            check(what, out.startswith('Your graphics stopped'), out)
            check(what + ': says stopped or rejected', HEDGED in out, out)
            check(what + ': known cause is graphics memory', OOM_TIP in out and '3D' in out and 'close other programs' in out.lower(), out)
            check(what + ': asks for the whole log', LOG_TIP in out and 'Log file:\nlasrecomp.log' in out, out)
            check(what + ': does not claim the GPU died', 'died' not in out and 'dead' not in out and 'your GPU is lost' not in out.lower(), out)
            check(what + ': does not send to update the driver', 'update your graphics driver' not in out.lower()
                  and 'latest driver' not in out.lower(), out)
            check(what + ': not the generic text', 'stopped because of an error' not in out, out)

        def oom(what, line):
            out = explain(line)
            check(what, out.startswith('Out of memory'), out)
            check(what + ': usable advice', 'Close other programs' in out and OOM_TIP in out and LOG_TIP in out, out)

        def vulkan13(what, line):
            out = explain(line)
            check(what, out.startswith('Graphics driver error') and 'Vulkan 1.3' in out, out)

        # VK_CHECK lines, as the macro writes them (submit = record.c's `r`, query = exec.c's semaphore query)
        hedged('query failed: -4', generated_line(tmp, env, macro, exprs, 'query', -4))
        hedged('submit failed: -4', generated_line(tmp, env, macro, exprs, 'submit', -4))
        hedged('create buffer failed: -4', generated_line(tmp, env, macro, exprs, 'buffer', -4))
        oom('submit failed: -1 (host memory)', generated_line(tmp, env, macro, exprs, 'submit', -1))
        oom('submit failed: -2 (device memory)', generated_line(tmp, env, macro, exprs, 'submit', -2))
        oom('create buffer failed: -2', generated_line(tmp, env, macro, exprs, 'buffer', -2))
        out = explain(generated_line(tmp, env, macro, exprs, 'submit', -3))
        check('submit failed: -3 (other)', out.startswith('Graphics driver error') and 'rejected the work' in out
              and 'Vulkan 1.3' not in out and LOG_TIP in out, out)

        # the direct FATAL lines of exec.c / record.c / device.c
        hedged('vkWaitSemaphores: -4 (device lost)', fill(formats['wait'], -4))
        oom('vkWaitSemaphores: -2 (device lost)', fill(formats['wait'], -2))
        hedged('vkQueuePresentKHR: device lost', formats['present'])
        out = explain(fill(formats['timeout'], 42))
        check('GPU did not finish within 10 s', out.startswith('Your graphics stopped responding')
              and 'did not finish in time' in out and LOG_TIP in out
              and 'update your graphics driver' not in out.lower(), out)
        oom('graphics card ran out of memory for uploads', fill(formats['uploads'], 16, 3))

        # the startup lines that were already explained stay as they were
        vulkan13('vkCreateInstance: -9', fill(formats['instance'], -9))
        vulkan13('no Vulkan device', formats['nodev'])
        out = explain(formats['oldapi'].replace('%s', 'AMD Radeon R9 200 Series').replace('%u.%u', '1.2'))
        check('no Vulkan 1.3 device: names the card', out.startswith('Your graphics card or its driver is too old')
              and 'needs Vulkan 1.3, but your AMD Radeon R9 200 Series only offers Vulkan 1.2.' in out, out)
        out = explain(formats['olderloader'].replace('%u.%u', '1.2'))
        check('vulkan-1.dll older than 1.3: says so with its version', out.startswith('Your Vulkan library is too old')
              and 'needs Vulkan 1.3, but vulkan-1.dll on your PC only offers Vulkan 1.2.' in out, out)
        vulkan13('no graphics+present queue', formats['queue'])

        # and a non-graphics fatal keeps the generic text
        out = explain('something else broke')
        check('unrelated fatal', out.startswith('SMRPG Recomp stopped because of an error'), out)
    return report()


def report():
    for f in failures:
        sys.stdout.buffer.write(('FAIL  ' + f + '\n').encode('utf-8'))
    if failures:
        print(f'{len(failures)} failures of {count} checks')
        return 1
    print(f'PASS: {count} checks (every graphics FATAL line, taken from the real macro and formats, explained)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
