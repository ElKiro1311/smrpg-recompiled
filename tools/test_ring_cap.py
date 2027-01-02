"""Upload ring cap (issue #37): capped from simulated GPU memory heaps, waits for the GPU instead of growing.

Extracts the real ring cap helpers and vk_transient from runtime/nvn/vulkan/exec.c and builds them against a fake
Vulkan runtime (no game files, saves or GPU).
"""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
EXEC = ROOT / 'runtime/nvn/vulkan/exec.c'
WINDOWS = os.name == 'nt'
MSYS = Path('C:/msys64/ucrt64/bin')

FAKE = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MB (1ull << 20)
#define VK_MAX_MEMORY_HEAPS 16
#define VK_MAX_MEMORY_TYPES 32
#define VK_MEMORY_HEAP_DEVICE_LOCAL_BIT 1
#define VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT 2

typedef struct { uint64_t size; uint32_t flags; } VkMemoryHeap;
typedef struct { uint32_t propertyFlags; uint32_t heapIndex; } VkMemoryType;
typedef struct {
    uint32_t memoryHeapCount, memoryTypeCount;
    VkMemoryHeap memoryHeaps[VK_MAX_MEMORY_HEAPS];
    VkMemoryType memoryTypes[VK_MAX_MEMORY_TYPES];
} VkPhysicalDeviceMemoryProperties;

typedef void *VkBuffer;
typedef void *VmaAllocation;
typedef struct { VkBuffer buf; uint64_t off; uint8_t *ptr; } VkSpan;
typedef struct { void *vma; } FakeVk;

static FakeVk g_vk = {.vma = (void *)1};
static VkPhysicalDeviceMemoryProperties fake_mp;
static void vmaGetMemoryProperties(void *vma, const VkPhysicalDeviceMemoryProperties **out) {
    (void)vma;
    *out = &fake_mp;
}

static uint64_t fake_submit_seq, fake_completed_seq, fake_waits, fake_oom_after = ~0ull;
static uint64_t submit_seq;
static uint64_t stat_upload_bytes;
static const char *wait_why;
static bool eye_pinning;
static uint64_t vk_pending_seq(void) { return submit_seq + 1; }
static uint64_t vk_completed_seq(void) { return fake_completed_seq; }
static void vk_wait_seq(uint64_t seq) {
    fake_waits++;
    if (fake_completed_seq < seq) fake_completed_seq = seq;
}
static int eye_drops;
static void eye_share_drop(void) {
    eye_drops++;
    eye_pinning = false;
}
#define LOG(...) do {} while (0)
#define FATAL(...) do { fprintf(stderr, "FATAL: " __VA_ARGS__); exit(99); } while (0)
'''

NEW_CHUNK_FAKE = r'''
static int fake_new_chunks;
static int new_chunk(uint64_t size) {
    if ((uint64_t)nchunks >= fake_oom_after) return -1;
    chunks = realloc(chunks, (size_t)(nchunks + 1) * sizeof *chunks);
    Chunk *c = &chunks[nchunks];
    memset(c, 0, sizeof *c);
    c->buf = (VkBuffer)(uintptr_t)(nchunks + 1);
    c->ptr = calloc(1, 64);  // enough for non-null arithmetic; test does not memcpy payloads
    c->size = size;
    atomic_fetch_add(&ring_count, 1);
    atomic_fetch_add(&ring_bytes, size);
    fake_new_chunks++;
    return nchunks++;
}
'''

MAIN = r'''
static void reset_ring(uint64_t vram_mb, uint64_t sys_mb, const char *env_cap_mb) {
    for (int i = 0; i < nchunks; i++) free(chunks[i].ptr);
    free(chunks);
    chunks = NULL;
    nchunks = 0;
    active = -1;
    atomic_store(&ring_count, 0);
    atomic_store(&ring_bytes, 0);
    submit_seq = 0;
    fake_completed_seq = 0;
    fake_waits = 0;
    fake_new_chunks = 0;
    fake_oom_after = ~0ull;
    eye_pinning = false;
    eye_drops = 0;
    stat_upload_bytes = 0;
    wait_why = NULL;

    memset(&fake_mp, 0, sizeof fake_mp);
    fake_mp.memoryHeapCount = sys_mb ? 2 : 1;
    fake_mp.memoryHeaps[0].size = vram_mb * MB;
    fake_mp.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    fake_mp.memoryTypeCount = sys_mb ? 2 : 1;
    fake_mp.memoryTypes[0].propertyFlags = sys_mb ? 0 : VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    fake_mp.memoryTypes[0].heapIndex = 0;
    if (sys_mb) {
        fake_mp.memoryHeaps[1].size = sys_mb * MB;
        fake_mp.memoryHeaps[1].flags = 0;
        fake_mp.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        fake_mp.memoryTypes[1].heapIndex = 1;
    }

    // Override cached cap by simulating env and testing ring_calc_cap directly, plus a fresh exe per env case.
    (void)env_cap_mb;
}

static void assert_cap_table(void) {
    // RX 550 4 GB, 8 GB RAM (issue #37: previously grew to 22 chunks / 1408 MB)
    assert(ring_calc_cap(3840 * MB, 3901 * MB, NULL) == 448 * MB);
    assert(ring_calc_cap(4096 * MB, 3901 * MB, NULL) == 448 * MB);
    // 680M iGPU, 13.3 GB RAM (issue #37)
    assert(ring_calc_cap(5911 * MB, 2955 * MB, NULL) == 320 * MB);
    // Steam Deck (4 GB / 3 GB GTT)
    assert(ring_calc_cap(4096 * MB, 3072 * MB, NULL) == 384 * MB);
    // GTX 1060 6 GB, 8 GB RAM (issue #45)
    assert(ring_calc_cap(6144 * MB, 3950 * MB, NULL) == 448 * MB);
    // RTX 4060 8 GB, 16 GB RAM
    assert(ring_calc_cap(8192 * MB, 8000 * MB, NULL) == 960 * MB);
    // RTX 3080 Ti 12 GB / RX 9070 XT 16 GB / 32 GB: clamped to 1024 MB
    assert(ring_calc_cap(12288 * MB, 16384 * MB, NULL) == 1024 * MB);
    assert(ring_calc_cap(16384 * MB, 16384 * MB, NULL) == 1024 * MB);
    assert(ring_calc_cap(32768 * MB, 32768 * MB, NULL) == 1024 * MB);
    // Unified memory (no separate system heap)
    assert(ring_calc_cap(8192 * MB, 0, NULL) == 1024 * MB);
    assert(ring_calc_cap(4096 * MB, 0, NULL) == 512 * MB);
    // Tiny simulated GPU: floor at 256 MB
    assert(ring_calc_cap(1024 * MB, 1024 * MB, NULL) == 256 * MB);
    // Unknown heaps (0 MB): default 512 MB
    assert(ring_calc_cap(0, 0, NULL) == 512 * MB);
    // Env overrides
    assert(ring_calc_cap(4096 * MB, 3901 * MB, "0") == 0);
    assert(ring_calc_cap(4096 * MB, 3901 * MB, "320") == 320 * MB);
}

int main(int argc, char **argv) {
    assert_cap_table();
    const char *mode = argc > 1 ? argv[1] : "rx550";

    if (!strcmp(mode, "rx550")) {
        // Issue #37: RX 550 4 GB VRAM, 3901 MB system heap -> cap 448 MB (7 x 64 MB chunks).
        // Simulate 25 submissions each consuming a full 64 MB chunk while the GPU has not completed any yet.
        // Without a cap, this grows to 25 chunks (1600 MB). With the cap, it must stay at 7 chunks (448 MB)
        // and wait for the GPU instead of growing.
        reset_ring(3840, 3901, NULL);
        for (int s = 0; s < 25; s++) {
            vk_transient(64 * MB, 16);
            submit_seq++;  // submission handed to GPU (still in flight until waited)
        }
        assert(nchunks == 7);
        assert(atomic_load(&ring_bytes) == 448 * MB);
        assert(fake_new_chunks == 7);
        assert(fake_waits > 0);
        assert(stat_upload_bytes == 25 * 64 * MB);
        assert(wait_why && !strcmp(wait_why, "transient ring cap"));
        puts("PASS rx550");
        return 0;
    }

    if (!strcmp(mode, "single_sub_bypass")) {
        // Edge case: a single unsubmitted submission uses > cap (9 x 64 MB chunks before submit_seq advances).
        // Waiting cannot free chunks belonging to the pending submission, so it must not crash or deadlock.
        reset_ring(3840, 3901, NULL);
        for (int i = 0; i < 9; i++) {
            vk_transient(64 * MB, 16);
        }
        assert(nchunks == 9);
        assert(atomic_load(&ring_bytes) == 576 * MB);
        assert(fake_waits == 0);
        puts("PASS single_sub_bypass");
        return 0;
    }

    if (!strcmp(mode, "oversize")) {
        // Edge case: request larger than CHUNK_SIZE after reaching cap with in-flight 64 MB chunks.
        // Waiting cannot make a 64 MB chunk fit 80 MB, so it allocates an 80 MB chunk without wasting a wait.
        reset_ring(3840, 3901, NULL);
        for (int s = 0; s < 7; s++) {
            vk_transient(64 * MB, 16);
            submit_seq++;
        }
        assert(nchunks == 7);
        assert(fake_waits == 0);
        vk_transient(80 * MB, 16);
        assert(nchunks == 8);
        assert(chunks[7].size == 80 * MB);
        assert(fake_waits == 0);
        puts("PASS oversize");
        return 0;
    }

    if (!strcmp(mode, "oom_below_cap")) {
        // Edge case: driver OOM below the cap (after 3 chunks) still waits and reuses.
        reset_ring(3840, 3901, NULL);
        fake_oom_after = 3;
        for (int s = 0; s < 10; s++) {
            vk_transient(64 * MB, 16);
            submit_seq++;
        }
        assert(nchunks == 3);
        assert(fake_waits > 0);
        assert(wait_why && !strcmp(wait_why, "transient ring"));
        puts("PASS oom_below_cap");
        return 0;
    }

    if (!strcmp(mode, "pin_skip")) {
        // Edge case: a pinned chunk (stereoscopic 3D left eye) is not reused while in flight and skipped by wait check.
        reset_ring(3840, 3901, NULL);
        eye_pinning = true;
        vk_transient(64 * MB, 16);
        submit_seq++;
        eye_pinning = false;
        for (int s = 1; s < 7; s++) {
            vk_transient(64 * MB, 16);
            submit_seq++;
        }
        assert(chunks[0].pin);
        vk_transient(64 * MB, 16);
        assert(nchunks == 7);
        assert(fake_waits > 0);
        assert(eye_drops == 1);
        puts("PASS pin_skip");
        return 0;
    }

    if (!strcmp(mode, "oom_capped_pinned")) {
        // Edge case: ring at cap, every in-flight chunk is pinned (stereoscopic 3D), and new_chunk fails with OOM.
        // ring_has_inflight returns false because of pin, so the bypass calls new_chunk; when that fails without
        // having waited yet, it must still drop eye sharing, wait for submit_seq, and reuse ignoring pin.
        reset_ring(3840, 3901, NULL);
        fake_oom_after = 7;
        eye_pinning = true;
        for (int s = 0; s < 7; s++) {
            vk_transient(64 * MB, 16);
            submit_seq++;
        }
        assert(nchunks == 7);
        assert(fake_waits == 0);
        vk_transient(64 * MB, 16);
        assert(nchunks == 7);
        assert(fake_waits == 1);
        assert(eye_drops == 1);
        assert(wait_why && !strcmp(wait_why, "transient ring"));
        puts("PASS oom_capped_pinned");
        return 0;
    }

    if (!strcmp(mode, "env_off")) {
        // LARECOMP_VK_RING_CAP_MB=0 disables the cap.
        reset_ring(3840, 3901, "0");
        for (int s = 0; s < 12; s++) {
            vk_transient(64 * MB, 16);
            submit_seq++;
        }
        assert(nchunks == 12);
        assert(fake_waits == 0);
        puts("PASS env_off");
        return 0;
    }

    return 2;
}
'''


def cut(source, start, end, what):
    a = source.find(start)
    b = source.find(end, a + len(start)) if a >= 0 else -1
    if b < 0:
        sys.exit(f'FAIL  {what} not found: the test cuts it out of runtime/nvn/vulkan/exec.c')
    return source[a:b]


def harness():
    src = EXEC.read_text(encoding='utf-8')
    ring_defs = cut(src, '#define CHUNK_SIZE ', '\nstatic int new_chunk(', 'ring cap definitions')
    vk_trans = cut(src, 'VkSpan vk_transient(uint64_t size, uint64_t align) {', '\n// GPU -> CPU copies:', 'vk_transient')
    return FAKE + ring_defs + NEW_CHUNK_FAKE + vk_trans + MAIN


def main():
    env = {k: v for k, v in os.environ.items() if not k.startswith('LARECOMP_')}
    if WINDOWS and MSYS.is_dir():
        env['PATH'] = os.environ.get('PATH', '') + os.pathsep + str(MSYS)
    for locale in ('LANG', 'LC_CTYPE', 'LC_ALL'):
        env.pop(locale, None)
    (ROOT / 'build').mkdir(exist_ok=True)
    compiler = os.environ.get('CC') or (shutil.which('clang') and 'clang') or (MSYS / 'clang.exe').as_posix()
    with tempfile.TemporaryDirectory(prefix='ring-cap-', dir=ROOT / 'build') as directory:
        tmp = Path(directory)
        env['TMP'] = env['TEMP'] = env['TMPDIR'] = str(tmp)
        cfile = tmp / 'ring_cap.c'
        cfile.write_text(harness(), encoding='utf-8')
        exe = tmp / ('ring_cap' + ('.exe' if WINDOWS else ''))
        built = subprocess.run(
            shlex.split(compiler) + ['-std=gnu11', '-O1', '-Wall', '-Werror', '-Wno-unused-function',
                                     '-Wno-unused-variable', str(cfile), '-o', str(exe)],
            env=env, capture_output=True, encoding='utf-8', errors='replace',
        )
        if built.returncode:
            sys.exit(f'FAIL  harness failed to build:\n{built.stderr[-4000:]}')

        for mode in ('rx550', 'single_sub_bypass', 'oversize', 'oom_below_cap', 'pin_skip', 'oom_capped_pinned'):
            r = subprocess.run([str(exe), mode], env=env, capture_output=True, encoding='utf-8', timeout=15)
            if r.returncode:
                sys.exit(f'FAIL  {mode}: rc={r.returncode}\n{r.stdout}{r.stderr}')
            print(r.stdout.strip())

        off_env = dict(env, LARECOMP_VK_RING_CAP_MB='0')
        r = subprocess.run([str(exe), 'env_off'], env=off_env, capture_output=True, encoding='utf-8', timeout=15)
        if r.returncode:
            sys.exit(f'FAIL  env_off: rc={r.returncode}\n{r.stdout}{r.stderr}')
        print(r.stdout.strip())

    print('PASS: upload ring cap (simulated GPU memory, waits instead of growing, edge cases)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
