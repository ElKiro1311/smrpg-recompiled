"""On a PC without Vulkan 1.3 the setup says so before it touches anything, in English and Spanish.

Windows only, no window is opened. The installer is compiled here from tools/installer/installer.c into a scratch folder
under build/, next to a small fake Vulkan DLL that simulates each GPU/loader case through SMRPG_TEST_VULKAN_DLL.

usage: python tools/test_vk13_notice.py
"""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
MSYS = Path('C:/msys64/ucrt64/bin')
sys.stdout.reconfigure(encoding='utf-8', errors='replace')

MSG_GENERIC = {
    'en': 'SMRPG Recomp needs a graphics driver with Vulkan 1.3. Install the newest driver for your graphics card '
          '(NVIDIA, AMD or Intel) and try again.',
    'es': 'SMRPG Recomp necesita un controlador gráfico con Vulkan 1.3. Instala el controlador más reciente para tu '
          'tarjeta gráfica (NVIDIA, AMD o Intel) y vuelve a intentarlo.',
}
MSG_OLD_GPU = {
    'en': 'SMRPG Recomp needs Vulkan 1.3, but your AMD Radeon R9 200 Series only offers Vulkan 1.2. Install the '
          'newest driver for your card. If you already have it, this card can\'t run the game on Windows.',
    'es': 'SMRPG Recomp necesita Vulkan 1.3, pero tu AMD Radeon R9 200 Series solo ofrece Vulkan 1.2. Instala el '
          'controlador más reciente para tu tarjeta. Si ya lo tienes, esta tarjeta no puede ejecutar el juego en '
          'Windows.',
}
MSG_OLD_LOADER = {
    'en': 'SMRPG Recomp needs Vulkan 1.3, but vulkan-1.dll on your PC only offers Vulkan %s. Install the newest '
          'driver for your graphics card, or the newest Vulkan Runtime, and try again.',
    'es': 'SMRPG Recomp necesita Vulkan 1.3, pero vulkan-1.dll en tu PC solo ofrece Vulkan %s. Instala el controlador '
          'más reciente para tu tarjeta gráfica, o el Vulkan Runtime más reciente, y vuelve a intentarlo.',
}

FAKE_VK_C = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int mode(void) {
    char b[32] = "";
    GetEnvironmentVariableA("FAKE_VK_MODE", b, sizeof b);
    if (!strcmp(b, "oldgpu")) return 1;
    if (!strcmp(b, "oldloader")) return 2;
    if (!strcmp(b, "nodev")) return 3;
    if (!strcmp(b, "mixed")) return 4;
    if (!strcmp(b, "no_enum_ver")) return 5;
    if (!strcmp(b, "fail_create")) return 6;
    return 0; // ok (Vulkan 1.3 GPU + 1.3 loader)
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_enum_ver(uint32_t *ver) {
    if (!ver) return VK_ERROR_INITIALIZATION_FAILED;
    *ver = mode() == 2 ? VK_API_VERSION_1_2 : VK_API_VERSION_1_3;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_create_inst(const VkInstanceCreateInfo *ci,
                                                       const VkAllocationCallbacks *ac,
                                                       VkInstance *out) {
    (void)ci, (void)ac;
    if (mode() == 6) return VK_ERROR_INCOMPATIBLE_DRIVER;
    *out = (VkInstance)(uintptr_t)0x1234;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL fake_destroy_inst(VkInstance inst, const VkAllocationCallbacks *ac) {
    (void)inst, (void)ac;
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_enum_pd(VkInstance inst, uint32_t *count, VkPhysicalDevice *pds) {
    (void)inst;
    int m = mode();
    uint32_t n = m == 3 ? 0 : m == 4 ? 2 : 1;
    if (!pds) {
        *count = n;
        return VK_SUCCESS;
    }
    if (*count > n) *count = n;
    for (uint32_t i = 0; i < *count; i++) pds[i] = (VkPhysicalDevice)(uintptr_t)(0x100 + i);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL fake_get_props(VkPhysicalDevice pd, VkPhysicalDeviceProperties *props) {
    memset(props, 0, sizeof *props);
    int m = mode();
    uintptr_t idx = (uintptr_t)pd - 0x100;
    if (m == 1) {
        props->apiVersion = VK_API_VERSION_1_2;
        props->deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
        strcpy(props->deviceName, "AMD Radeon R9 200 Series");
    } else if (m == 4 && idx == 0) {
        props->apiVersion = VK_API_VERSION_1_2;
        props->deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        strcpy(props->deviceName, "Old Integrated GPU");
    } else {
        props->apiVersion = VK_API_VERSION_1_3;
        props->deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
        strcpy(props->deviceName, "Modern Discrete GPU");
    }
}

__declspec(dllexport) VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance inst, const char *name) {
    (void)inst;
    if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)fake_create_inst;
    if (!strcmp(name, "vkDestroyInstance")) return (PFN_vkVoidFunction)fake_destroy_inst;
    if (!strcmp(name, "vkEnumeratePhysicalDevices")) return (PFN_vkVoidFunction)fake_enum_pd;
    if (!strcmp(name, "vkGetPhysicalDeviceProperties")) return (PFN_vkVoidFunction)fake_get_props;
    if (!strcmp(name, "vkEnumerateInstanceVersion")) {
        if (mode() == 5) return NULL;
        return (PFN_vkVoidFunction)fake_enum_ver;
    }
    return NULL;
}
'''

failures = []


def check(what, ok, got=''):
    print(('ok    ' if ok else 'FAIL  ') + what)
    if not ok:
        failures.append(what)
        if got != '':
            print(f'      got: {got!r}')


def env_clean(**more):
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(('SMRPG_', 'LARECOMP_', 'LASRECOMP_', 'RECOMPLAUNCHER', 'FAKE_VK_'))}
    env['PATH'] = str(MSYS) + os.pathsep + env.get('PATH', '')
    env.update(more)
    return env


def run(argv, **more):
    start = time.monotonic()
    p = subprocess.run([str(a) for a in argv], env=env_clean(**more), stdin=subprocess.DEVNULL,
                       capture_output=True, timeout=60, creationflags=subprocess.CREATE_NO_WINDOW)
    p.seconds = time.monotonic() - start
    p.out = p.stdout.decode('utf-8', 'replace').replace('\r', '')
    p.err = p.stderr.decode('utf-8', 'replace').replace('\r', '')
    return p


def put(path, data=b'x'):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def snapshot(folder):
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


def pe_imports_vulkan(exe_path):
    """Return True if the PE imports vulkan-1.dll."""
    d = exe_path.read_bytes()
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    nsec, optsz = struct.unpack_from('<H', d, pe + 6)[0], struct.unpack_from('<H', d, pe + 20)[0]
    opt = pe + 24
    plus = struct.unpack_from('<H', d, opt)[0] == 0x20B
    nd = struct.unpack_from('<I', d, opt + (108 if plus else 92))[0]
    dd = opt + (112 if plus else 96)
    if nd <= 1:
        return False
    imp_rva = struct.unpack_from('<II', d, dd + 8)[0]
    if not imp_rva:
        return False
    secs = []
    s = opt + optsz
    for i in range(nsec):
        _, vsz, va, rsz, rptr = struct.unpack_from('<8sIIII', d, s + 40 * i)
        secs.append((va, max(vsz, rsz), rptr))

    def off(rva):
        for va, sz, rptr in secs:
            if va <= rva < va + sz:
                return rva - va + rptr
        return None

    o = off(imp_rva)
    while o is not None:
        ilt, _, _, name_rva, iat = struct.unpack_from('<IIIII', d, o)
        if not name_rva and not iat:
            break
        no = off(name_rva)
        if no is not None:
            name = d[no:d.index(b'\0', no)].decode('latin1')
            if name.lower() == 'vulkan-1.dll':
                return True
        o += 20
    return False


def compile_tools(work):
    clang = shutil.which('clang', path=str(MSYS)) or shutil.which('clang')
    if not clang:
        sys.exit('no clang (MSYS2 UCRT64)')
    env = env_clean(TMP=str(work), TEMP=str(work))
    inst = work / 'installer.exe'
    p = subprocess.run([clang, '-O2', '-Wall', '-Wno-unused-function', '-municode', '-mwindows',
                        '-DINSTALLER_VERSION="0.0.0-test"', str(ROOT / 'tools/installer/installer.c'), '-o', str(inst),
                        '-static', '-lzstd', '-lcomctl32', '-lcomdlg32', '-lole32', '-luuid', '-lshell32', '-luser32',
                        '-lgdi32'], env=env, capture_output=True, text=True, errors='replace')
    if p.returncode:
        sys.exit('the installer does not compile:\n' + p.stderr)

    fake_c = work / 'fake_vk.c'
    fake_c.write_text(FAKE_VK_C, encoding='utf-8')
    fake_dll = work / 'fake_vk.dll'
    p2 = subprocess.run([clang, '-O2', '-shared', str(fake_c), '-o', str(fake_dll)],
                        env=env, capture_output=True, text=True, errors='replace')
    if p2.returncode:
        sys.exit('fake_vk.dll does not compile:\n' + p2.stderr)
    return inst, fake_dll


def a_copy(folder):
    header = bytearray(0x100)
    header[:4] = b'NSO0'
    header[0x40:0x50] = bytes.fromhex('e968832cade2ad7cbd85b6c6dfe1d9c1')
    put(folder / 'exefs/main', bytes(header))
    put(folder / 'romfs/Data/file.bin')
    return folder


def main():
    if os.name != 'nt':
        sys.exit('Windows only')
    work = Path(tempfile.mkdtemp(prefix='vk13-', dir=ROOT / 'build'))
    try:
        inst, fake_dll = compile_tools(work)
        check('installer.exe does not import vulkan-1.dll', not pe_imports_vulkan(inst))
        copy = a_copy(work / 'copy')

        # Failing cases: never create destination folder, exact message in EN and ES.
        cases = [
            ('oldgpu', str(fake_dll), lambda lang: MSG_OLD_GPU[lang]),
            ('oldloader', str(fake_dll), lambda lang: MSG_OLD_LOADER[lang] % '1.2'),
            ('no_enum_ver', str(fake_dll), lambda lang: MSG_OLD_LOADER[lang] % '1.0'),
            ('nodev', str(fake_dll), lambda lang: MSG_GENERIC[lang]),
            ('fail_create', str(fake_dll), lambda lang: MSG_GENERIC[lang]),
            ('missing', 'missing', lambda lang: MSG_GENERIC[lang]),
        ]
        for mode, dll, msg_fn in cases:
            for lang in ('en', 'es'):
                never = work / f'never-{mode}-{lang}'
                p = run([inst, '--auto', '--hidden', '--no-shortcuts', '--progress',
                         f'--game={copy}', f'--dest={never}', '--lang', lang],
                        SMRPG_TEST_VULKAN_DLL=dll, FAKE_VK_MODE=mode)
                want = f'error: {msg_fn(lang)}\n'
                check(f'{mode} ({lang}): exit code 1', p.returncode == 1, p.returncode)
                check(f'{mode} ({lang}): exact message', p.out == want, p.out)
                check(f'{mode} ({lang}): dest folder not created', not never.exists())

        # Existing installation: untouched when Vulkan 1.3 is missing.
        existing = work / 'existing'
        a_copy(existing / 'extracted')
        put(existing / 'extracted/exefs/main.npdm')
        put(existing / 'save/save_0/SMR_Save_Ver0011000')
        before = snapshot(existing)
        p = run([inst, '--auto', '--hidden', '--no-shortcuts', '--in-place', '--progress',
                 f'--game={copy}', f'--dest={existing}', '--lang', 'en'],
                SMRPG_TEST_VULKAN_DLL=str(fake_dll), FAKE_VK_MODE='oldgpu')
        diff = differences(before, snapshot(existing))
        check('oldgpu over existing install: exit code 1', p.returncode == 1, p.returncode)
        check('oldgpu over existing install: untouched', not diff, diff)

        # Passing cases: mixed (iGPU 1.2 + dGPU 1.3) and ok (1.3 + 1.3) reach the copy check (main.npdm).
        for mode in ('ok', 'mixed'):
            dest = work / f'pass-{mode}'
            p = run([inst, '--auto', '--hidden', '--no-shortcuts', '--progress',
                     f'--game={copy}', f'--dest={dest}', '--lang', 'en'],
                    SMRPG_TEST_VULKAN_DLL=str(fake_dll), FAKE_VK_MODE=mode)
            check(f'{mode}: gets past Vulkan check to main.npdm',
                  p.returncode == 1 and 'main.npdm' in p.out, (p.returncode, p.out))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f'{len(failures)} failures' if failures else 'all passed')
    sys.exit(1 if failures else 0)


main()
