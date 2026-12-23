// (SMRPG) NVIDIA Streamline 2.14 (its signed DLLs next to the executable; the API headers, MIT, in
// third_party/nvidia-streamline) on NVIDIA GPUs: DLSS as anti-aliasing, DLSS Frame Generation and Reflex. Players on
// RTX cards asked for it: there AMD's frame generation is 3.1, whose disocclusions leave a halo around moving
// characters that warps the background (RTX 4060 Laptop, driver 566.07), and AMD's FSR 4 needs a Radeon RX 9000.
//
// How it fits in ("manual hooking", Streamline's ProgrammingGuideManualHooking.md):
// - vk_sl_start (before the instance): only with an NVIDIA adapter (DXGI says so before there is a Vulkan instance),
//   sl.interposer.dll signed by NVIDIA (sl_security.h) and LARECOMP_SL not 0. slInit with manual hooking and without
//   over-the-air updates or downloaded plugins (Preferences' defaults turn both on), its log into ours.
// - The instance, the window's surface, the device and the swapchain calls (create, destroy, images, acquire,
//   present, device wait idle) go through Streamline's proxies: they add what DLSS, DLSS-G and Reflex need (extensions,
//   features, DLSS-G's queues) and DLSS-G takes over the presents. pick_device's GPU not NVIDIA: Streamline off.
// - DLSS runs where AMD FSR would (exec.c fsr_dispatch), with the same inputs: the scene's HDR color before
//   post-processing, its depth (reversed) and URP's motion vectors, with the frame's jitter. Its result is written back
//   into the scene color. Everything that records commands runs on the recorder thread (record.c rec_CmdCallback); the
//   game's images are always in GENERAL. The command buffer's bound state: exec.c sets it all again afterwards
//   (ss_forget), what the guide's section 7.2 asks for.
// - DLSS-G gets the depth and motion vectors (copied by Streamline: the battle UI's overlay camera draws over them
//   before the present), the window without the runtime menu, the game image's place in the window, and every frame's
//   camera matrices (vk_sl_frame_record's constants). It is loaded only while wanted: the swapchain is made again when it
//   is turned on or off (device.c), as DLSS-G's guide (section 18) asks.
// - Reflex: low latency on, its sleep and the PC latency markers by frame number: simulation on the game thread,
//   render submit on the render thread, present on the recorder thread (vk_sc_present).
#include "../../../third_party/nvidia-streamline/include/sl_security.h"  // (first: it sets UNICODE for its headers)

#include <dxgi.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <atomic>
#include <type_traits>

#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>

#include "../../../third_party/nvidia-streamline/include/sl.h"
#include "../../../third_party/nvidia-streamline/include/sl_dlss.h"
#include "../../../third_party/nvidia-streamline/include/sl_dlss_g.h"
#include "../../../third_party/nvidia-streamline/include/sl_pcl.h"
#include "../../../third_party/nvidia-streamline/include/sl_reflex.h"
#include "../../settings.h"
#include "log_redact.h"
#include "../../ui/tr.h"
#include "vk.h"
#include "vk_sl.h"

extern "C" void vk_queue_lock(void);  // (record.c)
extern "C" void vk_queue_unlock(void);

static void flog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void flog(const char *fmt, ...) {  // (a single write per line, like rt_log)
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    rt_logf("%.*s", n, b);  // (log_redact.h)
}

namespace {

struct Status {  // (English, for the log; in the interface's language, for the menu)
    char en[200], ui[240];
};
void set_status(Status &s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void set_status(Status &s, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    vsnprintf(s.en, sizeof s.en, fmt, ap);
    vsnprintf(s.ui, sizeof s.ui, tr(fmt), ap2);
    va_end(ap2);
    va_end(ap);
}

struct {
    int stage;  // 0 not started, 1 slInit done, 2 the device made through it; -1 off
    bool on;    // the proxies are in use
    HMODULE mod;
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    VkQueue queue;
    bool dlss, fg, reflex, pcl;  // supported on this GPU
    std::atomic<bool> fg_loaded{false};
    // slInit and the core API
    PFun_slInit *init;
    PFun_slShutdown *shutdown;
    PFun_slIsFeatureSupported *supported;
    PFun_slSetFeatureLoaded *set_loaded;
    PFun_slEvaluateFeature *evaluate;
    PFun_slSetTagForFrame *tag;
    PFun_slSetConstants *constants;
    PFun_slGetFeatureFunction *feature_fn;
    PFun_slGetNewFrameToken *token;
    PFun_slGetFeatureVersion *version;
    // its Vulkan proxies
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkGetDeviceProcAddr gdpa;
    PFN_vkCreateInstance create_instance;
    PFN_vkEnumeratePhysicalDevices enum_phys;
    PFN_vkCreateDevice create_device;
    PFN_vkCreateWin32SurfaceKHR create_surface;
    PFN_vkCreateSwapchainKHR create_sc;
    PFN_vkDestroySwapchainKHR destroy_sc;
    PFN_vkGetSwapchainImagesKHR sc_images;
    PFN_vkAcquireNextImageKHR acquire;
    PFN_vkQueuePresentKHR present;
    PFN_vkDeviceWaitIdle wait_idle;
    // the features' functions (slGetFeatureFunction, once the device exists)
    PFun_slDLSSSetOptions *dlss_options;
    PFun_slDLSSGSetOptions *fg_options;
    PFun_slDLSSGGetState *fg_state;
    PFun_slReflexSetOptions *reflex_options;
    PFun_slReflexSleep *reflex_sleep;
    PFun_slReflexGetState *reflex_state;
    PFun_slPCLSetMarker *pcl_marker;
    Status dlss_st, fg_st, reflex_st;
    char ngx_dlss[24], ngx_dlssg[24];
} S;

struct {  // (recorder thread) DLSS's output image and its options; DLSS-G's mode
    VkImage out;
    VkDeviceMemory out_mem;
    VkImageView out_view;
    uint32_t w, h;
    bool out_ready, failed;
    int mode = -1;
    uint32_t opt_w, opt_h;
    uint64_t frames;
    int fg_mode = -1;             // the DLSS-G mode last set (sl::DLSSGMode), -1 none yet
    uint64_t fg_frame = ~0ull;    // the frame its inputs were last given for
    uint64_t fg_on = 0, fg_off_frames = 0, fg_no_cam = 0, fg_paused = 0, presents = 0, shown = 0;
    int reflex_mode = -1;         // (game thread) the Reflex mode last set
} R;

bool exe_dir(wchar_t *path, size_t n) {
    DWORD k = GetModuleFileNameW(NULL, path, (DWORD)n);
    if (!k || k >= n) return false;
    while (k && path[k - 1] != L'\\' && path[k - 1] != L'/') k--;
    path[k] = 0;
    return k != 0;
}

bool exe_file(const wchar_t *name, wchar_t *out, size_t n) {
    wchar_t dir[MAX_PATH];
    if (!exe_dir(dir, MAX_PATH)) return false;
    _snwprintf(out, n, L"%ls%ls", dir, name);
    out[n - 1] = 0;
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

const char *result_name(sl::Result r) {
    switch (r) {
    case sl::Result::eOk: return "ok";
    case sl::Result::eErrorDriverOutOfDate: return "driver out of date";
    case sl::Result::eErrorOSOutOfDate: return "Windows out of date";
    case sl::Result::eErrorOSDisabledHWS: return "hardware-accelerated GPU scheduling is off";
    case sl::Result::eErrorNoSupportedAdapterFound: return "no supported GPU";
    case sl::Result::eErrorAdapterNotSupported: return "not supported on this GPU";
    case sl::Result::eErrorNoPlugins: return "its DLL is missing";
    case sl::Result::eErrorFeatureMissing: return "its DLL is missing";
    case sl::Result::eErrorFeatureNotSupported: return "not supported";
    case sl::Result::eErrorFeatureFailedToLoad: return "failed to load";
    case sl::Result::eErrorNGXFailed: return "NGX failed";
    default: return "error";
    }
}

// Streamline's log into ours (any thread; the first few hundred lines: a broken state repeats every frame)
void sl_log(sl::LogType type, const char *msg) {
    static std::atomic<int> n{0};
    bool bad = type == sl::LogType::eWarn || type == sl::LogType::eError;
    int k = n.fetch_add(1, std::memory_order_relaxed);
    if (k >= (bad ? 600 : 300)) return;
    char b[700];
    size_t i = 0;
    for (; msg && msg[i] && i < sizeof b - 1; i++) b[i] = msg[i] == '\n' || msg[i] == '\r' ? ' ' : msg[i];
    while (i && b[i - 1] == ' ') i--;
    b[i] = 0;
    flog("[sl] %s%s", type == sl::LogType::eError ? "error: " : type == sl::LogType::eWarn ? "warning: " : "", b);
}

// An NVIDIA GPU among the system's adapters (before any Vulkan instance: Streamline must start before it). DXGI
// lists the GPU of a hybrid laptop too, which has no display of its own.
bool nvidia_adapter(char *name, size_t n) {
    HMODULE m = LoadLibraryExW(L"dxgi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) return false;
    typedef HRESULT(WINAPI * PfnCreateFactory1)(REFIID, void **);
    PfnCreateFactory1 create = (PfnCreateFactory1)(void *)GetProcAddress(m, "CreateDXGIFactory1");
    IDXGIFactory1 *f = nullptr;
    bool found = false;
    if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1), (void **)&f)) && f) {
        IDXGIAdapter1 *a = nullptr;
        for (UINT i = 0; !found && f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
            DXGI_ADAPTER_DESC1 d;
            if (SUCCEEDED(a->GetDesc1(&d)) && d.VendorId == 0x10DE && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                found = true;
                snprintf(name, n, "%ls", d.Description);
            }
            a->Release();
        }
        f->Release();
    }
    FreeLibrary(m);
    return found;
}

// "not available (why)": the reason translated too in the menu's text (when it is one of the fixed ones)
void set_unavailable(Status &s, const char *why) {
    snprintf(s.en, sizeof s.en, "not available (%s)", why);
    snprintf(s.ui, sizeof s.ui, tr("not available (%s)"), tr(why));
}

void off(const char *why) {
    if (S.stage >= 1 && S.shutdown) S.shutdown();
    S.on = false;
    S.stage = -1;
    S.dlss = S.fg = S.reflex = S.pcl = false;
    S.fg_loaded = false;
    flog("[sl] NVIDIA Streamline off: %s", why);
    set_unavailable(S.dlss_st, why);
    set_unavailable(S.fg_st, why);
    set_unavailable(S.reflex_st, why);
}

template <class T> bool feature_fn(sl::Feature f, const char *name, T *&out) {
    void *p = nullptr;
    out = S.feature_fn(f, name, p) == sl::Result::eOk ? (T *)p : nullptr;
    return out != nullptr;
}

sl::FrameToken *token(uint64_t frame) {
    uint32_t i = (uint32_t)frame;
    sl::FrameToken *t = nullptr;
    return S.token && S.token(t, &i) == sl::Result::eOk ? t : nullptr;
}

void marker(sl::PCLMarker m, uint64_t frame) {
    if (!S.pcl || !S.pcl_marker || S.stage < 2) return;
    if (sl::FrameToken *t = token(frame)) S.pcl_marker(m, *t);
}

// ---- matrices: Streamline's are by rows (row vectors, v * M); exec.c's camera, by columns (clip = vp * world)
typedef double M4[4][4];
void mul(M4 r, const M4 a, const M4 b) {
    M4 t;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double s = 0;
            for (int k = 0; k < 4; k++) s += a[i][k] * b[k][j];
            t[i][j] = s;
        }
    memcpy(r, t, sizeof t);
}
bool inverse(M4 r, const M4 m) {  // (Gauss-Jordan with partial pivoting)
    double a[4][8];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 8; j++) a[i][j] = j < 4 ? m[i][j] : (j - 4 == i);
    for (int c = 0; c < 4; c++) {
        int p = c;
        for (int i = c + 1; i < 4; i++) if (fabs(a[i][c]) > fabs(a[p][c])) p = i;
        if (fabs(a[p][c]) < 1e-12) return false;
        if (p != c) for (int j = 0; j < 8; j++) { double t = a[c][j]; a[c][j] = a[p][j]; a[p][j] = t; }
        double d = a[c][c];
        for (int j = 0; j < 8; j++) a[c][j] /= d;
        for (int i = 0; i < 4; i++)
            if (i != c) {
                double f = a[i][c];
                for (int j = 0; j < 8; j++) a[i][j] -= f * a[c][j];
            }
    }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) r[i][j] = a[i][j + 4];
    return true;
}
void load(M4 r, const float m[4][4]) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) r[i][j] = m[i][j];
}
sl::float4x4 to_sl(const M4 m) {  // (the transpose: from columns to rows)
    sl::float4x4 r;
    for (int i = 0; i < 4; i++) r[i] = sl::float4((float)m[0][i], (float)m[1][i], (float)m[2][i], (float)m[3][i]);
    return r;
}
sl::float4x4 identity(void) {
    sl::float4x4 r;
    for (int i = 0; i < 4; i++) r[i] = sl::float4(i == 0, i == 1, i == 2, i == 3);
    return r;
}

// The frame's constants: view space with x right, y up, z forward (the camera's axes from exec.c), so the projection
// is vp times view-to-world; the jitter in pixels, the vectors' scale to the image's [0, 1]
sl::Constants constants(const SlFrame *f) {
    sl::Constants c{};
    const FsrDispatch &d = f->f;
    uint32_t rw = d.render_w ? d.render_w : d.color.width, rh = d.render_h ? d.render_h : d.color.height;
    // The vectors' Y the other way round from FSR's, as AMD's frame generation takes them (exec.c, measured with the
    // camera moving vertically): DLSS-G shares these constants with DLSS, and DLSS on an RTX 4060 Laptop showed no
    // trail with either sign (LARECOMP_SL_MV="1,-1" against none), while generation needs this one.
    static float jmx = 1, jmy = 1, mmx = 1, mmy = -1;
    static int read;
    if (!read++) {  // (tests) LARECOMP_SL_JITTER="x,y", LARECOMP_SL_MV="x,y": multipliers of the jitter and the vectors
        if (getenv("LARECOMP_SL_JITTER")) sscanf(getenv("LARECOMP_SL_JITTER"), "%f,%f", &jmx, &jmy);
        if (getenv("LARECOMP_SL_MV")) sscanf(getenv("LARECOMP_SL_MV"), "%f,%f", &mmx, &mmy);
    }
    c.jitterOffset = sl::float2(d.jitter_x * jmx, d.jitter_y * jmy);
    c.mvecScale = sl::float2(d.mv_scale_x / (float)rw * mmx, d.mv_scale_y / (float)rh * mmy);
    c.cameraPinholeOffset = sl::float2(0, 0);
    c.clipToLensClip = identity();
    const SlCamera &k = f->cam;
    c.depthInverted = d.depth_inverted ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    c.cameraMotionIncluded = sl::Boolean::eTrue;
    c.motionVectors3D = sl::Boolean::eFalse;
    c.motionVectorsJittered = sl::Boolean::eFalse;  // (URP draws them with the unjittered matrices)
    c.orthographicProjection = sl::Boolean::eFalse;
    c.motionVectorsDilated = sl::Boolean::eFalse;
    c.cameraAspectRatio = (float)rw / (float)rh;
    bool ok = k.ok != 0;
    M4 vp, vpp, v2w, p, ip, ivp, c2p, p2c;
    if (ok) {
        load(vp, k.vp), load(vpp, k.vp_prev);
        const float *r = k.right, *u = k.up, *w = k.fwd, *o = k.pos;
        M4 m = {{r[0], u[0], w[0], o[0]}, {r[1], u[1], w[1], o[1]}, {r[2], u[2], w[2], o[2]}, {0, 0, 0, 1}};
        memcpy(v2w, m, sizeof m);
        mul(p, vp, v2w);
        ok = inverse(ip, p) && inverse(ivp, vp);
        if (ok) {
            mul(c2p, vpp, ivp);  // current clip -> world -> previous clip
            ok = inverse(p2c, c2p);
        }
    }
    if (ok) {
        c.cameraViewToClip = to_sl(p);
        c.clipToCameraView = to_sl(ip);
        c.clipToPrevClip = to_sl(c2p);
        c.prevClipToClip = to_sl(p2c);
        c.cameraPos = sl::float3(k.pos[0], k.pos[1], k.pos[2]);
        c.cameraUp = sl::float3(k.up[0], k.up[1], k.up[2]);
        c.cameraRight = sl::float3(k.right[0], k.right[1], k.right[2]);
        c.cameraFwd = sl::float3(k.fwd[0], k.fwd[1], k.fwd[2]);
        c.cameraNear = k.znear;
        c.cameraFar = k.zfar < 1e8f ? k.zfar : 100000.0f;  // (an infinite far plane: far enough)
        c.cameraFOV = k.fov_y;
    } else {  // (no camera: DLSS still runs - it needs the vectors, not the matrices - and DLSS-G stays off)
        c.cameraViewToClip = c.clipToCameraView = c.clipToPrevClip = c.prevClipToClip = identity();
        c.cameraPos = sl::float3(0, 0, 0);
        c.cameraUp = sl::float3(0, 1, 0);
        c.cameraRight = sl::float3(1, 0, 0);
        c.cameraFwd = sl::float3(0, 0, 1);
        c.cameraNear = d.cam_near > 0 ? d.cam_near : 0.3f;
        c.cameraFar = d.cam_far > c.cameraNear ? d.cam_far : 1000.0f;
        c.cameraFOV = d.cam_fov > 0.01f && d.cam_fov < 3.0f ? d.cam_fov : 0.6f;
    }
    // (not reset without a camera: DLSS keeps its history from the vectors, as AMD FSR does)
    c.reset = d.reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    return c;
}

sl::Resource resource(const FsrImage &im, VkImageView view) {
    sl::Resource r(sl::ResourceType::eTex2d, (void *)im.image, nullptr, (void *)view, (uint32_t)VK_IMAGE_LAYOUT_GENERAL);
    r.width = im.width, r.height = im.height, r.nativeFormat = (uint32_t)im.format;
    r.mipLevels = 1, r.arrayLayers = 1, r.flags = 0, r.usage = im.usage;
    return r;
}

void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier mb = {};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr, 0,
                         nullptr);
}

void destroy_out(void) {
    if (R.out_view) vkDestroyImageView(S.dev, R.out_view, nullptr), R.out_view = VK_NULL_HANDLE;
    if (R.out) vkDestroyImage(S.dev, R.out, nullptr), R.out = VK_NULL_HANDLE;
    if (R.out_mem) vkFreeMemory(S.dev, R.out_mem, nullptr), R.out_mem = VK_NULL_HANDLE;
    R.out_ready = false;
}

// DLSS's output image (the scene's size; what DLSS writes, copied back into the scene color), like AMD FSR's
bool ensure_out(uint32_t w, uint32_t h) {
    if (R.out && R.w == w && R.h == h) return true;
    if (R.failed && R.w == w && R.h == h) return false;
    if (R.out) {  // (its earlier uses are on the game queue; a size change is rare)
        vk_queue_lock();
        vkQueueWaitIdle(S.queue);
        vk_queue_unlock();
        destroy_out();
    }
    R.w = w, R.h = h, R.failed = true;
    VkImageCreateInfo ci = {};
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    ci.extent = {w, h, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (vkCreateImage(S.dev, &ci, nullptr, &R.out) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(S.dev, R.out, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(S.phys, &mp);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; i++)
        if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = i;
    VkMemoryAllocateInfo ai = {};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = type;
    if (type == UINT32_MAX || vkAllocateMemory(S.dev, &ai, nullptr, &R.out_mem) != VK_SUCCESS ||
        vkBindImageMemory(S.dev, R.out, R.out_mem, 0) != VK_SUCCESS) {
        destroy_out();
        return false;
    }
    VkImageViewCreateInfo vi = {};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = R.out;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ci.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(S.dev, &vi, nullptr, &R.out_view) != VK_SUCCESS) {
        destroy_out();
        return false;
    }
    R.failed = false;
    flog("[sl] DLSS output image %ux%u (%.0f MB)", w, h, mr.size / 1048576.0);
    return true;
}

const char *mode_name(int m) {
    static const char *const n[] = {"DLAA", "quality", "balanced", "performance", "ultra performance"};
    return m >= 0 && m <= 4 ? n[m] : "?";
}

void evaluate_dlss(VkCommandBuffer cb, const SlFrame *f, const sl::FrameToken &t, const sl::ViewportHandle &vp) {
    const FsrDispatch &d = f->f;
    uint32_t w = d.color.width, h = d.color.height;
    uint32_t rw = d.render_w ? d.render_w : w, rh = d.render_h ? d.render_h : h;
    uint32_t ow = d.out_w ? d.out_w : rw, oh = d.out_h ? d.out_h : rh;
    if (!S.dlss_options || !f->color_view || !f->depth_view || !f->mv_view || rw > w || rh > h || ow > w || oh > h) return;
    if (!ensure_out(w, h)) {
        set_status(S.dlss_st, "no memory for its %ux%u image", w, h);
        return;
    }
    static const sl::DLSSMode modes[] = {sl::DLSSMode::eDLAA, sl::DLSSMode::eMaxQuality, sl::DLSSMode::eBalanced,
                                         sl::DLSSMode::eMaxPerformance, sl::DLSSMode::eUltraPerformance};
    int m = f->mode >= 0 && f->mode <= 4 ? f->mode : 0;
    if (m != R.mode || ow != R.opt_w || oh != R.opt_h) {
        sl::DLSSOptions o{};
        o.mode = modes[m];
        o.outputWidth = ow, o.outputHeight = oh;
        o.colorBuffersHDR = sl::Boolean::eTrue;   // (URP's scene color, before tone mapping)
        o.useAutoExposure = sl::Boolean::eTrue;   // (no exposure texture: as AMD FSR's auto exposure)
        sl::Result r = S.dlss_options(vp, o);
        if (r != sl::Result::eOk) {
            static int n;
            if (n++ < 5) flog("[sl] slDLSSSetOptions failed (%d)", (int)r);
            return;
        }
        R.mode = m, R.opt_w = ow, R.opt_h = oh;
        set_status(S.dlss_st, "NVIDIA DLSS %s at %ux%u", S.ngx_dlss, ow, oh);
        flog("[sl] DLSS %s: %ux%u -> %ux%u", mode_name(m), rw, rh, ow, oh);
    }
    if (!R.out_ready) {  // (the output image, from UNDEFINED to GENERAL once)
        VkImageMemoryBarrier ib = {};
        ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        ib.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = R.out;
        ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &ib);
        R.out_ready = true;
    }
    FsrImage out = {R.out, VK_FORMAT_R16G16B16A16_SFLOAT, w, h,
                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    sl::Resource rc = resource(d.color, f->color_view), ro = resource(out, R.out_view), rd = resource(d.depth, f->depth_view),
                 rm = resource(d.mv, f->mv_view);
    sl::Extent er{0, 0, rw, rh}, eo{0, 0, ow, oh};
    // (local tags: these images are the game's and change after the evaluation)
    sl::ResourceTag tc(&rc, sl::kBufferTypeScalingInputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &er);
    sl::ResourceTag to(&ro, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilEvaluate, &eo);
    sl::ResourceTag td(&rd, sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilEvaluate, &er);
    sl::ResourceTag tm(&rm, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilEvaluate, &er);
    const sl::BaseStructure *in[] = {&vp, &tc, &to, &td, &tm};
    barrier(cb);
    sl::Result r = S.evaluate(sl::kFeatureDLSS, t, in, 5, cb);
    if (r != sl::Result::eOk) {
        static int n;
        if (n++ < 5) flog("[sl] DLSS evaluation failed (%d: %s)", (int)r, result_name(r));
        snprintf(S.dlss_st.en, sizeof S.dlss_st.en, "error (%s)", result_name(r));
        snprintf(S.dlss_st.ui, sizeof S.dlss_st.ui, tr("error (%s)"), tr(result_name(r)));
        return;
    }
    barrier(cb);
    VkImageBlit bl = {};  // the result, back into the scene color
    bl.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bl.srcOffsets[1] = {(int32_t)ow, (int32_t)oh, 1};
    bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bl.dstOffsets[1] = {(int32_t)ow, (int32_t)oh, 1};
    vkCmdBlitImage(cb, R.out, VK_IMAGE_LAYOUT_GENERAL, d.color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
    barrier(cb);
    if (R.frames++ == 0) flog("[sl] DLSS in use: %s", S.dlss_st.en);
}

void fg_error(const sl::APIError &e) {  // (Streamline's present thread: log and return)
    static std::atomic<int> n{0};
    if (n.fetch_add(1) < 10) flog("[sl] DLSS-G: a Vulkan call of its swapchain failed (%d)", (int)e.vkRes);
}

void fg_mode(sl::DLSSGMode m, const sl::ViewportHandle &vp) {
    if (!S.fg_options || (int)m == R.fg_mode) return;
    sl::DLSSGOptions o{};
    o.mode = m;
    o.numFramesToGenerate = 1;
    // (off keeps its resources: the menu or a screen without the motion pass turn it off for a while)
    o.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
    o.onErrorCallback = fg_error;
    sl::Result r = S.fg_options(vp, o);
    if (r != sl::Result::eOk) {
        static int n;
        if (n++ < 5) flog("[sl] slDLSSGSetOptions failed (%d: %s)", (int)r, result_name(r));
        return;
    }
    R.fg_mode = (int)m;
}

// DLSS-G's inputs for this frame: depth and motion vectors (copied now: the battle UI's camera draws over them before
// the present), the window without the runtime menu and where the game image is (its generation stays inside it)
void fg_frame(VkCommandBuffer cb, const SlFrame *f, const sl::FrameToken &t, const sl::ViewportHandle &vp) {
    const FsrDispatch &d = f->f;
    uint32_t rw = d.render_w ? d.render_w : d.depth.width, rh = d.render_h ? d.render_h : d.depth.height;
    bool have = f->cam.ok && f->depth_view && f->mv_view && !f->paused;
    if (!f->cam.ok) R.fg_no_cam++;
    else if (f->paused) R.fg_paused++;
    R.fg_frame = f->frame;
    if (!have) {
        fg_mode(sl::DLSSGMode::eOff, vp);
        R.fg_off_frames++;
        return;
    }
    sl::Resource rd = resource(d.depth, f->depth_view), rm = resource(d.mv, f->mv_view);
    sl::Resource rh_ = resource(f->hudless, f->hudless_view);
    sl::Extent er{0, 0, rw, rh};
    bool pic = f->pic[2] > 0 && f->pic[3] > 0 && (uint32_t)(f->pic[0] + f->pic[2]) <= f->win_w &&
               (uint32_t)(f->pic[1] + f->pic[3]) <= f->win_h;
    sl::Extent ep{pic ? (uint32_t)f->pic[1] : 0, pic ? (uint32_t)f->pic[0] : 0, pic ? (uint32_t)f->pic[2] : f->win_w,
                  pic ? (uint32_t)f->pic[3] : f->win_h};
    sl::ResourceTag tags[4] = {
        sl::ResourceTag(&rd, sl::kBufferTypeDepth, sl::ResourceLifecycle::eOnlyValidNow, &er),
        sl::ResourceTag(&rm, sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eOnlyValidNow, &er),
        // (the backbuffer's tag only carries the game image's place: Streamline knows the image itself)
        sl::ResourceTag(nullptr, sl::kBufferTypeBackbuffer, sl::ResourceLifecycle::eValidUntilPresent, &ep),
        sl::ResourceTag(&rh_, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, &ep)};
    bool hud = f->hudless.image && f->hudless_view && f->hudless.width == f->win_w && f->hudless.height == f->win_h;
    if (!hud) tags[3] = sl::ResourceTag(nullptr, sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent);
    sl::Result r = S.tag(t, vp, tags, 4, cb);
    if (r != sl::Result::eOk) {
        static int n;
        if (n++ < 5) flog("[sl] DLSS-G: slSetTagForFrame failed (%d: %s)", (int)r, result_name(r));
        fg_mode(sl::DLSSGMode::eOff, vp);
        return;
    }
    fg_mode(sl::DLSSGMode::eOn, vp);
    R.fg_on++;
}

}  // namespace

// ================================================================== start
extern "C" void vk_sl_start(void) {
    if (S.stage) return;
    S.stage = -1;
    const char *e = getenv("LARECOMP_SL");
    if (e && *e && !atoi(e)) return off("LARECOMP_SL=0");
    char gpu[160] = "";
    if (!nvidia_adapter(gpu, sizeof gpu)) {  // (every other GPU: nothing is loaded, everything as before)
        set_unavailable(S.dlss_st, "an NVIDIA RTX GPU is needed");
        set_unavailable(S.fg_st, "an NVIDIA RTX GPU is needed");
        set_unavailable(S.reflex_st, "an NVIDIA GPU is needed");
        flog("[sl] NVIDIA Streamline: not used (no NVIDIA GPU)");
        return;
    }
    wchar_t path[MAX_PATH + 64], common[MAX_PATH + 64];
    if (!exe_file(L"sl.interposer.dll", path, MAX_PATH + 64) || !exe_file(L"sl.common.dll", common, MAX_PATH + 64))
        return off("its DLLs are missing next to the program");
    // (always the full path: sl_security.h; NVIDIA's custom signature as well as Windows')
    if (!sl::security::verifyEmbeddedSignature(path)) return off("sl.interposer.dll is not signed by NVIDIA");
    S.mod = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!S.mod) {
        char why[96];
        snprintf(why, sizeof why, "sl.interposer.dll could not be loaded (%lu)", GetLastError());
        return off(why);
    }
#define SLFN(f, name) (S.f = (decltype(S.f))(void *)GetProcAddress(S.mod, name))
    SLFN(init, "slInit"), SLFN(shutdown, "slShutdown"), SLFN(supported, "slIsFeatureSupported");
    SLFN(set_loaded, "slSetFeatureLoaded"), SLFN(evaluate, "slEvaluateFeature"), SLFN(tag, "slSetTagForFrame");
    SLFN(constants, "slSetConstants"), SLFN(feature_fn, "slGetFeatureFunction"), SLFN(token, "slGetNewFrameToken");
    SLFN(version, "slGetFeatureVersion"), SLFN(gipa, "vkGetInstanceProcAddr"), SLFN(gdpa, "vkGetDeviceProcAddr");
#undef SLFN
    if (!S.init || !S.shutdown || !S.supported || !S.set_loaded || !S.evaluate || !S.tag || !S.constants ||
        !S.feature_fn || !S.token || !S.version || !S.gipa || !S.gdpa) {
        S.shutdown = nullptr;
        return off("sl.interposer.dll lacks the expected API");
    }
    static wchar_t dir[MAX_PATH];  // (static: slInit keeps the preferences, perhaps not what they point to)
    exe_dir(dir, MAX_PATH);
    static const wchar_t *paths[] = {dir};
    static const sl::Feature features[] = {sl::kFeatureDLSS, sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL};
    sl::Preferences pref{};
    pref.showConsole = false;
    pref.logLevel = getenv("LARECOMP_SL_VERBOSE") ? sl::LogLevel::eVerbose : sl::LogLevel::eDefault;
    pref.pathsToPlugins = paths;  // (only next to the executable)
    pref.numPathsToPlugins = 1;
    pref.pathToLogsAndData = nullptr;  // (no log file of its own: into ours)
    pref.logMessageCallback = sl_log;
    // Not the defaults: without eAllowOTA and eLoadDownloadedPlugins (privacy: nothing is downloaded, only the DLLs that
    // ship with the game are loaded); manual hooking; frame-based tags (the frames overlap across our threads)
    pref.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking |
                 sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    pref.featuresToLoad = features;
    pref.numFeaturesToLoad = sizeof features / sizeof *features;
    pref.applicationId = 0;
    pref.engine = sl::EngineType::eCustom;
    pref.engineVersion = "SMRPG Recomp";
    pref.projectId = "4f1d2c7e-9a3b-4e86-b5d1-0c7f3a92e6b8";  // (NGX's id for this program, without an NVIDIA one)
    pref.renderAPI = sl::RenderAPI::eVulkan;
    sl::Result r = S.init(pref, sl::kSDKVersion);
    if (r != sl::Result::eOk) {
        S.shutdown = nullptr;  // (nothing to shut down)
        char why[96];
        snprintf(why, sizeof why, "slInit failed (%d: %s)", (int)r, result_name(r));
        return off(why);
    }
    S.stage = 1;
    S.create_instance = (PFN_vkCreateInstance)S.gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!S.create_instance) return off("no vkCreateInstance proxy");
    S.on = true;
    S.fg_loaded = true;  // (every requested feature is loaded by slInit; create_swapchain unloads DLSS-G unless wanted)
    flog("[sl] NVIDIA Streamline %d.%d.%d loaded on %s (manual hooking, no over-the-air updates); sl.interposer.dll "
         "signed by NVIDIA", SL_VERSION_MAJOR, SL_VERSION_MINOR, SL_VERSION_PATCH, gpu);
}

extern "C" bool vk_sl_on(void) { return S.on; }

extern "C" VkResult vk_sl_create_instance(const VkInstanceCreateInfo *ci, VkInstance *inst) {
    if (!S.on) return vkCreateInstance(ci, nullptr, inst);
    VkResult r = S.create_instance(ci, nullptr, inst);
    if (r == VK_SUCCESS) {
        S.inst = *inst;
        return r;
    }
    char why[96];
    snprintf(why, sizeof why, "its vkCreateInstance failed (%d)", (int)r);
    off(why);
    return vkCreateInstance(ci, nullptr, inst);
}

extern "C" bool vk_sl_create_surface(void *hwnd, VkInstance inst, VkSurfaceKHR *surface) {
    if (!S.on || !hwnd) return false;
    if (!S.create_surface) S.create_surface = (PFN_vkCreateWin32SurfaceKHR)S.gipa(inst, "vkCreateWin32SurfaceKHR");
    if (!S.create_surface) return false;
    VkWin32SurfaceCreateInfoKHR ci = {};
    ci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    ci.hinstance = GetModuleHandleW(NULL);
    ci.hwnd = (HWND)hwnd;
    VkResult r = S.create_surface(inst, &ci, nullptr, surface);
    if (r != VK_SUCCESS) flog("[sl] its vkCreateWin32SurfaceKHR failed (%d): SDL's surface", (int)r);
    return r == VK_SUCCESS;
}

extern "C" void vk_sl_physical(VkInstance inst, VkPhysicalDevice phys, uint32_t vendor) {
    if (!S.on) return;
    if (vendor != 0x10DE) return off("the GPU in use is not NVIDIA's");
    // (its vkCreateDevice finds the instance of a physical device in what its vkEnumeratePhysicalDevices saw)
    S.enum_phys = (PFN_vkEnumeratePhysicalDevices)S.gipa(inst, "vkEnumeratePhysicalDevices");
    S.create_device = (PFN_vkCreateDevice)S.gipa(inst, "vkCreateDevice");
    uint32_t n = 0;
    VkPhysicalDevice pd[16];
    if (!S.enum_phys || !S.create_device || S.enum_phys(inst, &n, nullptr) != VK_SUCCESS) return off("no device proxies");
    if (n > 16) n = 16;
    S.enum_phys(inst, &n, pd);
    S.phys = phys;
    sl::AdapterInfo ai{};
    ai.vkPhysicalDevice = phys;
    sl::Result rd = S.supported(sl::kFeatureDLSS, ai), rg = S.supported(sl::kFeatureDLSS_G, ai),
               rr = S.supported(sl::kFeatureReflex, ai), rp = S.supported(sl::kFeaturePCL, ai);
    S.dlss = rd == sl::Result::eOk, S.fg = rg == sl::Result::eOk, S.reflex = rr == sl::Result::eOk, S.pcl = rp == sl::Result::eOk;
    flog("[sl] on this GPU: DLSS %s, DLSS Frame Generation %s, Reflex %s, PC latency %s", result_name(rd), result_name(rg),
         result_name(rr), result_name(rp));
    if (!S.dlss) set_unavailable(S.dlss_st, result_name(rd));
    if (!S.fg) set_unavailable(S.fg_st, result_name(rg));
    if (!S.reflex) set_unavailable(S.reflex_st, result_name(rr));
    if (!S.dlss && !S.fg && !S.reflex) return off("none of DLSS, DLSS-G or Reflex runs on this GPU");
}

extern "C" VkResult vk_sl_create_device(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci, VkDevice *dev) {
    if (!S.on) return vkCreateDevice(phys, ci, nullptr, dev);
    VkResult r = S.create_device(phys, ci, nullptr, dev);
    if (r == VK_SUCCESS) return r;
    char why[96];
    snprintf(why, sizeof why, "its vkCreateDevice failed (%d)", (int)r);
    off(why);
    return vkCreateDevice(phys, ci, nullptr, dev);
}

extern "C" void vk_sl_device_ready(VkDevice dev, VkQueue game) {
    if (!S.on) return;
    S.dev = dev, S.queue = game;
    S.create_sc = (PFN_vkCreateSwapchainKHR)S.gdpa(dev, "vkCreateSwapchainKHR");
    S.destroy_sc = (PFN_vkDestroySwapchainKHR)S.gdpa(dev, "vkDestroySwapchainKHR");
    S.sc_images = (PFN_vkGetSwapchainImagesKHR)S.gdpa(dev, "vkGetSwapchainImagesKHR");
    S.acquire = (PFN_vkAcquireNextImageKHR)S.gdpa(dev, "vkAcquireNextImageKHR");
    S.present = (PFN_vkQueuePresentKHR)S.gdpa(dev, "vkQueuePresentKHR");
    S.wait_idle = (PFN_vkDeviceWaitIdle)S.gdpa(dev, "vkDeviceWaitIdle");
    if (!S.create_sc || !S.destroy_sc || !S.sc_images || !S.acquire || !S.present || !S.wait_idle) {
        // (the device was made through it; without the swapchain proxies, Vulkan's own and no feature)
        S.on = false, S.stage = -1, S.dlss = S.fg = S.reflex = S.pcl = false, S.fg_loaded = false;
        flog("[sl] NVIDIA Streamline off: no swapchain proxies");
        set_unavailable(S.dlss_st, "no swapchain proxies");
        set_unavailable(S.fg_st, "no swapchain proxies");
        set_unavailable(S.reflex_st, "no swapchain proxies");
        return;
    }
    S.stage = 2;
    // the device exists: what is supported now can only be less (ProgrammingGuide 2.2.1)
    sl::AdapterInfo ai{};
    ai.vkPhysicalDevice = S.phys;
    S.dlss = S.dlss && S.supported(sl::kFeatureDLSS, ai) == sl::Result::eOk && feature_fn(sl::kFeatureDLSS, "slDLSSSetOptions", S.dlss_options);
    S.fg = S.fg && S.supported(sl::kFeatureDLSS_G, ai) == sl::Result::eOk && feature_fn(sl::kFeatureDLSS_G, "slDLSSGSetOptions", S.fg_options) &&
           feature_fn(sl::kFeatureDLSS_G, "slDLSSGGetState", S.fg_state);
    S.reflex = S.reflex && S.supported(sl::kFeatureReflex, ai) == sl::Result::eOk &&
               feature_fn(sl::kFeatureReflex, "slReflexSetOptions", S.reflex_options) &&
               feature_fn(sl::kFeatureReflex, "slReflexSleep", S.reflex_sleep);
    if (S.reflex) feature_fn(sl::kFeatureReflex, "slReflexGetState", S.reflex_state);
    S.pcl = S.pcl && feature_fn(sl::kFeaturePCL, "slPCLSetMarker", S.pcl_marker);
    if (!S.fg) S.fg_loaded = false;
    sl::FeatureVersion v{};
    snprintf(S.ngx_dlss, sizeof S.ngx_dlss, "%s", "");
    if (S.dlss && S.version(sl::kFeatureDLSS, v) == sl::Result::eOk && v.versionNGX)
        snprintf(S.ngx_dlss, sizeof S.ngx_dlss, "%u.%u.%u", v.versionNGX.major, v.versionNGX.minor, v.versionNGX.build);
    if (S.fg && S.version(sl::kFeatureDLSS_G, v) == sl::Result::eOk && v.versionNGX)
        snprintf(S.ngx_dlssg, sizeof S.ngx_dlssg, "%u.%u.%u", v.versionNGX.major, v.versionNGX.minor, v.versionNGX.build);
    if (S.dlss) set_status(S.dlss_st, "ready (DLSS %s)", S.ngx_dlss);
    else if (!S.dlss_st.en[0]) set_unavailable(S.dlss_st, "it did not start");
    if (S.fg) set_status(S.fg_st, "ready (starts with the first DLSS frame)");
    else if (!S.fg_st.en[0]) set_unavailable(S.fg_st, "it did not start");
    bool low = false;
    if (S.reflex && S.reflex_state) {
        sl::ReflexState st{};
        if (S.reflex_state(st) == sl::Result::eOk) low = st.lowLatencyAvailable;
    }
    if (S.reflex && low) set_status(S.reflex_st, "ready");
    else if (S.reflex) set_status(S.reflex_st, "markers only (no low latency mode on this GPU)");
    flog("[sl] NVIDIA Streamline in use: DLSS %s, DLSS Frame Generation %s, Reflex %s (low latency %s), PC latency markers %s",
         S.dlss ? S.ngx_dlss : "no", S.fg ? S.ngx_dlssg : "no", S.reflex ? "yes" : "no", low ? "available" : "not available",
         S.pcl ? "yes" : "no");
}

// ================================================================== swapchain
extern "C" VkResult vk_sc_create(const VkSwapchainCreateInfoKHR *ci, VkSwapchainKHR *sc) {
    if (!S.on || S.stage < 2) return vkCreateSwapchainKHR(g_vk.dev, ci, nullptr, sc);
    return S.create_sc(S.dev, ci, nullptr, sc);
}
extern "C" void vk_sc_destroy(VkSwapchainKHR sc) {
    if (!S.on || S.stage < 2) vkDestroySwapchainKHR(g_vk.dev, sc, nullptr);
    else S.destroy_sc(S.dev, sc, nullptr);
}
extern "C" VkResult vk_sc_images(VkSwapchainKHR sc, uint32_t *n, VkImage *img) {
    if (!S.on || S.stage < 2) return vkGetSwapchainImagesKHR(g_vk.dev, sc, n, img);
    // Through Streamline, the count first and then the images, as the spec's two calls: with DLSS-G's swapchain, a
    // single call with room for more (device.c asks with VK_SC_MAX) left views made on images that weren't there - an
    // RTX 4060 Laptop (566.07) crashed in vkCreateImageView (access to 0xf9) right after "NVIDIA DLSS Frame Generation's"
    uint32_t want = *n, have = 0;
    VkResult r = S.sc_images(S.dev, sc, &have, nullptr);
    if (r != VK_SUCCESS) return r;
    if (have > want) have = want;
    for (uint32_t i = 0; i < have; i++) img[i] = VK_NULL_HANDLE;
    r = S.sc_images(S.dev, sc, &have, img);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) return r;
    uint32_t k = 0;
    for (uint32_t i = 0; i < have; i++) if (img[i]) img[k++] = img[i];  // (none should be null; a null one would crash)
    if (k != have) LOG("[sl] swapchain: %u of %u images came back null\n", have - k, have);
    *n = k;
    LOG("[sl] swapchain images: %u%s\n", k, S.fg_loaded ? " (DLSS Frame Generation's)" : "");
    return k ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}
extern "C" VkResult vk_sc_acquire(VkSwapchainKHR sc, uint64_t timeout, VkSemaphore sem, uint32_t *idx) {
    if (!S.on || S.stage < 2) return vkAcquireNextImageKHR(g_vk.dev, sc, timeout, sem, VK_NULL_HANDLE, idx);
    return S.acquire(S.dev, sc, timeout, sem, VK_NULL_HANDLE, idx);
}
extern "C" VkResult vk_device_wait_idle(void) {
    if (!S.on || S.stage < 2) return vkDeviceWaitIdle(g_vk.dev);
    return S.wait_idle(S.dev);
}

extern "C" VkResult vk_sc_present(VkQueue q, const VkPresentInfoKHR *pi, uint64_t frame) {
    if (!S.on || S.stage < 2) return vkQueuePresentKHR(q, pi);
    bool mark = frame != UINT64_MAX;
    if (mark) marker(sl::PCLMarker::ePresentStart, frame);
    VkResult r = S.present(q, pi);  // (Streamline's common present work each frame; with DLSS-G, its own presents)
    if (mark) marker(sl::PCLMarker::ePresentEnd, frame);
    R.presents++;
    if (S.fg_loaded && S.fg_state && (R.presents % 600 == 0 || R.presents == 120)) {
        // (DLSS-G's state, on the presenting thread as its guide asks)
        sl::DLSSGState st{};
        sl::ViewportHandle vp(0u);
        if (S.fg_state(vp, st, nullptr) == sl::Result::eOk) {
            R.shown += st.numFramesActuallyPresented;
            static uint32_t last_status = ~0u;
            if ((uint32_t)st.status != last_status) {
                last_status = (uint32_t)st.status;
                flog("[sl] DLSS-G state: status %#x, at least %u pixels, up to %u generated per frame", (unsigned)st.status,
                     st.minWidthOrHeight, st.numFramesToGenerateMax);
            }
            if (st.status != sl::DLSSGStatus::eOk) set_status(S.fg_st, "error (status %#x: see the log)", (unsigned)st.status);
            else if (R.fg_mode == (int)sl::DLSSGMode::eOn) set_status(S.fg_st, "active (DLSS Frame Generation %s)", S.ngx_dlssg);
        }
        flog("[sl] DLSS-G: %llu frames given to it, %llu without camera, %llu paused (menu), %llu off in all; frames "
             "shown in the last check: %u per game frame", (unsigned long long)R.fg_on, (unsigned long long)R.fg_no_cam,
             (unsigned long long)R.fg_paused, (unsigned long long)R.fg_off_frames, st.numFramesActuallyPresented);
    }
    return r;
}

// ================================================================== Reflex
extern "C" void vk_sl_sim_start(uint64_t frame) {
    if (!S.on || S.stage < 2) return;
    if (S.reflex) {
        // the menu's mode; DLSS-G needs Reflex on (its status says so otherwise)
        int m = g_settings.reflex < 0 ? 0 : g_settings.reflex > 2 ? 2 : g_settings.reflex;
        if (!m && S.fg_loaded) m = 1;
        if (m != R.reflex_mode) {
            sl::ReflexOptions o{};
            o.mode = m == 2 ? sl::ReflexMode::eLowLatencyWithBoost : m == 1 ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff;
            o.frameLimitUs = 0;  // (the game paces itself: vi.c's vsync)
            sl::Result r = S.reflex_options(o);
            flog("[sl] Reflex: %s%s", m == 2 ? "on + boost" : m == 1 ? "on" : "off", r == sl::Result::eOk ? "" : " (failed)");
            R.reflex_mode = m;
            if (r == sl::Result::eOk && strncmp(S.reflex_st.en, "markers", 7)) {
                if (m == 2) set_status(S.reflex_st, "low latency on + boost");
                else if (m == 1) set_status(S.reflex_st, "low latency on");
                else set_status(S.reflex_st, "low latency off");
            }
        }
        static int sleep_on = -1;  // (tests) LARECOMP_SL_SLEEP=0: markers without Reflex's sleep
        if (sleep_on < 0) sleep_on = !getenv("LARECOMP_SL_SLEEP") || atoi(getenv("LARECOMP_SL_SLEEP")) != 0;
        if (sleep_on)
            if (sl::FrameToken *t = token(frame)) S.reflex_sleep(*t);
    }
    marker(sl::PCLMarker::eSimulationStart, frame);
}
extern "C" void vk_sl_sim_end(uint64_t frame) {
    marker(sl::PCLMarker::eSimulationEnd, frame);
    marker(sl::PCLMarker::eRenderSubmitStart, frame);
}
extern "C" void vk_sl_submit_end(uint64_t frame) { marker(sl::PCLMarker::eRenderSubmitEnd, frame); }

// ================================================================== DLSS and DLSS-G
extern "C" bool vk_sl_dlss_available(void) { return S.on && S.stage >= 2 && S.dlss; }
extern "C" bool vk_sl_fg_available(void) { return S.on && S.stage >= 2 && S.fg; }
extern "C" bool vk_sl_reflex_available(void) { return S.on && S.stage >= 2 && S.reflex; }
extern "C" bool vk_sl_fg_loaded(void) { return S.on && S.fg_loaded; }
// (menu.mm, the FPS counter) DLSS-G is generating: loaded and its last mode on (off with the menu open, no camera...)
extern "C" bool vk_sl_fg_generating(void) { return S.on && S.fg_loaded && R.fg_mode == (int)sl::DLSSGMode::eOn; }

extern "C" void vk_sl_fg_set_loaded(bool on) {
    if (!S.on || S.stage < 2 || !S.fg || on == S.fg_loaded) return;
    sl::Result r = S.set_loaded(sl::kFeatureDLSS_G, on);
    if (r != sl::Result::eOk) {
        flog("[sl] DLSS-G could not be %s (%d: %s)", on ? "loaded" : "unloaded", (int)r, result_name(r));
        return;
    }
    S.fg_loaded = on;
    R.fg_mode = -1;
    flog("[sl] DLSS Frame Generation %s", on ? "loaded: the next swapchain is its own" : "unloaded");
    if (!on) set_status(S.fg_st, "ready (starts with the first DLSS frame)");
}

extern "C" void vk_sl_fg_off(void) {
    if (!S.fg_loaded) return;
    fg_mode(sl::DLSSGMode::eOff, sl::ViewportHandle(0u));
}

extern "C" void vk_sl_frame_record(VkCommandBuffer cb, const void *data) {
    const SlFrame *f = (const SlFrame *)data;
    if (!S.on || S.stage < 2) return;
    sl::FrameToken *t = token(f->frame);
    if (!t) return;
    sl::ViewportHandle vp(0u);
    // once per frame (DLSS-G's checklist: never twice in one frame), before the evaluation and the tags
    sl::Constants c = constants(f);
    sl::Result r = S.constants(c, *t, vp);
    if (r != sl::Result::eOk) {
        static int n;
        if (n++ < 5) flog("[sl] slSetConstants failed (%d: %s)", (int)r, result_name(r));
    }
    if (f->dlss && S.dlss) evaluate_dlss(cb, f, *t, vp);
    if (f->fg && S.fg_loaded) fg_frame(cb, f, *t, vp);
}

extern "C" void vk_sl_frame_end_record(VkCommandBuffer cb, const void *data) {
    (void)cb;
    uint64_t frame = *(const uint64_t *)data;
    // a frame that never reached DLSS (a screen without the motion pass): no generation from another frame's inputs
    if (S.fg_loaded && R.fg_frame != frame) {
        fg_mode(sl::DLSSGMode::eOff, sl::ViewportHandle(0u));
        R.fg_off_frames++;
    }
}

extern "C" const char *vk_sl_dlss_status(void) { return S.dlss_st.en[0] ? S.dlss_st.ui : tr("not loaded yet"); }
extern "C" const char *vk_sl_fg_status(void) { return S.fg_st.en[0] ? S.fg_st.ui : tr("not loaded yet"); }
extern "C" const char *vk_sl_reflex_status(void) { return S.reflex_st.en[0] ? S.reflex_st.ui : tr("not loaded yet"); }
