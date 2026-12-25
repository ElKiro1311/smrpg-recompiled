"""The log's memory photo (issue #37). No game files, saves or GPU.

1. runtime/mem_info.c: what Linux says of the memory (/proc, amdgpu's files in /sys), read from folders made up here:
   with data, without files and with rubbish.
2. The photo when something fails, with the real functions of runtime/nvn/vulkan: a failed submission and a lost GPU
   take it, once, whatever the number of threads, and before the process ends.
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
MSYS = Path('C:/msys64/ucrt64/bin')  # (the Windows toolchain, when clang is not on the PATH)
failures = []
count = 0


def check(what, got, want):
    global count
    count += 1
    if got != want:
        failures.append(f'{what}\n      got:  {got!r}\n      want: {want!r}')


def build(tmp, name, sources, env):
    compiler = os.environ.get('CC') or (shutil.which('clang') and 'clang') or (MSYS / 'clang.exe').as_posix()
    exe = tmp / (name + ('.exe' if WINDOWS else ''))
    subprocess.run(shlex.split(compiler) + ['-std=gnu11', '-O1', '-Wall', '-Wno-unused-function', '-Iruntime']
                   + [str(s) for s in sources] + ['-o', str(exe), '-lpthread'], cwd=ROOT, check=True, env=env)
    return exe


# ------------------------------------------------------------------ what Linux says
READER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mem_info.h"
// reader line <proc> <drm> [<size>] | reader value <path> [<key>]
int main(int argc, char **argv) {
    if (argc >= 4 && !strcmp(argv[1], "line")) {
        size_t size = argc > 4 ? (size_t)atoi(argv[4]) : 512;
        char *out = malloc(size + 1);
        out[size] = 0x7f;  // (one past the end: not to be written)
        size_t n = mem_info_line(out, size, argv[2], argv[3]);
        if (out[size] != 0x7f || (size && (n >= size || strlen(out) != n))) return 3;
        fputs(size ? out : "", stdout);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "value")) {
        printf("%lld", (long long)mem_info_value(argv[2], argc > 3 ? argv[3] : NULL));
        return 0;
    }
    return 2;
}
'''

MEMINFO = ('MemTotal:       16318480 kB\nMemFree:          412000 kB\nMemAvailable:    8388608 kB\n'
           'Buffers:           10240 kB\n')
STATUS = 'Name:\tsmrpg-recomp\nVmPeak:\t 9000000 kB\nVmRSS:\t 2150400 kB\nThreads:\t41\n'
MB = 1 << 20


def tree(root, files):
    """proc/ and drm/ under root with these files (name -> text or bytes)"""
    for d in ('proc', 'drm'):
        (root / d).mkdir(parents=True, exist_ok=True)
    for name, text in files.items():
        p = root / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(text if isinstance(text, bytes) else text.encode())
    return root / 'proc', root / 'drm'


def card(n, **mb):
    """amdgpu's files of card n: card(0, vram_used=900, ...) in MB"""
    return {f'drm/card{n}/device/mem_info_{k}': f'{v * MB}\n' for k, v in mb.items()}


def reading(tmp, env):
    (tmp / 'reader.c').write_text(READER, encoding='utf-8')
    exe = build(tmp, 'reader', ['runtime/mem_info.c', tmp / 'reader.c'], env)

    def run(*args):
        r = subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True, env=env, timeout=30)
        return r.stdout if r.returncode == 0 else f'exit code {r.returncode}'

    def line(name, files, want, *size):
        proc, drm = tree(tmp / name, files)
        check(name, run('line', proc, drm, *size), want)

    ram = 'RAM 15936 MB, available 8192 MB, this process 2100 MB'
    full = {'proc/meminfo': MEMINFO, 'proc/self/status': STATUS,
            **card(0, vram_used=900, vram_total=8192, gtt_used=512, gtt_total=7968)}
    line('with data', full, f'{ram}; card0 VRAM 900/8192 MB, GTT 512/7968 MB')
    line('folder with spaces', full, f'{ram}; card0 VRAM 900/8192 MB, GTT 512/7968 MB')
    line('two cards, the first is not AMD', {**full, 'drm/card0/device/vendor': '0x10de\n',
         'drm/card0-HDMI-A-1/status': 'connected\n', **card(1, vram_used=1, vram_total=512, gtt_used=3, gtt_total=4000),
         **card(2, vram_used=7000, vram_total=8192, gtt_used=0, gtt_total=16000)},
         f'{ram}; card0 VRAM 900/8192 MB, GTT 512/7968 MB; card1 VRAM 1/512 MB, GTT 3/4000 MB; '
         'card2 VRAM 7000/8192 MB, GTT 0/16000 MB')
    line('no files', {}, '')
    check('no folders', run('line', tmp / 'there is no proc', tmp / 'there is no drm'), '')
    line('no card', {'proc/meminfo': MEMINFO, 'proc/self/status': STATUS}, ram)
    line('a card and nothing in proc', card(1, gtt_used=100, gtt_total=200), 'card1 GTT 100/200 MB')
    line('half the files', {'proc/meminfo': 'MemTotal:  2048 kB\n', **card(0, vram_used=5, gtt_total=9)},
         'RAM 2 MB; card0 VRAM 5 MB used, GTT 9 MB total')
    line('only this process', {'proc/self/status': STATUS}, 'this process 2100 MB')

    rubbish = {
        'empty': b'', 'words': b'lots\n', 'negative': b'-5\n', 'a number and more': b'123abc\n',
        'too big': b'99999999999999999999999999\n', 'binary': bytes(range(256)) * 4, 'blank': b'   \n',
    }
    for what, data in rubbish.items():
        files = {f'drm/card0/device/mem_info_{k}': data for k in ('vram_used', 'vram_total', 'gtt_used', 'gtt_total')}
        files.update({'proc/meminfo': data, 'proc/self/status': data})
        line(f'rubbish {what}', files, '')
    line('rubbish after the keys', {'proc/meminfo': 'MemTotal: kB\nMemAvailable: -1 kB\n',
                                    'proc/self/status': 'VmRSS:\t12 MB\n'}, '')
    line('a kB figure too big for bytes', {'proc/meminfo': 'MemTotal: 9223372036854775 kB\n'}, '')
    line('keys that only look alike', {'proc/meminfo': 'MemTotalHuge: 5 kB\nXMemTotal: 5 kB\n  MemTotal: 5 kB\n'
                                                       'MemAvailable 5 kB\n'}, '')
    line('one bad file of four', {**card(0, vram_used=1, vram_total=2, gtt_total=4),
                                  'drm/card0/device/mem_info_gtt_used': 'busy\n'},
         'card0 VRAM 1/2 MB, GTT 4 MB total')
    line('a key inside a very long line', {'proc/meminfo': 'x' * 255 + 'MemTotal: 5 kB\nMemTotal: 4096 kB\n'}, 'RAM 4 MB')
    proc, drm = tree(tmp / 'a folder where a file goes', {})
    (proc / 'meminfo').mkdir()
    (drm / 'card0/device/mem_info_vram_used').mkdir(parents=True)
    check('a folder where a file goes', run('line', proc, drm), '')

    many = {}
    for n in range(12):
        many.update(card(n, vram_used=1000, vram_total=8000, gtt_used=1000, gtt_total=8000))
    proc, drm = tree(tmp / 'more than fits', many)
    for size in (0, 1, 2, 17, 64, 512):
        got = run('line', proc, drm, size)
        check(f'cut at {size}', len(got) <= max(size - 1, 0) and not got.startswith('exit'), True)

    proc, _ = tree(tmp / 'values', {'proc/self/io': 'rchar: 123456\nwchar: 0\nread_bytes: 99\n'})
    check('rchar, in bytes', run('value', proc / 'self/io', 'rchar'), '123456')
    check('wchar at zero', run('value', proc / 'self/io', 'wchar'), '0')
    check('a key that is not there', run('value', proc / 'self/io', 'syscr'), '-1')
    check('a file that is not there', run('value', proc / 'self/nothing', 'rchar'), '-1')

    if sys.platform.startswith('linux'):  # (the real ones: RAM and this process at least)
        got = run('line', '/proc', '/sys/class/drm')
        check('this machine', all(w in got for w in ('RAM ', 'available ', 'this process ')), True)


# ------------------------------------------------------------------ the photo when something fails
def function(path, start, end='\n}\n'):
    s = (ROOT / path).read_text(encoding='utf-8')
    if start not in s:
        failures.append(f'{path}: without `{start}`')
        return None
    a = s.index(start)
    return s[a:s.index(end, a) + len(end)]


HARNESS = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
typedef int VkResult;
enum { VK_SUCCESS = 0, VK_ERROR_OUT_OF_HOST_MEMORY = -1, VK_ERROR_DEVICE_LOST = -4, VK_STRUCTURE_TYPE_SUBMIT_INFO_2 = 1 };
#define VK_NULL_HANDLE 0
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#define FATAL(...) do { fprintf(stderr, "FATAL " __VA_ARGS__); fflush(stderr); _Exit(17); } while (0)
static struct { int dev, timeline, queue; } g_vk = {1, 2, 3};
static VkResult result;
static _Atomic int photos, written;
void vk_log_memory(const char *why) {
    atomic_fetch_add(&photos, 1);
    usleep(50000);  // (a slow photo: whoever else finds out meanwhile must wait for it)
    fprintf(stderr, "PHOTO %s\n", why);
    atomic_store(&written, 1);
}
void vk_log_memory_failed(const char *why);
static bool g_fault_ext;
static int vkGetSemaphoreCounterValue(int dev, int sem, uint64_t *v) { *v = 7; return result; }
// (record.c's submit_run)
typedef struct { int cbs[2], wait[2], sig[3]; uint32_t ncb, nwait, nsig; uint64_t seq; } SubmitArgs;
typedef struct { int sType; uint32_t commandBufferInfoCount; const int *pCommandBufferInfos; uint32_t signalSemaphoreInfoCount;
                 const int *pSignalSemaphoreInfos; uint32_t waitSemaphoreInfoCount; const int *pWaitSemaphoreInfos; } VkSubmitInfo2;
#define NOW() 0ull
#define ADD(a, b) ((void)0)
static int prof, on;
static _Atomic uint64_t submitted;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv_done = PTHREAD_COND_INITIALIZER;
static void rq_watch(const char *what, uint64_t arg) {}
static void vk_queue_lock(void) {}
static void vk_queue_unlock(void) {}
static int vkQueueSubmit2(int q, int n, const VkSubmitInfo2 *si, int fence) { return result; }
void vk_devlost_dump(void) { fprintf(stderr, "DUMP\n"); }
@FUNCTIONS@
static void *finds_it_lost(void *a) {
    for (int i = 0; i < 10; i++) {
        vk_log_memory_failed("GPU lost");
        if (!atomic_load(&written)) return "back before the photo was written";
    }
    return NULL;
}
int main(int argc, char **argv) {
    const char *mode = argv[1];
    result = strstr(mode, "lost") ? VK_ERROR_DEVICE_LOST : strstr(mode, "memory") ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
    SubmitArgs a = {.seq = 9};
    if (!strncmp(mode, "submit-", 7)) submit_run(&a);
    else if (!strncmp(mode, "query-", 6)) vk_completed_seq();
    else {
        pthread_t t[8];
        for (int i = 0; i < 8; i++) pthread_create(&t[i], NULL, finds_it_lost, NULL);
        for (int i = 0; i < 8; i++) {
            void *bad;
            pthread_join(t[i], &bad);
            if (bad) { puts(bad); return 1; }
        }
    }
    printf("photos %d, submitted %llu\n", atomic_load(&photos), (unsigned long long)atomic_load(&submitted));
    return 0;
}
'''


def failing(tmp, env):
    vk = 'runtime/nvn/vulkan/'
    check_macro = function(vk + 'vk.h', '#define VK_CHECK(x)', '} } while (0)\n')
    report = function(vk + 'device.c', 'void vk_device_fault_report(void) {', '!g_fault_ext) return;\n')
    once = function(vk + 'device.c', 'void vk_log_memory_failed(const char *why) {')
    query = function(vk + 'exec.c', 'uint64_t vk_completed_seq(void) {')
    submit = function(vk + 'record.c', 'static void submit_run(const void *p) {')
    if None in (check_macro, report, once, query, submit):
        return
    functions = '\n'.join([check_macro, once, report + '}\n', query, submit])
    (tmp / 'photo.c').write_text(HARNESS.replace('@FUNCTIONS@', functions), encoding='utf-8')
    exe = build(tmp, 'photo', [tmp / 'photo.c'], env)
    # mode: (exit code, stdout, the photo's and the dump's lines in the log)
    cases = {
        'submit-ok': (0, 'photos 0, submitted 9\n', []),
        'submit-memory': (17, '', ['PHOTO submit failed']),
        'submit-lost': (17, '', ['PHOTO submit failed', 'DUMP']),
        'query-ok': (0, 'photos 0, submitted 0\n', []),
        'query-lost': (17, '', ['PHOTO GPU lost']),
        'threads': (0, 'photos 1, submitted 0\n', ['PHOTO GPU lost']),
    }
    for mode, (code, out, lines) in cases.items():
        try:
            r = subprocess.run([str(exe), mode], capture_output=True, text=True, env=env, timeout=20)
        except subprocess.TimeoutExpired:
            check(mode, 'did not end', 'ends')
            continue
        said = [s for s in r.stderr.splitlines() if s.startswith(('PHOTO', 'DUMP'))]
        check(mode, (r.returncode, r.stdout, said), (code, out, lines))


def main():
    env = dict(os.environ)
    if WINDOWS and MSYS.is_dir():  # (also for the runs: the programs need the toolchain's DLLs)
        env['PATH'] = os.environ.get('PATH', '') + os.pathsep + str(MSYS)
    (ROOT / 'build').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='mem-log-', dir=ROOT / 'build') as directory:
        tmp = Path(directory)
        env['TMP'] = env['TEMP'] = env['TMPDIR'] = str(tmp)  # (the compiler's temporary files, here)
        if (ROOT / 'runtime/mem_info.c').is_file():
            reading(tmp, env)
        else:
            failures.append('runtime/mem_info.c: nothing reads the memory Linux tells of')
        failing(tmp, env)
    for f in failures:
        sys.stdout.buffer.write(('FAIL  ' + f + '\n').encode('utf-8'))
    if failures:
        print(f'{len(failures)} failures of {count} checks')
        return 1
    print(f'PASS: {count} checks (the reading of /proc and /sys, and the photo of a failed submission or a lost GPU)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
