"""The guest heap on Linux: one block of driver memory, or lazy chunks (issue #37). No game files, saves or GPU.

Builds the real decision code of runtime/nvn/vulkan against a made-up Vulkan: device.c's choice (the lines of
create_device that make it, and the functions they call), then exec.c's two followers (guest_heap_dmabuf up to the
buffer it would create, and gmem_lazy). Each case is a machine and its environment variables.
"""
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
VULKAN = ROOT / 'runtime/nvn/vulkan'
WINDOWS = os.name == 'nt'
MSYS = Path('C:/msys64/ucrt64/bin')  # (the Windows toolchain, when clang is not on the PATH)

FAKE = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_MAX_MEMORY_TYPES 32
typedef uint32_t VkMemoryPropertyFlags;
enum { VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 1, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT = 2,
       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT = 4, VK_MEMORY_PROPERTY_HOST_CACHED_BIT = 8 };
enum { VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU = 1 };
typedef struct {
    uint32_t memoryTypeCount;
    struct { VkMemoryPropertyFlags propertyFlags; uint32_t heapIndex; } memoryTypes[VK_MAX_MEMORY_TYPES];
    struct { uint64_t size; } memoryHeaps[16];
} VkPhysicalDeviceMemoryProperties;
static struct {
    void *phys, *dev;
    struct { char deviceName[128]; uint32_t vendorID, deviceType; struct { uint64_t maxStorageBufferRange; } limits; } props;
    bool host_import, dmabuf, map_placed, ssbo_chunks, lazy_heap, bda, heap_probe, heap_block;
    int heap_block_type;
} g_vk;
static VkPhysicalDeviceMemoryProperties fake_mp;
static void vkGetPhysicalDeviceMemoryProperties(void *phys, VkPhysicalDeviceMemoryProperties *out) { (void)phys; *out = fake_mp; }
#define LOG(...) printf(__VA_ARGS__)
static void *gmem_buf;
static int made_type = -1;  // the memory type exec.c would put the block in
static bool one_import_fits;
static bool whole_import_fits(bool budget_ext, bool *probe) { (void)budget_ext; (void)probe; return one_import_fits; }
static bool whole_import_probe_oom(void) { return false; }
'''

# <device name> <video heap MB> <system heap MB> <cached type> <host import> <buffer address> <stores> <dma-buf> <placed>
MAIN = r'''
int main(int argc, char **argv) {
    if (argc != 10) return 2;
    int flag[10];
    for (int i = 2; i < 10; i++) flag[i] = atoi(argv[i]);
    snprintf(g_vk.props.deviceName, sizeof g_vk.props.deviceName, "%s", argv[1]);
    g_vk.props.limits.maxStorageBufferRange = 0xFFFFFFFFu;
    g_vk.phys = g_vk.dev = &fake_mp;
    fake_mp.memoryHeaps[0].size = (uint64_t)flag[2] << 20;
    fake_mp.memoryHeaps[1].size = (uint64_t)flag[3] << 20;
    one_import_fits = fake_mp.memoryHeaps[1].size >= HEAP_MAX + (256ull << 20);
    // as RADV lists them: video memory, system memory, the visible part of video memory, cached system memory
    const uint32_t shared = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    fake_mp.memoryTypeCount = flag[4] ? 4 : 3;
    fake_mp.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    fake_mp.memoryTypes[1].propertyFlags = shared, fake_mp.memoryTypes[1].heapIndex = 1;
    fake_mp.memoryTypes[2].propertyFlags = shared | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    fake_mp.memoryTypes[3].propertyFlags = shared | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, fake_mp.memoryTypes[3].heapIndex = 1;
    g_vk.host_import = flag[5];
    g_vk.ssbo_chunks = flag[7];
    g_vk.dmabuf = flag[8];
    g_vk.map_placed = flag[9];
    struct { struct { bool fragmentStoresAndAtomics, vertexPipelineStoresAndAtomics, robustBufferAccess; } features; } have =
        {{flag[7], flag[7], flag[7]}};
    struct { bool bufferDeviceAddress; } have12 = {flag[6]};
    bool budget = true;
    (void)have;
WIRING
    bool block = guest_heap_dmabuf();
    bool chunks = gmem_lazy();
    printf("RESULT %d %d %d\n", block, chunks, block ? made_type : -1);
    return 0;
}
'''

failures = []
count = 0


def check(what, got, want):
    global count
    count += 1
    if got != want:
        failures.append(f'{what}\n      got:  {got!r}\n      want: {want!r}')


def cut(source, start, end, what):
    a = source.find(start)
    b = source.find(end, a + len(start)) if a >= 0 else -1
    if b < 0:
        sys.exit(f'FAIL  {what} not found: the test cuts it out of the source')
    return source[a:b]


def function(source, head):
    return cut(source, head, '\n}\n', head) + '\n}\n'


def harness():
    device = (VULKAN / 'device.c').read_text(encoding='utf-8')
    execute = (VULKAN / 'exec.c').read_text(encoding='utf-8')
    heap_max = re.search(r'#define HEAP_MAX\s+(0x[0-9A-Fa-f]+)ull', (ROOT / 'runtime/rt.h').read_text(encoding='utf-8'))[1]
    code = f'#define HEAP_MAX {heap_max}ull\n' + FAKE
    if (VULKAN / 'heap_choice.h').is_file():
        code += '#include "nvn/vulkan/heap_choice.h"\n'
    if 'static void heap_block_choose(' in device:
        code += function(device, 'static void heap_block_choose(')
    code += function(device, 'static bool lazy_heap_predicted(')
    code += cut(execute, 'static bool guest_heap_dmabuf(void) {', '    VkExternalMemoryBufferCreateInfo eb',
                'guest_heap_dmabuf') + '    made_type = type;\n    return true;\n}\n'
    code += function(execute, 'static bool gmem_lazy(void) {')
    wiring = cut(device, '    bool probe;\n', '    g_vk.bda = ', "create_device's choice")
    last = device[device.index('    g_vk.bda = '):]
    code += MAIN.replace('WIRING\n', wiring + last[:last.index('\n') + 1])
    # the Linux build's side of the platform conditions, whatever builds this
    return code.replace('#ifdef __linux__', '#if 1').replace('#ifdef _WIN32', '#if 0')


def build(tmp, env):
    compiler = os.environ.get('CC') or (shutil.which('clang') and 'clang') or (MSYS / 'clang.exe').as_posix()
    source = tmp / 'heap.c'
    source.write_text(harness(), encoding='utf-8')
    exe = tmp / ('heap' + ('.exe' if WINDOWS else ''))
    built = subprocess.run(shlex.split(compiler) + ['-std=gnu11', '-O1', '-Wall', '-Wno-unused-function',
                           '-Wno-unused-variable', '-Wno-unused-but-set-variable', '-I', str(ROOT / 'runtime'),
                           str(source), '-o', str(exe)], env=env, capture_output=True, encoding='utf-8', errors='replace')
    if built.returncode:
        sys.exit(f'FAIL  the harness does not build:\n{built.stderr[-4000:]}')
    return exe


RADV = 'AMD Radeon RX 550 (RADV POLARIS12)'
OTHER = 'NVIDIA GeForce RTX 3060'
NEED = 'guest heap 3328 MB + margin 2048 MB = 5376 MB'
BLOCK, CHUNKS, ONE_IMPORT = (True, False), (False, True), (False, False)


def case(exe, base, what, want, why, system=3901, video=3840, name=RADV, cached=1, host=1, address=1, stores=1,
         dmabuf=1, placed=1, **env):
    environment = dict(base, **{'LARECOMP_VK_' + k: v for k, v in env.items()})
    args = [name, video, system, cached, host, address, stores, dmabuf, placed]
    r = subprocess.run([str(exe)] + [str(a) for a in args], env=environment, capture_output=True, encoding='utf-8',
                       errors='replace', timeout=30)
    result = re.search(r'^RESULT (\d) (\d) (-?\d+)$', r.stdout, re.M)
    if r.returncode or not result:
        check(f'{what}: the harness runs', (r.returncode, r.stdout, r.stderr), None)
        return
    got = (result[1] == '1', result[2] == '1')
    check(f'{what}: (block, chunks)', got, want)
    if want == BLOCK:
        check(f'{what}: the cached system memory type', int(result[3]), 3)
    lines = [line for line in r.stdout.splitlines() if line.startswith('[vk] heap as driver memory')]
    check(f'{what}: the choice is logged, once', len(lines), 1)
    line = lines[0] if lines else ''
    seen = system if cached else 0
    for part in ('memory: on (' if want == BLOCK else 'memory: off (', why, f'system memory heap {seen} MB', NEED):
        check(f'{what}: the log says "{part}" ({line})', part in line, True)


def main():
    env = {k: v for k, v in os.environ.items() if not k.startswith('LARECOMP_')}
    if WINDOWS and MSYS.is_dir():
        env['PATH'] = os.environ.get('PATH', '') + os.pathsep + str(MSYS)
    for locale in ('LANG', 'LC_CTYPE', 'LC_ALL'):  # (MSYS2's ld can't open accented paths under a UTF-8 locale)
        env.pop(locale, None)
    (ROOT / 'build').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='heap-choice-', dir=ROOT / 'build') as directory:
        tmp = Path(directory)
        env['TMP'] = env['TEMP'] = env['TMPDIR'] = str(tmp)
        exe = build(tmp, env)

        def run(what, want, why, **machine):
            case(exe, env, what, want, why, **machine)

        small = "can't hold it and the margin"
        # by default, integrated or not: chunks where the system memory heap can't hold the block and the ring
        run('680M, 13.3 GB of RAM (issue #37)', CHUNKS, small, system=2955, video=5911)
        run('Steam Deck', CHUNKS, small, system=3072)
        run('ROG Ally', CHUNKS, small, system=3305)
        run('RX 550 4 GB, 8 GB of RAM (issue #37)', CHUNKS, small, system=3901)
        run('1 MB short', CHUNKS, small, system=5375)
        # ... and the block as before with room to spare
        run('just enough', BLOCK, 'holds it and the margin', system=5376)
        run('own graphics card, 16 GB of RAM', BLOCK, 'holds it and the margin', system=7987, video=12288)

        # the variables: =1 forces the block, =0 chunks
        run('=1, small heap', BLOCK, 'HEAP_DMABUF=1', system=2955, HEAP_DMABUF='1')
        run('=1 and GMEM_LAZY=1', BLOCK, 'HEAP_DMABUF=1', system=7987, HEAP_DMABUF='1', GMEM_LAZY='1')
        run('=0, big heap', CHUNKS, 'HEAP_DMABUF=0', system=7987, HEAP_DMABUF='0')
        run("=0 and GMEM_LAZY=1 (the player's two)", CHUNKS, 'HEAP_DMABUF=0', HEAP_DMABUF='0', GMEM_LAZY='1')
        run('GMEM_LAZY=1 alone: no block under the chunks', CHUNKS, 'GMEM_LAZY=1', system=7987, GMEM_LAZY='1')
        run('GMEM_LAZY=0: never chunks', BLOCK, "chunks can't be used", GMEM_LAZY='0')
        run('=0 and GMEM_LAZY=0: one import', ONE_IMPORT, 'HEAP_DMABUF=0', HEAP_DMABUF='0', GMEM_LAZY='0')
        run('NO_GMEM', ONE_IMPORT, 'NO_GMEM', NO_GMEM='1')

        # a machine that can't do chunks stays as before: the block, however small the heap
        for what, lacks in (('no host memory import', {'host': 0}), ('no buffer device address', {'address': 0}),
                            ('no stores from shaders', {'stores': 0}), ('GMEM_CHUNK_MB=0', {'GMEM_CHUNK_MB': '0'})):
            run(what, BLOCK, "chunks can't be used", **lacks)

        # no way to make the block: chunks, however big the heap
        run('no dma-buf, no placed map', CHUNKS, 'no placed map or dma-buf', system=7987, dmabuf=0, placed=0)
        run('placed map only, turned off', CHUNKS, 'no placed map or dma-buf', system=7987, dmabuf=0, HEAP_PLACED='0')
        run('no cached system memory type', CHUNKS, 'no cached system memory type', system=7987, cached=0)

        # other drivers: no block unless asked for
        run('not RADV', ONE_IMPORT, 'only with RADV', system=16000, name=OTHER)
        run('not RADV, =1', BLOCK, 'HEAP_DMABUF=1', system=16000, name=OTHER, HEAP_DMABUF='1')

    for f in failures:
        sys.stdout.buffer.write(('FAIL  ' + f + '\n').encode('utf-8'))
    if failures:
        print(f'{len(failures)} failures of {count} checks')
        return 1
    print(f'PASS: {count} checks (the guest heap: the block or chunks, device.c and exec.c alike)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
