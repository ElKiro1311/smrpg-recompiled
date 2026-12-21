// (SMRPG) Stereoscopic 3D on LeiaSR displays (Acer SpatialLabs, Samsung Odyssey 3D, Dimenco / Leia "Simulated
// Reality" panels): Menu > Video > Display > "3D" > "LeiaSR display". See runtime/nvn/stereo.h for the 3D itself.
//
// Such a display shows each eye its own picture without glasses: a lens sheet over the panel sends alternate
// subpixels to the left and to the right eye, and a camera on the display follows the viewer's eyes. Which subpixel
// goes to which eye depends on where the eyes are and on where on the panel the picture is, so the two pictures are
// interleaved ("woven") for every frame by the display's own runtime, the SR Platform that its software installs
// (LeiaSR, Acer SpatialLabs or Samsung Odyssey 3D Hub). None of it is in this repository or in the releases: its DLLs
// are loaded from that installation, and without it (or without such a display) the mode falls back to side by side.
//
// The runtime weaves with Direct3D or OpenGL, not Vulkan, so the frame makes a detour:
//   1. Vulkan draws both eyes side by side, at full size each, into an image A (2w x h) that is a Direct3D 11 texture
//      shared with Vulkan (VK_KHR_external_memory_win32);
//   2. that work is submitted; a Direct3D 11 device on the same GPU runs the runtime's weaver from A into a second
//      shared texture B (w x h);
//   3. Vulkan copies B into the window, pixel for pixel (the weave is per subpixel: no scaling, no filtering, no HDR
//      encoding after it), and presents as always.
// The two APIs take turns through a Direct3D fence shared with Vulkan as a timeline semaphore (leia_fence): Vulkan's
// submission signals a value, Direct3D's queue waits for it, weaves and signals the next, which Vulkan's copy waits
// for - all on the GPU. Where the driver can't share the fence, the CPU waits instead: for Vulkan's work before the
// weave and for Direct3D's after it, two stalls a frame in which the GPU had nothing queued (measured with
// LARECOMP_LEIA_TEST=1 on an RTX 5090: ~0.85 ms of the render thread's frame).
// The weaver is told the window, so it knows where on the panel those pixels land.
//
// The runtime's interface is C++ (MSVC): classes exported by name from SimulatedRealityCore.dll and
// SimulatedRealityDirectX.dll. Their public classes hold one pointer to the implementation, and the functions used
// here are plain exported member functions (not virtual): called as C functions with the object first, as the x64
// calling convention has it. The objects are created by the DLLs' own functions (SRContext::create) or, for the
// weaver, constructed by its exported constructor in memory of ours. Checked against SR Platform 1.34.10; a runtime
// without one of the names is reported as not usable. The runtime reports errors by throwing C++ exceptions, which
// this C code can't catch as such: sr_guard runs a call with a net under it and turns an exception nobody handled
// into "false".
//
// Tested on a Samsung Odyssey 3D (G90XF, 3840x2160, SR Platform 1.34.10), borderless at its resolution: the weaver
// is made in a frame or two, made again when the window changes size, and the window's image comes out interleaved
// per subpixel along the lens's slant, with what is at the screen's depth (the interface) left whole; with nobody in
// front of the display's camera the runtime gives a plain picture. Checked from captures of the window: which eye
// gets which picture has to be seen on the display ("Swap eyes" exchanges them).
#include "vk_leia.h"

#ifdef _WIN32
#define COBJMACROS
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <shlobj.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <vulkan/vulkan_win32.h>

#include <stdalign.h>
#include <stdarg.h>
#include <stdio.h>

#include "vk.h"
#include "record.h"
#include "../../platform.h"
#include "../../rt.h"
#include "../../ui/tr.h"

#define LEIA_WEAVER_CANARY 0x4c45494157565221ull  // ("LEIAWVR!" in the weaver_mem block's last 8 bytes)

static struct {
    // 0 not tried yet, 1 ready, 2 starting (the worker thread is making the weaver), -1 failed (status says why): not
    // tried again until the mode is chosen again
    int state;
    char status[200], status_ui[200];  // (English, for the log; in the interface's language, for the menu)
    HMODULE core, dx;
    // the runtime's functions (see the header comment)
    void *(*ctx_create)(int mode);
    void (*ctx_initialize)(void *ctx);
    void (*ctx_delete)(void *ctx);
    void *(*weaver_ctor)(void *self, void *ctx, ID3D11Device *dev, ID3D11DeviceContext *dc, unsigned w, unsigned h, HWND hwnd);
    void (*weaver_dtor)(void *self);
    void (*weaver_set_input)(void *self, ID3D11ShaderResourceView *srv);
    void (*weaver_weave)(void *self, unsigned w, unsigned h);
    void (*weaver_set_latency)(void *self, unsigned long long frames);
    void *ctx;
    void *weaver;        // (the object: weaver_mem)
    // The weaver object lives in memory of ours (its constructor is exported, its size is not): 4096 bytes aligned
    // to 16, with a canary in the last 8 (LEIA_WEAVER_CANARY). If a runtime's weaver is bigger and overwrites the
    // canary, construction is refused and LeiaSR stays off (call_weaver_create): the bytes after this block are
    // ours, and a bigger object would corrupt them silently.
    alignas(16) uint64_t weaver_mem[512];
    volatile bool weaver_overflow;
    // Direct3D 11, on the GPU Vulkan uses
    ID3D11Device *dev;
    ID3D11DeviceContext *dc;
    ID3D11Query *done;
    // the fence the weave waits on and signals (leia_fence); NULL: the CPU waits instead
    ID3D11DeviceContext4 *dc4;
    ID3D11Fence *fence;
    VkSemaphore sem;     // ... the same fence for Vulkan
    uint64_t fval;       // the last fence value spent (given out by vk_leia_fence_value, or signalled by the weave)
    uint64_t pending;    // the value given out for the frame whose weave is next (== fval when it was given)
    uint64_t woven;      // the value the last weave signalled (vk_leia_woven_value)
    ID3D11Texture2D *ta, *tb;
    ID3D11ShaderResourceView *sa;
    ID3D11RenderTargetView *rb;
    HANDLE ha, hb;
    // ... and the same two textures as Vulkan images
    VkImage ia, ib;
    VkDeviceMemory ma, mb;
    VkImageView va, vb;
    uint32_t w, h;
    VkFormat fmt;
    HWND hwnd;
} L;

// (tests) LARECOMP_LEIA_TEST=1: everything but the display's runtime - the shared images, the wait, Direct3D and the
// way back - with a stand-in for the weaver: the left half of the window from the left eye's picture and the right
// half from the right eye's. On a PC without a LeiaSR display this is what can be checked.
static bool leia_test(void) {
    static int v = -1;
    if (v < 0) v = getenv("LARECOMP_LEIA_TEST") && atoi(getenv("LARECOMP_LEIA_TEST")) != 0;
    return v > 0;
}

static void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(L.status, sizeof L.status, fmt, ap);
    va_end(ap);
    L.status_ui[0] = 0;
    L.state = -1;
    LOG("[leia] off: %s\n", L.status);
}

// (a rare reason whose text has a value in it: the English goes to the log, the translation to the menu)
static void fail_tr(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void fail_tr(const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    vsnprintf(L.status, sizeof L.status, fmt, ap);
    va_end(ap);
    vsnprintf(L.status_ui, sizeof L.status_ui, tr(fmt), ap2);
    va_end(ap2);
    L.state = -1;
    LOG("[leia] off: %s\n", L.status);
}

// (a failure kept across vk_leia_idle by vk_leia_images: both texts travel, so the menu keeps the translation
// fail() would have cleared)
static void fail_both(const char *en, const char *ui) {
    snprintf(L.status, sizeof L.status, "%s", en);
    snprintf(L.status_ui, sizeof L.status_ui, "%s", ui);
    L.state = -1;
    LOG("[leia] off: %s\n", L.status);
}

// ---- the net under the runtime's calls
// An exception nobody handled reaches the process's unhandled-exception filter; ours, in place while a guarded call
// runs, jumps back to the guard on the thread that armed it (other threads' crashes go on to the usual filter). The
// call's stack is abandoned as it is: after a false the runtime is not called again.
static __thread void *sr_jb[5];
static __thread volatile bool sr_armed;
static volatile DWORD sr_code;
static LPTOP_LEVEL_EXCEPTION_FILTER sr_prev;
static LONG WINAPI sr_filter(EXCEPTION_POINTERS *ep) {
    if (sr_armed) {
        sr_armed = false;
        sr_code = ep->ExceptionRecord->ExceptionCode;
        __builtin_longjmp(sr_jb, 1);
    }
    return sr_prev ? sr_prev(ep) : EXCEPTION_CONTINUE_SEARCH;
}
typedef void (*SrCall)(void *arg);
static __attribute__((noinline)) bool sr_guard(SrCall fn, void *arg) {
    volatile bool ok = true;
    static LONG installed;  // (once, for good: the render thread and the worker both guard calls)
    if (!InterlockedExchange(&installed, 1)) sr_prev = SetUnhandledExceptionFilter(sr_filter);
    if (__builtin_setjmp(sr_jb) == 0) {
        sr_armed = true;
        fn(arg);
        sr_armed = false;
    } else {
        ok = false;
    }
    return ok;
}

// ---- the runtime
// Where its DLLs are, and only there: these DLLs come from another company and run with the game's privileges, so a
// name-only load (the game folder, the PATH) must never be how they are found. The folders its installers use,
// under the Program Files folder Windows itself reports (SHGetKnownFolderPath, never an environment variable a
// stray program could bend), with the full path spelled out; for tests, LARECOMP_LEIA_DIR, but only when it is an
// absolute path. What the DLLs load in turn comes from their own folder (LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR) or the
// system folders (LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) - not from the folder the game happens to run in.
static bool path_absolute(const char *p) {
    if (!p || !*p) return false;
    if (p[0] == '\\' && p[1] == '\\') return true;  // (UNC)
    if (p[0] == '\\' || p[0] == '/') return true;   // (rooted on the current drive)
    return (p[0] >= 'A' && p[0] <= 'Z' || p[0] >= 'a' && p[0] <= 'z') && p[1] == ':' && (p[2] == '\\' || p[2] == '/');
}
static bool sr_path(const char *name, char *path, size_t cap) {
    const char *env_dir = getenv("LARECOMP_LEIA_DIR");
    if (env_dir && path_absolute(env_dir)) {
        snprintf(path, cap, "%s\\%s", env_dir, name);
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return true;
    }
    PWSTR pf = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, NULL, &pf)) || !pf) return false;
    char base[MAX_PATH];
    int n = WideCharToMultiByte(CP_ACP, 0, pf, -1, base, sizeof base, NULL, NULL);
    CoTaskMemFree(pf);
    if (!n) return false;
    static const char *const sub[] = {"LeiaSR\\Platform\\bin", "Acer\\SpatialLabs\\Platform\\bin",
                                      "Simulated Reality\\bin", "Dimenco\\Simulated Reality\\bin"};
    for (size_t i = 0; i < sizeof sub / sizeof *sub; i++) {
        snprintf(path, cap, "%s\\%s\\%s", base, sub[i], name);
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return true;
    }
    return false;
}
static HMODULE load_sr(const char *name) {
    char path[MAX_PATH];
    if (!sr_path(name, path, sizeof path)) return NULL;
    // (its own folder first for what it loads in turn: the runtime's other DLLs and its C++ runtime)
    HMODULE m = LoadLibraryExA(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!m) LOG("[leia] %s could not be loaded (%08lx)\n", path, (unsigned long)GetLastError());
    else LOG("[leia] %s\n", path);
    return m;
}

bool vk_leia_installed(void) {
    static int found = -1;
    if (found < 0) {
        char path[MAX_PATH];
        found = sr_path("SimulatedRealityDirectX.dll", path, sizeof path);
    }
    return found > 0;
}

const char *vk_leia_status(void) {
    if (L.state == 2) return "waiting for the display to answer (is a LeiaSR display connected?)";
    if (L.state > 0) return "";
    if (L.state < 0) return L.status_ui[0] ? L.status_ui : L.status;
    // (not installed comes first: whoever has no such display must not be told to restart, which would not help.
    // Then device.c's extensions: they were asked for only when LeiaSR was the mode at startup, so chosen now
    // this run cannot share images with Direct3D and the game must be restarted for the mode - side by side
    // until then. The test stand-in needs no runtime, so it reaches the restart reason.)
    if (!leia_test() && !vk_leia_installed()) return "the display's software (LeiaSR, Acer SpatialLabs or Samsung Odyssey 3D Hub) is not installed";
    if (!g_vk.d3d_wanted) return "restart the game to use the LeiaSR display: it was not the mode when the game started";
    if (!g_vk.d3d_share) return "the graphics driver can't share images with Direct3D (no VK_KHR_external_memory_win32)";
    return "";
}

#define SR_FN(lib, field, name) \
    do { \
        *(FARPROC *)&L.field = GetProcAddress(lib, name); \
        if (!L.field) { fail_tr("this version of the display's software lacks %s", #field); return false; } \
    } while (0)
static bool sr_load(void) {
    if (!L.core) L.core = load_sr("SimulatedRealityCore.dll");
    if (!L.dx) L.dx = load_sr("SimulatedRealityDirectX.dll");
    if (!L.core || !L.dx) {
        fail("the display's software (LeiaSR, Acer SpatialLabs or Samsung Odyssey 3D Hub) is not installed");
        return false;
    }
    SR_FN(L.core, ctx_create, "?create@SRContext@SR@@SAPEAV12@W4NetworkMode@12@@Z");
    SR_FN(L.core, ctx_initialize, "?initialize@SRContext@SR@@QEAAXXZ");
    SR_FN(L.core, ctx_delete, "?deleteSRContext@SRContext@SR@@SAXPEAV12@@Z");
    SR_FN(L.dx, weaver_ctor, "??0PredictingDX11Weaver@SR@@QEAA@AEAVSRContext@1@PEAUID3D11Device@@PEAUID3D11DeviceContext@@IIPEAUHWND__@@@Z");
    SR_FN(L.dx, weaver_dtor, "??1PredictingDX11Weaver@SR@@QEAA@XZ");
    SR_FN(L.dx, weaver_set_input, "?setInputFrameBuffer@DX11WeaverBase@SR@@QEAAXPEAUID3D11ShaderResourceView@@@Z");
    SR_FN(L.dx, weaver_weave, "?weave@DX11WeaverBase@SR@@QEAAXII@Z");
    SR_FN(L.dx, weaver_set_latency, "?setLatencyInFrames@PredictingDX11Weaver@SR@@QEAAX_K@Z");
    return true;
}

static void call_ctx_create(void *arg) {
    (void)arg;
    L.ctx = L.ctx_create(5);  // (SRContext's default network mode: what its default constructor passes)
}
static void call_weaver_create(void *arg) {
    (void)arg;
    memset(L.weaver_mem, 0, sizeof L.weaver_mem);
    *(uint64_t *)((char *)L.weaver_mem + sizeof L.weaver_mem - sizeof LEIA_WEAVER_CANARY) = LEIA_WEAVER_CANARY;
    // the picture it weaves from: both eyes side by side, 2w x h
    L.weaver_ctor(L.weaver_mem, L.ctx, L.dev, L.dc, L.w * 2, L.h, L.hwnd);
    if (*(uint64_t *)((char *)L.weaver_mem + sizeof L.weaver_mem - sizeof LEIA_WEAVER_CANARY) != LEIA_WEAVER_CANARY) {
        L.weaver_overflow = true;  // (the weaver outgrew the block: it is not used, and not destroyed either)
        return;
    }
    L.weaver = L.weaver_mem;
    L.weaver_set_input(L.weaver, L.sa);
    // (the frame is shown two frames after the eyes were measured: the detour through Direct3D and back)
    L.weaver_set_latency(L.weaver, 2);
    L.ctx_initialize(L.ctx);
}
// Making the weaver waits for the display: with the runtime installed and no LeiaSR display connected, its
// constructor asks the display's service for the display again and again, for as long as it takes. So it is made on a
// thread of its own while the game goes on side by side (vk_leia_images answers false until it is there), and a
// display connected later is picked up when it answers. work: 0 none, 1 running, 2 made, 3 failed.
static volatile LONG work;
static DWORD WINAPI worker_main(LPVOID arg) {
    (void)arg;
    bool ok = L.ctx || (sr_guard(call_ctx_create, NULL) && L.ctx);
    if (ok) ok = sr_guard(call_weaver_create, NULL) && !L.weaver_overflow;
    InterlockedExchange(&work, ok ? 2 : 3);
    return 0;
}

static void call_weave(void *arg) {
    (void)arg;
    L.weaver_weave(L.weaver, L.w, L.h);
}
static void call_weaver_destroy(void *arg) {
    (void)arg;
    L.weaver_dtor(L.weaver);
}
static void call_ctx_delete(void *arg) {
    (void)arg;
    L.ctx_delete(L.ctx);
}

// ---- Direct3D 11 on Vulkan's GPU
// (loaded when the mode is first used, like the display's runtime: the program itself does not depend on Direct3D)
static const GUID iid_factory1 = {0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}};
static const GUID iid_resource1 = {0x30961379, 0x4609, 0x4a41, {0x99, 0x8e, 0x54, 0xfe, 0x56, 0x7e, 0xe0, 0xc1}};
static HRESULT (WINAPI *p_CreateDXGIFactory1)(REFIID, void **);

// The fence shared by the two APIs (see the header comment). Needs Direct3D 11.4 (Windows 10 1703) and
// VK_KHR_external_semaphore_win32 taking a Direct3D 11 fence as a timeline semaphore. Without it: the CPU waits.
// LARECOMP_LEIA_CPU_WAIT=1: the CPU waits anyway (as before).
static const GUID iid_device5 = {0x8ffde202, 0xa0e7, 0x45df, {0x9e, 0x01, 0xe8, 0x37, 0x80, 0x1b, 0x5e, 0xa0}};
static const GUID iid_context4 = {0x917600da, 0xf58c, 0x4c33, {0x98, 0xd8, 0x3e, 0x15, 0xb3, 0x90, 0xfa, 0x24}};
static const GUID iid_fence = {0xaffde9d1, 0x1df7, 0x4bb7, {0x8a, 0x34, 0x0f, 0x46, 0x25, 0x1d, 0xab, 0x80}};
static void leia_fence(void) {
    const char *why = NULL;
    ID3D11Device5 *dev5 = NULL;
    HANDLE h = NULL;
    const char *e = getenv("LARECOMP_LEIA_CPU_WAIT");
    if (e && atoi(e)) why = "LARECOMP_LEIA_CPU_WAIT";
    else if (!g_vk.d3d_fence) why = "no VK_KHR_external_semaphore_win32";
    else if (FAILED(ID3D11Device_QueryInterface(L.dev, &iid_device5, (void **)&dev5))) why = "no Direct3D 11.4 device";
    else if (FAILED(ID3D11DeviceContext_QueryInterface(L.dc, &iid_context4, (void **)&L.dc4))) why = "no Direct3D 11.4 context";
    else if (FAILED(ID3D11Device5_CreateFence(dev5, 0, D3D11_FENCE_FLAG_SHARED, &iid_fence, (void **)&L.fence))) why = "no shared Direct3D fence";
    else if (FAILED(ID3D11Fence_CreateSharedHandle(L.fence, NULL, GENERIC_ALL, NULL, &h))) why = "the fence can't be shared";
    if (!why) {
        VkSemaphoreTypeCreateInfo tc = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
        VkPhysicalDeviceExternalSemaphoreInfo qi = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, .pNext = &tc,
                                                    .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D11_FENCE_BIT};
        VkExternalSemaphoreProperties ep = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        vkGetPhysicalDeviceExternalSemaphoreProperties(g_vk.phys, &qi, &ep);
        PFN_vkImportSemaphoreWin32HandleKHR imp =
            (PFN_vkImportSemaphoreWin32HandleKHR)vkGetDeviceProcAddr(g_vk.dev, "vkImportSemaphoreWin32HandleKHR");
        VkSemaphoreCreateInfo sc = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &tc};
        VkImportSemaphoreWin32HandleInfoKHR ii = {.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR,
                                                  .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D11_FENCE_BIT, .handle = h};
        if (!(ep.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT) || !imp) why = "the driver can't import a Direct3D fence";
        else if (vkCreateSemaphore(g_vk.dev, &sc, NULL, &L.sem) != VK_SUCCESS) why = "no timeline semaphore", L.sem = VK_NULL_HANDLE;
        else if ((ii.semaphore = L.sem, imp(g_vk.dev, &ii)) != VK_SUCCESS) why = "the driver did not take the Direct3D fence";
    }
    if (h) CloseHandle(h);  // (Vulkan keeps its own reference)
    if (dev5) ID3D11Device5_Release(dev5);
    if (why) {
        if (L.sem) { vkDestroySemaphore(g_vk.dev, L.sem, NULL); L.sem = VK_NULL_HANDLE; }
        if (L.fence) { ID3D11Fence_Release(L.fence); L.fence = NULL; }
        if (L.dc4) { ID3D11DeviceContext4_Release(L.dc4); L.dc4 = NULL; }
        LOG("[leia] the CPU waits between Vulkan and Direct3D: %s\n", why);
        return;
    }
    L.fval = 0;
    L.pending = 0;
    L.woven = 0;
    LOG("[leia] Vulkan and Direct3D take turns through a shared fence (no CPU waits)\n");
}

// (device.c leia_present) The value the frame's Vulkan work is to signal for the weave; false: the CPU waits instead.
// The value is spent when it is given out (++L.fval here, not at the end of vk_leia_weave): a weave that fails
// halfway must never hand the same value out again next frame - signalling a timeline value twice is forbidden
// (VUID-VkSubmitInfo2-semaphore-03882), and only the spent counter keeps the values increasing whatever happens.
bool vk_leia_fence_value(VkSemaphore *sem, uint64_t *value) {
    if (!L.sem || L.state != 1) return false;
    *sem = L.sem;
    *value = ++L.fval;
    L.pending = L.fval;
    return true;
}
uint64_t vk_leia_woven_value(void) { return L.sem ? L.woven : 0; }  // (after vk_leia_weave: what the copy waits for)
static HRESULT (WINAPI *p_D3D11CreateDevice)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT,
                                             ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
static bool d3d_create(void) {
    if (!p_D3D11CreateDevice) {
        // (only System32: a dxgi.dll / d3d11.dll left in the game's folder must never be the one loaded)
        HMODULE dxgi = LoadLibraryExA("dxgi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32),
                d3d = LoadLibraryExA("d3d11.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (dxgi) *(FARPROC *)&p_CreateDXGIFactory1 = GetProcAddress(dxgi, "CreateDXGIFactory1");
        if (d3d) *(FARPROC *)&p_D3D11CreateDevice = GetProcAddress(d3d, "D3D11CreateDevice");
        if (!p_CreateDXGIFactory1 || !p_D3D11CreateDevice) { p_D3D11CreateDevice = NULL; fail("Direct3D 11 is not available"); return false; }
    }
    VkPhysicalDeviceIDProperties idp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &idp};
    vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
    IDXGIFactory1 *fac = NULL;
    if (FAILED(p_CreateDXGIFactory1(&iid_factory1, (void **)&fac))) { fail("Direct3D is not available (no DXGI)"); return false; }
    IDXGIAdapter1 *ad = NULL, *pick = NULL;
    for (UINT i = 0; !pick && IDXGIFactory1_EnumAdapters1(fac, i, &ad) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(ad, &d)) && idp.deviceLUIDValid && !memcmp(&d.AdapterLuid, idp.deviceLUID, sizeof d.AdapterLuid))
            pick = ad;
        else
            IDXGIAdapter1_Release(ad);
    }
    IDXGIFactory1_Release(fac);
    if (!pick) { fail_tr("the graphics card Vulkan uses was not found by Direct3D"); return false; }
    static const D3D_FEATURE_LEVEL lv[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = p_D3D11CreateDevice((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, lv, 2,
                                   D3D11_SDK_VERSION, &L.dev, NULL, &L.dc);
    if (hr == E_INVALIDARG)  // (Windows without the 11.1 level in its list)
        hr = p_D3D11CreateDevice((IDXGIAdapter *)pick, D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, lv + 1, 1,
                               D3D11_SDK_VERSION, &L.dev, NULL, &L.dc);
    IDXGIAdapter1_Release(pick);
    if (FAILED(hr)) { fail("a Direct3D 11 device could not be made (%08lx)", (unsigned long)hr); return false; }
    D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
    if (FAILED(ID3D11Device_CreateQuery(L.dev, &qd, &L.done))) L.done = NULL;
    leia_fence();
    return true;
}

// A Direct3D 11 texture (w x h, a render target that can be sampled) and the same memory as a Vulkan image
static bool shared_image(uint32_t w, uint32_t h, DXGI_FORMAT df, ID3D11Texture2D **tex, HANDLE *handle, VkImage *img, VkDeviceMemory *mem,
                         VkImageView *view) {
    D3D11_TEXTURE2D_DESC td = {.Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .Format = df, .SampleDesc = {1, 0},
                               .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                               .MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE};
    HRESULT hr = ID3D11Device_CreateTexture2D(L.dev, &td, NULL, tex);
    if (FAILED(hr)) { fail("a Direct3D texture of %ux%u could not be made (%08lx)", w, h, (unsigned long)hr); return false; }
    IDXGIResource1 *res = NULL;
    if (FAILED(ID3D11Texture2D_QueryInterface(*tex, &iid_resource1, (void **)&res)) ||
        FAILED(hr = IDXGIResource1_CreateSharedHandle(res, NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, handle))) {
        if (res) IDXGIResource1_Release(res);
        fail("the Direct3D texture can't be shared (%08lx)", (unsigned long)hr);
        return false;
    }
    IDXGIResource1_Release(res);
    const VkExternalMemoryHandleTypeFlagBits ht = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkExternalMemoryImageCreateInfo emi = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = ht};
    VkImageCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &emi, .imageType = VK_IMAGE_TYPE_2D, .format = L.fmt,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VkResult r = vkCreateImage(g_vk.dev, &ic, NULL, img);
    if (r != VK_SUCCESS) { fail_tr("the graphics driver did not take the shared image (%d)", r); return false; }
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(g_vk.dev, *img, &mr);
    PFN_vkGetMemoryWin32HandlePropertiesKHR props =
        (PFN_vkGetMemoryWin32HandlePropertiesKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetMemoryWin32HandlePropertiesKHR");
    VkMemoryWin32HandlePropertiesKHR hp = {.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    uint32_t types = mr.memoryTypeBits;
    if (props && props(g_vk.dev, ht, *handle, &hp) == VK_SUCCESS && (types & hp.memoryTypeBits)) types &= hp.memoryTypeBits;
    uint32_t ti = 0;
    while (ti < 32 && !(types & (1u << ti))) ti++;
    VkMemoryDedicatedAllocateInfo da = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = *img};
    VkImportMemoryWin32HandleInfoKHR ii = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, .pNext = &da,
                                           .handleType = ht, .handle = *handle};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ii, .allocationSize = mr.size,
                               .memoryTypeIndex = ti};
    if (ti >= 32 || (r = vkAllocateMemory(g_vk.dev, &ai, NULL, mem)) != VK_SUCCESS || (r = vkBindImageMemory(g_vk.dev, *img, *mem, 0)) != VK_SUCCESS) {
        fail_tr("the graphics driver did not take the shared image's memory (%d)", r);
        return false;
    }
    VkImageViewCreateInfo vc = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = *img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = L.fmt, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if ((r = vkCreateImageView(g_vk.dev, &vc, NULL, view)) != VK_SUCCESS) { fail("no view of the shared image (%d)", r); return false; }
    vk_image_init_layout(vk_cmd(), *img, VK_IMAGE_ASPECT_COLOR_BIT);
    return true;
}

// Vulkan's side of a shared image goes once the GPU is done with the submissions that may use it
static struct { VkImage img; VkImageView view; VkDeviceMemory mem; uint64_t seq; } grave[8];
static void grave_collect(bool all) {
    for (size_t i = 0; i < sizeof grave / sizeof *grave; i++) {
        if (!grave[i].img && !grave[i].view && !grave[i].mem) continue;
        if (!all && grave[i].seq > vk_completed_seq()) continue;
        if (all) vk_wait_seq(grave[i].seq);
        if (grave[i].view) vkDestroyImageView(g_vk.dev, grave[i].view, NULL);
        if (grave[i].img) vkDestroyImage(g_vk.dev, grave[i].img, NULL);
        if (grave[i].mem) vkFreeMemory(g_vk.dev, grave[i].mem, NULL);
        memset(&grave[i], 0, sizeof grave[i]);
    }
}
static void grave_add(VkImage img, VkImageView view, VkDeviceMemory mem) {
    if (!img && !view && !mem) return;
    grave_collect(false);
    size_t i = 0;
    while (i < sizeof grave / sizeof *grave && (grave[i].img || grave[i].view || grave[i].mem)) i++;
    if (i == sizeof grave / sizeof *grave) { grave_collect(true); i = 0; }
    grave[i].img = img, grave[i].view = view, grave[i].mem = mem, grave[i].seq = vk_pending_seq();
}

// The weaver and the two images go (a new size, the mode left, a failure).
static void images_free(void) {
    if (L.weaver) { sr_guard(call_weaver_destroy, NULL); L.weaver = NULL; }
    grave_add(L.ia, L.va, L.ma);
    grave_add(L.ib, L.vb, L.mb);
    L.va = L.vb = VK_NULL_HANDLE, L.ia = L.ib = VK_NULL_HANDLE, L.ma = L.mb = VK_NULL_HANDLE;
    if (L.sa) ID3D11ShaderResourceView_Release(L.sa);
    if (L.rb) ID3D11RenderTargetView_Release(L.rb);
    if (L.ta) ID3D11Texture2D_Release(L.ta);
    if (L.tb) ID3D11Texture2D_Release(L.tb);
    if (L.ha) CloseHandle(L.ha);
    if (L.hb) CloseHandle(L.hb);
    L.sa = NULL, L.rb = NULL, L.ta = L.tb = NULL, L.ha = L.hb = NULL;
    L.w = L.h = 0;
}

void vk_leia_idle(void) {
    if (work == 1) return;  // (the worker is still waiting for the display: what it uses stays until it answers)
    if (!L.ctx && !L.dev && L.state >= 0) { L.state = 0; return; }
    if (work == 3) L.weaver = NULL;  // (half made: not destroyed)
    work = 0;
    L.weaver_overflow = false;
    images_free();
    if (L.ctx) { sr_guard(call_ctx_delete, NULL); L.ctx = NULL; }
    if (L.done) { ID3D11Query_Release(L.done); L.done = NULL; }
    if (L.sem) {  // (the GPU's submissions may still wait for it or signal it)
        vk_wait_seq(vk_pending_seq());
        vkDestroySemaphore(g_vk.dev, L.sem, NULL);
        L.sem = VK_NULL_HANDLE;
    }
    if (L.fence) { ID3D11Fence_Release(L.fence); L.fence = NULL; }
    if (L.dc4) { ID3D11DeviceContext4_Release(L.dc4); L.dc4 = NULL; }
    if (L.dc) { ID3D11DeviceContext_Release(L.dc); L.dc = NULL; }
    if (L.dev) { ID3D11Device_Release(L.dev); L.dev = NULL; }
    if (L.state > 0) LOG("[leia] released\n");
    L.state = 0;  // (the mode chosen again: tried again)
}

bool vk_leia_same(uint32_t w, uint32_t h, VkFormat fmt, void *hwnd) {
    if (L.state == 2) return work == 1 || (work == 2 && L.w == w && L.h == h && L.fmt == fmt && L.hwnd == (HWND)hwnd);
    return L.state < 0 || (L.state == 1 && L.w == w && L.h == h && L.fmt == fmt && L.hwnd == (HWND)hwnd);
}

bool vk_leia_images(uint32_t w, uint32_t h, VkFormat fmt, void *hwnd, VkImage *a, VkImageView *av, VkImage *b, VkImageView *bv) {
    grave_collect(false);
    if (L.state < 0) return false;
    if (L.state == 2) {  // the worker's answer
        LONG ws = work;
        if (ws == 1) return false;
        work = 0;
        if (ws != 2) {
            DWORD code = sr_code;
            bool overflow = L.weaver_overflow;
            L.weaver = NULL;  // (half made: not destroyed)
            vk_leia_idle();
            if (overflow)
                fail("the display's weaver is bigger than the 4096 bytes reserved for it");
            else
                fail_tr("the display's weaver could not be made (exception %08lx: no LeiaSR display connected?)", (unsigned long)code);
            return false;
        }
        L.state = 1;
        L.status[0] = 0;
        L.status_ui[0] = 0;
        LOG("[leia] weaving %ux%u (two eyes of that size) for the display\n", L.w, L.h);
    }
    if (L.state == 1 && L.w == w && L.h == h && L.fmt == fmt && L.hwnd == (HWND)hwnd) {
        *a = L.ia, *av = L.va, *b = L.ib, *bv = L.vb;
        return true;
    }
    DXGI_FORMAT df = fmt == VK_FORMAT_B8G8R8A8_UNORM ? DXGI_FORMAT_B8G8R8A8_UNORM
                   : fmt == VK_FORMAT_R8G8B8A8_UNORM ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_UNKNOWN;
    // (the same order as vk_leia_status: not installed first, then the restart - and only then the driver)
    if (!leia_test() && !vk_leia_installed()) {
        fail("the display's software (LeiaSR, Acer SpatialLabs or Samsung Odyssey 3D Hub) is not installed");
        return false;
    }
    if (!g_vk.d3d_share) {
        fail(g_vk.d3d_wanted ? "the graphics driver can't share images with Direct3D (no VK_KHR_external_memory_win32)"
                             : "restart the game to use the LeiaSR display: it was not the mode when the game started");
        return false;
    }
    if (df == DXGI_FORMAT_UNKNOWN) { fail("the window's image format (%d) is not one the weaver takes", fmt); return false; }
    if (!L.dev) {
        if (!leia_test() && !sr_load()) return false;
        if (!d3d_create()) {
            char why[sizeof L.status], why_ui[sizeof L.status_ui];
            snprintf(why, sizeof why, "%s", L.status);
            snprintf(why_ui, sizeof why_ui, "%s", L.status_ui);
            vk_leia_idle();
            fail_both(why, why_ui);
            return false;
        }
    }
    images_free();
    L.w = w, L.h = h, L.fmt = fmt, L.hwnd = (HWND)hwnd;
    if (!shared_image(2 * w, h, df, &L.ta, &L.ha, &L.ia, &L.ma, &L.va) || !shared_image(w, h, df, &L.tb, &L.hb, &L.ib, &L.mb, &L.vb)) {
        char why[sizeof L.status], why_ui[sizeof L.status_ui];
        snprintf(why, sizeof why, "%s", L.status);
        snprintf(why_ui, sizeof why_ui, "%s", L.status_ui);
        vk_leia_idle();
        fail_both(why, why_ui);
        return false;
    }
    HRESULT hr;
    if (FAILED(hr = ID3D11Device_CreateShaderResourceView(L.dev, (ID3D11Resource *)L.ta, NULL, &L.sa)) ||
        FAILED(hr = ID3D11Device_CreateRenderTargetView(L.dev, (ID3D11Resource *)L.tb, NULL, &L.rb))) {
        vk_leia_idle();
        fail("no Direct3D views of the shared textures (%08lx)", (unsigned long)hr);
        return false;
    }
    if (leia_test()) {
        L.state = 1;
        L.status[0] = 0;
        L.status_ui[0] = 0;
        LOG("[leia] test: %ux%u through Direct3D without the display's weaver\n", w, h);
        *a = L.ia, *av = L.va, *b = L.ib, *bv = L.vb;
        return true;
    }
    // the weaver: on the worker (see worker_main), side by side until it is there
    L.weaver_overflow = false;
    work = 1;
    L.state = 2;
    HANDLE th = CreateThread(NULL, 0, worker_main, NULL, 0, NULL);
    if (!th) {
        work = 0;
        vk_leia_idle();
        fail("no thread for the display's weaver");
        return false;
    }
    CloseHandle(th);
    LOG("[leia] looking for the display (%ux%u)...\n", w, h);
    return false;
}

bool vk_leia_weave(void) {
    if (L.state != 1 || (!L.weaver && !leia_test())) return false;
    // (tests) LARECOMP_LEIA_FAIL_AT=<woven frame from 0>: fail that weave halfway - the frame goes out side by
    // side (device.c leia_present), the mode stays on, and the fence value already given out for it is spent, so
    // the next frame signals a fresh one (see vk_leia_fence_value)
    static long long fail_at = -2;
    static uint64_t weave_no;
    if (fail_at == -2) {
        const char *e = getenv("LARECOMP_LEIA_FAIL_AT");
        fail_at = e && *e ? atoll(e) : -1;
    }
    uint64_t no = weave_no++;
    if (fail_at >= 0 && no == (uint64_t)fail_at) {
        LOG("[leia] test: the weave failed at woven frame %llu (LARECOMP_LEIA_FAIL_AT)\n", (unsigned long long)no);
        return false;
    }
    D3D11_VIEWPORT vp = {0, 0, (FLOAT)L.w, (FLOAT)L.h, 0, 1};
    if (L.sem) ID3D11DeviceContext4_Wait(L.dc4, L.fence, L.pending);  // (Vulkan's frame in A: vk_leia_fence_value)
    if (leia_test()) {
        D3D11_BOX left = {0, 0, 0, L.w / 2, L.h, 1}, right = {L.w + L.w / 2, 0, 0, 2 * L.w, L.h, 1};
        ID3D11DeviceContext_CopySubresourceRegion(L.dc, (ID3D11Resource *)L.tb, 0, 0, 0, 0, (ID3D11Resource *)L.ta, 0, &left);
        ID3D11DeviceContext_CopySubresourceRegion(L.dc, (ID3D11Resource *)L.tb, 0, L.w / 2, 0, 0, (ID3D11Resource *)L.ta, 0, &right);
    } else {
        ID3D11DeviceContext_OMSetRenderTargets(L.dc, 1, &L.rb, NULL);
        ID3D11DeviceContext_RSSetViewports(L.dc, 1, &vp);
    }
    if (!leia_test() && !sr_guard(call_weave, NULL)) {
        DWORD code = sr_code;
        L.weaver = NULL;  // (its call was abandoned halfway: not touched again)
        vk_leia_idle();
        fail_tr("the display's weaver failed (exception %08lx)", (unsigned long)code);
        return false;
    }
    // Direct3D done with B before Vulkan reads it
    if (L.sem) {  // (on the GPU: Vulkan's copy waits for this value; it is spent now, like the pending one was)
        L.woven = L.pending + 1;
        L.fval = L.woven;
        ID3D11DeviceContext4_Signal(L.dc4, L.fence, L.woven);
        ID3D11DeviceContext_Flush(L.dc);
    } else if (L.done) {
        ID3D11DeviceContext_End(L.dc, (ID3D11Asynchronous *)L.done);
        ID3D11DeviceContext_Flush(L.dc);
        BOOL done = FALSE;
        uint64_t t0 = plat_now_ns();
        while (ID3D11DeviceContext_GetData(L.dc, (ID3D11Asynchronous *)L.done, &done, sizeof done, 0) != S_OK || !done) {
            if (plat_now_ns() - t0 > 200000000ull) break;  // (0.2 s: a frame is shown late rather than never)
            SwitchToThread();
        }
    } else {
        ID3D11DeviceContext_Flush(L.dc);
    }
    ID3D11RenderTargetView *none = NULL;
    ID3D11DeviceContext_OMSetRenderTargets(L.dc, 1, &none, NULL);
    return true;
}

#else  // not Windows: the display's runtime is Windows software

bool vk_leia_installed(void) { return false; }
const char *vk_leia_status(void) { return "only on Windows"; }
bool vk_leia_same(uint32_t w, uint32_t h, VkFormat fmt, void *hwnd) { (void)w; (void)h; (void)fmt; (void)hwnd; return true; }
void vk_leia_idle(void) {}
bool vk_leia_images(uint32_t w, uint32_t h, VkFormat fmt, void *hwnd, VkImage *a, VkImageView *av, VkImage *b, VkImageView *bv) {
    (void)w; (void)h; (void)fmt; (void)hwnd; (void)a; (void)av; (void)b; (void)bv;
    return false;
}
bool vk_leia_weave(void) { return false; }
bool vk_leia_fence_value(VkSemaphore *sem, uint64_t *value) { (void)sem; (void)value; return false; }
uint64_t vk_leia_woven_value(void) { return 0; }

#endif
