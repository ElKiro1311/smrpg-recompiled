// Vulkan device, window, swapchain and presentation (counterpart of the window/present half of metal.m).
#include "../../app_name.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../pause.h"
#include "../../paths.h"
#include "../../rt.h"  // (HEAP_MAX: lazy_heap_predicted)
#include "../../mem_info.h"
#include "../../settings.h"
#include "../../ui/menu.h"
#include "../rqueue.h"
#include "vk.h"
#include "heap_choice.h"
#include "record.h"
#include "vk_fg.h"
#include "vk_fsr.h"
#include "vk_sl.h"
#include "../output_scale.h"
#include "../renderer.h"
#include "../pace.h"
#include "../shader_prep.h"
#include "../slowframe.h"
#include "../stereo.h"
#include "../stereo_view.h"
#include "vk_leia.h"
#include "vk_flicker.h"
#include <pthread.h>

VkG g_vk;
static SDL_Window *window;
static uint32_t g_qfam_queues = 1;  // (SMRPG) queues the graphics family offers (pick_device)
int g_fg_pic[4];  // (SMRPG) the game image in the window, from the last present: x, y, width, height (vk_fg.cpp)

// The system memory heap a whole-heap import (exec.c host_import) lands in and what it can hold: the largest heap with
// a host-visible memory type that isn't device-local (all of them device-local: the largest host-visible one), the
// smaller of its size and its budget (budget 0: unknown). -1: no host-visible heap. Plain types, so
// tools/test_gmem_lowmem.py builds it without Vulkan headers.
typedef struct { uint64_t size, budget; bool device_local, host_visible; } ImportHeap;
static int import_heap_room(const ImportHeap *h, uint32_t n, uint64_t *room) {
    int best = -1;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (uint32_t i = 0; i < n; i++)
            if (h[i].host_visible && (pass || !h[i].device_local) && (best < 0 || h[i].size > h[best].size)) best = (int)i;
    if (best >= 0) *room = h[best].budget && h[best].budget < h[best].size ? h[best].budget : h[best].size;
    return best;
}
// What the heap must hold beyond the import: the transient ring's chunks once they spill to system memory (64 MB
// each), readback, the driver's own. Issue #205 (8 GB laptop, Ryzen 5 5500U, AMD's Windows driver): system heap
// 2738 MB, budget 2601 - the 3220 MB import was accepted, then the first submission failed with out of device memory.
// An 8 GB desktop with a GPU of its own (system heap ~3950 MB, budget ~3840) stays on one import.
#define IMPORT_MARGIN (256ull << 20)
// Under this much room one import should fit but might not (a driver's own limits, other programs): the import is
// tried once at the start (exec.c whole_import_probe_oom), with buffer device addresses enabled so lazy chunks can take
// over. Machines with more (an RTX with 16 GB or more of RAM) skip the probe and keep the device as before.
#define IMPORT_PROBE_BELOW (2 * HEAP_MAX)

// Whether one import of the whole heap fits its system memory heap (import_heap_room), from the physical device;
// *probe: it fits, but not by much (IMPORT_PROBE_BELOW), or LARECOMP_VK_SIM_HEAP_OOM=1 (the probe then fails).
static bool whole_import_fits(bool budget_ext, bool *probe) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT bp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 mp2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,
                                             .pNext = budget_ext ? &bp : NULL};
    vkGetPhysicalDeviceMemoryProperties2(g_vk.phys, &mp2);
    const VkPhysicalDeviceMemoryProperties *mp = &mp2.memoryProperties;
    ImportHeap h[VK_MAX_MEMORY_HEAPS] = {{0}};
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++) {
        h[i].size = mp->memoryHeaps[i].size;
        h[i].budget = budget_ext ? bp.heapBudget[i] : 0;
        h[i].device_local = (mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
    }
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
        if (mp->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) h[mp->memoryTypes[i].heapIndex].host_visible = true;
    uint64_t room = 0;
    int heap = import_heap_room(h, mp->memoryHeapCount, &room);
    const char *sim = getenv("LARECOMP_VK_SIM_HEAP_OOM");
    if (heap < 0 || room >= HEAP_MAX + IMPORT_MARGIN) {
        *probe = (heap >= 0 && room < IMPORT_PROBE_BELOW) || (sim && atoi(sim));
        return true;
    }
    LOG("[vk] guest heap: memory heap %d holds %llu MB (size %llu, budget %llu), one import needs %llu MB: "
        "imported in chunks as the game binds them\n", heap, (unsigned long long)(room >> 20),
        (unsigned long long)(h[heap].size >> 20), (unsigned long long)(h[heap].budget >> 20),
        (unsigned long long)((HEAP_MAX + IMPORT_MARGIN) >> 20));
    return false;
}

#ifdef __linux__
// Whether the guest heap is one block of driver memory (exec.c guest_heap_dmabuf): chosen here, once, from the physical
// device (heap_choice.h says how), and followed by both files. can_chunk: lazy chunks would work here instead.
static void heap_block_choose(bool can_chunk) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                       VK_MEMORY_PROPERTY_HOST_CACHED_BIT;  // (cached: the game's CPU work runs in it)
    HeapMemType types[VK_MAX_MEMORY_TYPES];
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        types[i].heap_size = mp.memoryHeaps[mp.memoryTypes[i].heapIndex].size;
        types[i].cached = (mp.memoryTypes[i].propertyFlags & want) == want;
    }
    const char *placed = getenv("LARECOMP_VK_HEAP_PLACED");
    HeapDmabufAsk ask = {
        .env_dmabuf = getenv("LARECOMP_VK_HEAP_DMABUF"), .env_lazy = getenv("LARECOMP_VK_GMEM_LAZY"),
        .no_gmem = getenv("LARECOMP_VK_NO_GMEM") != NULL, .radv = strstr(g_vk.props.deviceName, "RADV") != NULL,
        .can_map = g_vk.dmabuf || (g_vk.map_placed && (!placed || atoi(placed))), .can_chunk = can_chunk};
    HeapDmabufChoice c = heap_dmabuf_choose(types, mp.memoryTypeCount, HEAP_MAX, &ask);
    g_vk.heap_block = c.block;
    g_vk.heap_block_type = c.type;
    LOG("[vk] heap as driver memory: %s (%s): system memory heap %llu MB, guest heap %llu MB + margin %llu MB = %llu MB\n",
        c.block ? "on" : "off", c.why, (unsigned long long)(c.heap_size >> 20), (unsigned long long)(HEAP_MAX >> 20),
        (unsigned long long)(HEAP_DMABUF_MARGIN >> 20), (unsigned long long)(c.need >> 20));
}
#endif

// Whether the guest heap will be imported chunk by chunk (exec.c gmem_lazy): on a GPU whose storage buffers can't
// span the heap (maxStorageBufferRange < HEAP_MAX: Intel, 1 GB); where the system memory heap or its budget can't hold
// one import of the whole heap (whole_import_fits: 8 GB laptops, issue #205); and on RADV without the driver's block
// (heap_block_choose, above) - or LARECOMP_VK_GMEM_LAZY=1 (=0: never; a GPU with a short range then gets windows of one
// import, exec.c gmem_chunk_shift). Never with the block: chunks over it would never be imported (every shader access a
// miss, and the render thread remaking the chunk set each frame: 15 ms a frame on a ROG Ally). Decided before the device
// exists because the lazy import needs buffer device addresses, and on RADV enabling them puts every allocation on the
// driver's global BO list (amdgpu checks all of them each submission): a device that imports the heap another way
// shouldn't pay for that.
// *probe: one import is to be tried first (whole_import_fits), lazy chunks if it runs out of memory.
static bool lazy_heap_predicted(bool budget_ext, bool *probe) {
    *probe = false;
    if (g_vk.heap_block) return false;
    const char *e = getenv("LARECOMP_VK_GMEM_LAZY");
    if (e) return atoi(e) != 0;
    if (getenv("LARECOMP_VK_NO_GMEM")) return false;
    uint64_t lim = g_vk.props.limits.maxStorageBufferRange;
    if (lim && lim < HEAP_MAX) return true;  // (UHD 770 main pass: lazy 8.4 ms, 512 MB windows 8.5)
#ifdef _WIN32
    // The Windows AMD integrated driver accepts one import of the whole heap (the probe writes both ends) and then
    // faults a shader read of it: device lost, as soon as a save loads. Chunks stay inside the pages it maps.
    if (g_vk.props.vendorID == 0x1002 && g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
        return true;
#endif
    if (!whole_import_fits(budget_ext, probe)) return true;
    if (!strstr(g_vk.props.deviceName, "RADV")) return false;
    *probe = false;  // (RADV without the driver's block: lazy chunks, no probe)
    return true;
}
static atomic_bool ui_ready;
static VkDebugUtilsMessengerEXT messenger;
static void exit_after_shot(void);  // (UI thread section)

// ================================================================== instance / device
static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                               const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type, (void)user;
    static atomic_uint n;
    bool stop = sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT && getenv("LARECOMP_VK_VALIDATION_STOP");
    if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT &&
        (stop || atomic_fetch_add_explicit(&n, 1, memory_order_relaxed) < 500)) LOG("[vk] %s\n", d->pMessage);
    if (stop) {
        LOG("[vk] stopping at the first validation error\n");
        fflush(stderr);
        _Exit(EXIT_FAILURE);  // do not run GPU cleanup after the validation failure
    }
    return VK_FALSE;
}

// LARECOMP_VK_VALIDATION=1: Khronos validation layer (MSYS2 package vulkan-validation-layers)
// LARECOMP_VK_VALIDATION_STOP=1: require that layer and its callback, and exit nonzero on the first error.
static bool validating;  // the validation layer is on (validation_exit)
static void create_instance(void) {
    Uint32 n_sdl = 0;
    const char *const *sdl_ext = SDL_Vulkan_GetInstanceExtensions(&n_sdl);
    const char *ext[16];
    uint32_t n_ext = 0;
    for (Uint32 i = 0; i < n_sdl && n_ext < 13; i++) ext[n_ext++] = sdl_ext[i];
    {   // (SMRPG) HDR: the swapchain's HDR10 color space (before the debug extension: the fallback below drops the last
        // one if the validation layer is missing)
        uint32_t ne = 0;
        vkEnumerateInstanceExtensionProperties(NULL, &ne, NULL);
        VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep);
        vkEnumerateInstanceExtensionProperties(NULL, &ne, ep);
        for (uint32_t i = 0; i < ne; i++)
            if (!strcmp(ep[i].extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) {
                ext[n_ext++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
                g_vk.hdr_ext = true;
                break;
            }
        free(ep);
    }
    bool strict = getenv("LARECOMP_VK_VALIDATION_STOP") != NULL;
    bool validate = strict || getenv("LARECOMP_VK_VALIDATION") != NULL;
    if (validate) ext[n_ext++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "LARecomp",
                             .pEngineName = "LARecomp", .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                               .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext,
                               .enabledLayerCount = validate ? 1 : 0, .ppEnabledLayerNames = layers};
    // (SMRPG: through NVIDIA Streamline's proxy on NVIDIA GPUs, vk_sl.cpp; Vulkan's own everywhere else)
    VkResult r = vk_sl_create_instance(&ci, &g_vk.inst);
    if (r != VK_SUCCESS && validate) {
        if (strict) {
            LOG("[vk] cannot create an instance with required validation (%d)\n", r);
            fflush(stderr);
            _Exit(EXIT_FAILURE);
        }
        LOG("[vk] validation layer unavailable (%d); continuing without\n", r);
        ci.enabledLayerCount = 0;
        ci.enabledExtensionCount--;
        validate = false;
        r = vk_sl_create_instance(&ci, &g_vk.inst);
    }
    validating = validate;
    if (r != VK_SUCCESS) FATAL("vkCreateInstance: %d (is a Vulkan 1.3 driver installed?)\n", r);
    if (validate) {
        PFN_vkCreateDebugUtilsMessengerEXT f =
            (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_vk.inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            .pfnUserCallback = debug_cb};
        VkResult result = f ? f(g_vk.inst, &mi, NULL, &messenger) : VK_ERROR_EXTENSION_NOT_PRESENT;
        if (result != VK_SUCCESS && strict) {
            LOG("[vk] required validation callback unavailable (%d)\n", result);
            fflush(stderr);
            _Exit(EXIT_FAILURE);
        }
        if (result == VK_SUCCESS) LOG("[vk] validation enabled%s\n", strict ? " (stop on error)" : "");
    }
}

static bool has_ext(VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return true;
    return false;
}

// Discrete GPU first (LARECOMP_GPU=<index> picks one), needs Vulkan 1.3 and a queue that can present.
static void pick_device(void) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(g_vk.inst, &n, NULL);
    if (!n) FATAL("no Vulkan device\n");
    VkPhysicalDevice *pd = calloc(n, sizeof *pd);
    vkEnumeratePhysicalDevices(g_vk.inst, &n, pd);
    int want = getenv("LARECOMP_GPU") ? atoi(getenv("LARECOMP_GPU")) : -1, best = -1, best_score = -1;
    char old_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE] = "";  // the best GPU without Vulkan 1.3, for the message
    uint32_t old_api = 0;
    int old_score = -1;
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        LOG("[vk] gpu %u: %s (api %u.%u.%u)\n", i, p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
            VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (p.apiVersion < VK_API_VERSION_1_3) {
            if (score > old_score) {
                old_score = score, old_api = p.apiVersion;
                snprintf(old_name, sizeof old_name, "%s", p.deviceName);
            }
            continue;
        }
        if ((int)i == want) score = 100;
        if (score > best_score) { best_score = score; best = (int)i; }
    }
    if (best < 0) FATAL("no Vulkan 1.3 device: %s only offers Vulkan %u.%u\n", old_name,
                        VK_API_VERSION_MAJOR(old_api), VK_API_VERSION_MINOR(old_api));
    {   // the 1.3 functions come out of vulkan-1.dll itself (vk13_win.c): a 1.3 card with an older one stops here
        uint32_t loader = 0;
        vkEnumerateInstanceVersion(&loader);
        if (loader < VK_API_VERSION_1_3) FATAL("vulkan-1.dll is older than Vulkan 1.3: it offers Vulkan %u.%u\n",
                                                VK_API_VERSION_MAJOR(loader), VK_API_VERSION_MINOR(loader));
    }
    g_vk.phys = pd[best];
    free(pd);
    vkGetPhysicalDeviceProperties(g_vk.phys, &g_vk.props);
    vk_sl_physical(g_vk.inst, g_vk.phys, g_vk.props.vendorID);  // (SMRPG: NVIDIA Streamline, off if this GPU isn't NVIDIA's)
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, NULL);
    VkQueueFamilyProperties *qp = calloc(nq, sizeof *qp);
    vkGetPhysicalDeviceQueueFamilyProperties(g_vk.phys, &nq, qp);
    g_vk.qfam = UINT32_MAX;
    for (uint32_t i = 0; i < nq; i++) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, i, g_vk.surface, &present);
        if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && present) {
            g_vk.qfam = i, g_vk.ts_bits = qp[i].timestampValidBits;
            g_qfam_queues = qp[i].queueCount;
            break;
        }
    }
    free(qp);
    if (g_vk.qfam == UINT32_MAX) FATAL("no graphics+present queue\n");
    LOG("[vk] using %s\n", g_vk.props.deviceName);
    settings_resolve_defaults(g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    {   // (SMRPG) its video memory, the largest device-local heap (the menu's "Modest PC" question, runtime/ui/menu.mm)
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
        uint64_t vram = 0;
        for (uint32_t i = 0; i < mp.memoryHeapCount; i++)
            if ((mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && mp.memoryHeaps[i].size > vram)
                vram = mp.memoryHeaps[i].size;
        settings_note_gpu(g_vk.props.deviceName, vram);
    }
    // On by default on integrated GPUs only: lean usage and the SMAA stencil measured faster on an Intel UHD 770 and
    // slightly slower on an RTX 3080 Ti; skipping the per-frame target clears saved 3.7 ms on the UHD 770 (2x) with
    // identical images. LARECOMP_VK_LEAN_USAGE / LARECOMP_VK_SMAA_STENCIL / LARECOMP_NO_FRAME_CLEAR =0 / =1 override.
    bool igpu = g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    const char *e = getenv("LARECOMP_VK_LEAN_USAGE");
    g_vk.lean_usage = e && *e ? atoi(e) != 0 : igpu;
    e = getenv("LARECOMP_VK_SMAA_STENCIL");
    g_vk.smaa_stencil = e && *e ? atoi(e) != 0 : igpu;
    e = getenv("LARECOMP_NO_FRAME_CLEAR");
    g_vk.no_frame_clear = e && *e ? atoi(e) != 0 : igpu;
    LOG("[vk] lean usage %s, SMAA stencil %s, per-frame target clears %s (%s GPU)\n", g_vk.lean_usage ? "on" : "off",
        g_vk.smaa_stencil ? "on" : "off", g_vk.no_frame_clear ? "off" : "on", igpu ? "integrated" : "not an integrated");
}

static bool g_fault_ext;
// After VK_ERROR_DEVICE_LOST: the last GPU operations (exec.c, always recorded), the memory photo, and what the driver
// says faulted (VK_EXT_device_fault) - or that the driver does not offer it - into the log. Once: every place that
// finds the card lost comes here (submit, present, waits), and the first dump already says it all.
void vk_device_fault_report(void) {
    static int once;
    if (once++) return;
    { extern void vk_devlost_dump(void); vk_devlost_dump(); }
    vk_log_memory_failed("GPU lost");  // (SMRPG, issue #37: every place that finds it lost comes here, vk_completed_seq too)
    if (!g_fault_ext) {
        LOG("[vk] device fault: VK_EXT_device_fault not enabled (the driver does not offer it; no fault info)\n");
        return;
    }
    PFN_vkGetDeviceFaultInfoEXT get = (PFN_vkGetDeviceFaultInfoEXT)vkGetDeviceProcAddr(g_vk.dev, "vkGetDeviceFaultInfoEXT");
    if (!get) { LOG("[vk] device fault: VK_EXT_device_fault enabled but vkGetDeviceFaultInfoEXT not found\n"); return; }
    VkDeviceFaultCountsEXT c = {.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    VkResult gr = get(g_vk.dev, &c, NULL);
    if (gr != VK_SUCCESS) { LOG("[vk] device fault: no info (vkGetDeviceFaultInfoEXT returned %d)\n", gr); return; }
    VkDeviceFaultAddressInfoEXT addr[16];
    VkDeviceFaultVendorInfoEXT vend[16];
    if (c.addressInfoCount > 16) c.addressInfoCount = 16;
    if (c.vendorInfoCount > 16) c.vendorInfoCount = 16;
    c.vendorBinarySize = 0;
    VkDeviceFaultInfoEXT info = {.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT, .pAddressInfos = addr, .pVendorInfos = vend};
    gr = get(g_vk.dev, &c, &info);
    if (gr != VK_SUCCESS) { LOG("[vk] device fault: no info (vkGetDeviceFaultInfoEXT returned %d)\n", gr); return; }
    LOG("[vk] device fault: %s\n", info.description[0] ? info.description : "(no description from the driver)");
    static const char *const kind[] = {"none", "read invalid", "write invalid", "execute invalid", "ip unknown", "ip invalid", "ip valid"};
    for (uint32_t i = 0; i < c.addressInfoCount; i++)
        LOG("[vk]   address %s %#llx (precision %#llx)\n", addr[i].addressType < 7 ? kind[addr[i].addressType] : "?",
            (unsigned long long)addr[i].reportedAddress, (unsigned long long)addr[i].addressPrecision);
    for (uint32_t i = 0; i < c.vendorInfoCount; i++)
        LOG("[vk]   vendor: %s (code %#llx data %#llx)\n", vend[i].description, (unsigned long long)vend[i].vendorFaultCode,
            (unsigned long long)vend[i].vendorFaultData);
}

// (SMRPG, issue #37) Who holds it, in a few short lines after the heaps: the textures by kind and the upload ring, the
// settings that cost the most, and on Linux the machine's RAM and (AMD) what the kernel counts of VRAM and GTT, which
// every program shares. The textures are as the render thread counted them last (this may be another thread).
static void log_memory_owners(const char *why) {
    VkMemCount c;
    if (vk_textures_counted(&c)) {
        uint32_t rn, sn;
        uint64_t rb, sb;
        vk_ring_count(&rn, &rb, &sn, &sb);
        unsigned long long old = (plat_now_ns() - c.at_ns) / 1000000000ull;
        char ago[32] = "";
        if (old >= 5) snprintf(ago, sizeof ago, " (counted %llu s ago)", old);
        LOG("[vk] memory (%s) textures %llu MB (%llu could be evicted), GPU-drawn %llu MB, HD %llu MB, ring %u chunks %llu MB "
            "(%u in system memory, %llu MB)%s\n", why, (unsigned long long)(c.textures >> 20),
            (unsigned long long)(c.could_go >> 20), (unsigned long long)(c.drawn >> 20), (unsigned long long)(c.hd >> 20), rn,
            (unsigned long long)(rb >> 20), sn, (unsigned long long)(sb >> 20), ago);
        static const char *const stereo[] = {"off", "side by side", "over-under", "LeiaSR", "full side by side"};
        LOG("[vk] memory (%s) settings: 3D %s, resolution %ux%u, HD textures %s, dump textures %s\n", why,
            c.stereo >= 0 && c.stereo < 5 ? stereo[c.stereo] : "?", c.w, c.h, c.hd_on ? "on" : "off", c.dump_on ? "on" : "off");
    }
#ifdef __linux__
    char line[512];
    if (mem_info_line(line, sizeof line, "/proc", "/sys/class/drm")) LOG("[vk] memory (%s) system: %s\n", why, line);
#endif
}

// Each memory heap: its size, the driver's budget for this process (smaller when other programs hold that memory),
// this process's use and the part LAS Recomp allocated through VMA. Logged at start and when an allocation fails
// (issue #45: out of device memory on a 6 GB GTX 1060 - our own use, or other programs'?).
void vk_log_memory(const char *why) {
    if (!g_vk.vma) return;
    const VkPhysicalDeviceMemoryProperties *mp;
    vmaGetMemoryProperties(g_vk.vma, &mp);
    VmaBudget b[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(g_vk.vma, b);
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++)
        LOG("[vk] memory (%s) heap %u %s: %llu MB, budget %llu MB, in use %llu MB, ours %llu MB in %u allocations\n", why, i,
            mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? "device-local" : "system",
            (unsigned long long)(mp->memoryHeaps[i].size >> 20), (unsigned long long)(b[i].budget >> 20),
            (unsigned long long)(b[i].usage >> 20), (unsigned long long)(b[i].statistics.allocationBytes >> 20),
            b[i].statistics.allocationCount);
    log_memory_owners(why);
}

// (SMRPG, issue #37) A submission failed or the GPU is lost: the photo, once. A thread that finds out while it is being
// written waits here, so that its own FATAL doesn't end the process halfway through it.
void vk_log_memory_failed(const char *why) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static bool done;
    pthread_mutex_lock(&lock);
    if (!done) {
        done = true;
        vk_log_memory(why);
    }
    pthread_mutex_unlock(&lock);
}

// (SMRPG) The GPU's video memory: what this process uses and what the driver lets it have (its local heaps,
// VK_EXT_memory_budget); false without VMA. For the menu's meter (runtime/ui/perf_meter.c).
bool vk_vram_budget(uint64_t *usage, uint64_t *budget) {
    *usage = *budget = 0;
    if (!g_vk.vma) return false;
    const VkPhysicalDeviceMemoryProperties *mp;
    vmaGetMemoryProperties(g_vk.vma, &mp);
    VmaBudget b[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(g_vk.vma, b);
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++)
        if (mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) *usage += b[i].usage, *budget += b[i].budget;
    return *budget > 0;
}
// (SMRPG) As vk_vram_budget, but the free space inside VMA's blocks counts as available: VMA keeps a block while any
// allocation lives in it and fills its free space first, so freed textures barely lower the driver's usage figure.
// What textures.c's eviction measures against the budget.
bool vk_vram_pressure(uint64_t *used, uint64_t *budget) {
    *used = *budget = 0;
    if (!g_vk.vma) return false;
    const VkPhysicalDeviceMemoryProperties *mp;
    vmaGetMemoryProperties(g_vk.vma, &mp);
    VmaBudget b[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(g_vk.vma, b);
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++)
        if (mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            uint64_t slack = b[i].statistics.blockBytes - b[i].statistics.allocationBytes;
            *used += b[i].usage > slack ? b[i].usage - slack : 0;
            *budget += b[i].budget;
        }
    return *budget > 0;
}

// ---- pipeline cache file
#define PCACHE_FILE "cache/vk_pipelines.bin"
#define PCACHE_TAG "cache/vk_pipelines.bin.tag"
static size_t pcache_saved;  // bytes of the last save (or load)
void vk_pipeline_cache_save(void);

static void pipeline_cache_tag(char *out, size_t n) {
    char gpu[400], uuid[2 * VK_UUID_SIZE + 1];
    for (int i = 0; i < VK_UUID_SIZE; i++) snprintf(uuid + 2 * i, 3, "%02x", g_vk.props.pipelineCacheUUID[i]);
    snprintf(gpu, sizeof gpu, "%s, vendor %x device %x, driver %u, cache %s", g_vk.props.deviceName, g_vk.props.vendorID,
             g_vk.props.deviceID, g_vk.props.driverVersion, uuid);
    shader_cache_tag(out, n, gpu);
}

static void *pipeline_cache_saver(void *a) {  // every 3 minutes, when it grew
    (void)a;
    for (;;) {
        SDL_Delay(180000);
        if (rq_stopping()) break;  // (quitting: backend_quit saves it)
        vk_pipeline_cache_save();
    }
    return NULL;
}

static void create_device(void) {
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, NULL);
    VkExtensionProperties *ep = calloc(ne, sizeof *ep);
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, ep);
    const char *ext[56];  // (the FSR list below stops at 46; up to 6 more follow it)
    uint32_t n_ext = 0;
    ext[n_ext++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    g_vk.custom_border = has_ext(ep, ne, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    if (g_vk.custom_border) ext[n_ext++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
    g_vk.divisor = has_ext(ep, ne, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
    if (g_vk.divisor) ext[n_ext++] = VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME;
    g_vk.host_import = has_ext(ep, ne, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);  // guest heap as a GPU buffer (exec.c)
    if (g_vk.host_import) ext[n_ext++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    bool fault = has_ext(ep, ne, VK_EXT_DEVICE_FAULT_EXTENSION_NAME);  // device-lost diagnostics (vk_device_fault_report)
    if (fault) ext[n_ext++] = VK_EXT_DEVICE_FAULT_EXTENSION_NAME;
    g_fault_ext = fault;
    bool budget = has_ext(ep, ne, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);  // (real per-heap budgets: vk_log_memory)
    if (budget) ext[n_ext++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    g_vk.budget_ext = budget;  // (SMRPG: what the process uses, for the LSFG generation's impact panel)
#ifdef _WIN32
    // (SMRPG) stereoscopic 3D on LeiaSR displays (vk_leia.c): images shared with the Direct3D 11 device their weaver
    // runs on. Asked for only when LeiaSR display was the mode at startup - the saved setting (settings_load has
    // run by now) or LARECOMP_STEREO=3 forcing it: with the mode off or another 3D mode the device keeps exactly
    // main's extensions, and choosing LeiaSR in the menu once running falls back (vk_leia_status says to restart
    // the game) instead of having the extensions fetched here for everybody.
    const char *stereo_env = getenv("LARECOMP_STEREO");
    g_vk.d3d_wanted = g_settings.stereo_mode == STEREO_LEIA || (stereo_env && atoi(stereo_env) == STEREO_LEIA);
    g_vk.d3d_share = g_vk.d3d_wanted && has_ext(ep, ne, "VK_KHR_external_memory_win32");
    if (g_vk.d3d_share) ext[n_ext++] = "VK_KHR_external_memory_win32";
    // ... and its fence, so the weave waits for the frame on the GPU, not the CPU (vk_leia.c leia_fence)
    g_vk.d3d_fence = g_vk.d3d_share && has_ext(ep, ne, "VK_KHR_external_semaphore_win32");
    if (g_vk.d3d_fence) ext[n_ext++] = "VK_KHR_external_semaphore_win32";
    if (g_vk.d3d_wanted)  // (only when LeiaSR was asked for at startup: the line is not everybody's log noise)
        LOG("[leia] Direct3D sharing at startup: LeiaSR mode the saved/forced mode; VK_KHR_external_memory_win32 %s, "
            "VK_KHR_external_semaphore_win32 %s\n",
            g_vk.d3d_share ? "enabled" : "not enabled", g_vk.d3d_fence ? "enabled" : "not enabled");
#endif
    // pipeline-building features: logged below (issue #92); dynamic vertex input used, the library one only measured
    bool vids_ext = has_ext(ep, ne, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
    // extended dynamic state as an enabled feature (below: the states themselves are core in Vulkan 1.3)
    bool eds_ext = has_ext(ep, ne, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
#ifdef VK_EXT_graphics_pipeline_library
    bool gpl_ext = has_ext(ep, ne, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) &&
                   has_ext(ep, ne, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
#endif
#ifdef VK_EXT_extended_dynamic_state3
    bool eds3_ext = has_ext(ep, ne, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
#endif
#ifdef __linux__
    // the guest heap as driver memory mapped at HEAP_BASE (exec.c backend_guest_heap_prepare)
    g_vk.dmabuf = has_ext(ep, ne, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) &&
                  has_ext(ep, ne, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
    if (g_vk.dmabuf) {
        ext[n_ext++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
        ext[n_ext++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
    }
    // ... mapped there by the driver itself (its own DRM file, as every vkMapMemory), not through the dma-buf (issue #92)
    // (older Vulkan headers, e.g. a distro's, lack it: then the dma-buf mapping only)
#ifdef VK_EXT_map_memory_placed
    bool placed_ext = has_ext(ep, ne, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME) && has_ext(ep, ne, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME);
#endif
#endif
    // (SMRPG) AMD FSR (vulkan/vk_fsr.cpp, with its DLLs next to the executable): FSR 4 runs neural networks with
    // cooperative matrices (FP8 on RDNA 4), and its Vulkan backend looks up, by their suffixed names, functions of
    // extensions already promoted to Vulkan 1.2/1.3, which only exist under those names with the extension enabled. As
    // in the SDK's sample.
    extern bool vk_fsr_available(void);
    bool fsr = vk_fsr_available(), coop_ext = false, f8_ext = false;
    if (fsr) {
        coop_ext = has_ext(ep, ne, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
        if (coop_ext) ext[n_ext++] = VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME;
#ifdef VK_EXT_shader_float8
        f8_ext = has_ext(ep, ne, VK_EXT_SHADER_FLOAT8_EXTENSION_NAME);
        if (f8_ext) ext[n_ext++] = VK_EXT_SHADER_FLOAT8_EXTENSION_NAME;
#endif
        static const char *const promoted[] = {
            VK_KHR_SHADER_INTEGER_DOT_PRODUCT_EXTENSION_NAME, VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME,
            VK_KHR_8BIT_STORAGE_EXTENSION_NAME, VK_KHR_16BIT_STORAGE_EXTENSION_NAME, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME,
            VK_KHR_MAINTENANCE_4_EXTENSION_NAME, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,
            VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
            VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME};
        for (size_t i = 0; i < sizeof promoted / sizeof *promoted && n_ext < 46; i++) {
            bool dup = false;
            for (uint32_t k = 0; k < n_ext; k++) dup |= !strcmp(ext[k], promoted[i]);
            if (!dup && has_ext(ep, ne, promoted[i])) ext[n_ext++] = promoted[i];
        }
    }
    free(ep);

    // features the backend relies on (all present on current desktop drivers)
    VkPhysicalDeviceVulkan12Features have12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &have12};
    // (SMRPG, FSR) what the FSR SDK can use if the device has it
    VkPhysicalDeviceVulkan13Features have13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan11Features have11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR have_coop = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
#ifdef VK_EXT_shader_float8
    VkPhysicalDeviceShaderFloat8FeaturesEXT have_f8 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT};
#endif
    if (fsr) {
        have13.pNext = have.pNext, have.pNext = &have13;
        have11.pNext = have.pNext, have.pNext = &have11;
        if (coop_ext) have_coop.pNext = have.pNext, have.pNext = &have_coop;
#ifdef VK_EXT_shader_float8
        if (f8_ext) have_f8.pNext = have.pNext, have.pNext = &have_f8;
#endif
    }
#if defined(__linux__) && defined(VK_EXT_map_memory_placed)
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT have_placed = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
    if (placed_ext) have12.pNext = &have_placed;
#endif
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT have_vids = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    if (vids_ext) have_vids.pNext = have.pNext, have.pNext = &have_vids;
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT have_eds = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    if (eds_ext) have_eds.pNext = have.pNext, have.pNext = &have_eds;
#ifdef VK_EXT_graphics_pipeline_library
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT have_gpl = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
    if (gpl_ext) have_gpl.pNext = have.pNext, have.pNext = &have_gpl;
#endif
#ifdef VK_EXT_extended_dynamic_state3
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT have_eds3 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    if (eds3_ext) have_eds3.pNext = have.pNext, have.pNext = &have_eds3;
#endif
    vkGetPhysicalDeviceFeatures2(g_vk.phys, &have);
    {   // what the driver offers for building pipelines (one line, for #92 reports)
        VkPhysicalDeviceDriverProperties drv = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 pr = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drv};
        char gpl[96] = "no extension", eds3[160] = "no extension";
#ifdef VK_EXT_graphics_pipeline_library
        VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gplp = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
        if (gpl_ext) gplp.pNext = pr.pNext, pr.pNext = &gplp;
#else
        snprintf(gpl, sizeof gpl, "not in this build's headers");
#endif
#ifndef VK_EXT_extended_dynamic_state3
        snprintf(eds3, sizeof eds3, "not in this build's headers");
#endif
        vkGetPhysicalDeviceProperties2(g_vk.phys, &pr);
#ifdef VK_EXT_graphics_pipeline_library
        if (gpl_ext)
            snprintf(gpl, sizeof gpl, "%s (fast linking %s, independent interpolation decoration %s)",
                     have_gpl.graphicsPipelineLibrary ? "yes" : "no", gplp.graphicsPipelineLibraryFastLinking ? "yes" : "no",
                     gplp.graphicsPipelineLibraryIndependentInterpolationDecoration ? "yes" : "no");
#endif
#ifdef VK_EXT_extended_dynamic_state3
        if (eds3_ext)
            snprintf(eds3, sizeof eds3, "polygon mode %d, samples %d, alpha to coverage %d, blend enable %d, "
                     "blend equation %d, write mask %d", have_eds3.extendedDynamicState3PolygonMode,
                     have_eds3.extendedDynamicState3RasterizationSamples, have_eds3.extendedDynamicState3AlphaToCoverageEnable,
                     have_eds3.extendedDynamicState3ColorBlendEnable, have_eds3.extendedDynamicState3ColorBlendEquation,
                     have_eds3.extendedDynamicState3ColorWriteMask);
#endif
        LOG("[vk] driver %s %s; graphics pipeline library: %s; vertex input dynamic state: %s; extended dynamic state 3: %s\n",
            drv.driverName, drv.driverInfo, gpl, vids_ext ? (have_vids.vertexInputDynamicState ? "yes" : "no") : "no extension",
            eds3);
    }
    {   // subgroups, float controls and the demote / terminate features (issue #23: black specks on AMD Polaris)
        VkPhysicalDeviceVulkan13Properties p13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceVulkan12Properties p12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES, .pNext = &p13};
        VkPhysicalDeviceVulkan11Properties p11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, .pNext = &p12};
        VkPhysicalDeviceProperties2 pr = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p11};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &pr);
        VkPhysicalDeviceVulkan13Features l13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceVulkan12Features l12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &l13};
        VkPhysicalDeviceFeatures2 lf = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &l12};
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &lf);
        LOG("[vk] subgroup: size %u, stages %#x, operations %#x, quad operations in all stages %u; size range %u-%u, "
            "required size stages %#x\n", p11.subgroupSize, (unsigned)p11.subgroupSupportedStages,
            (unsigned)p11.subgroupSupportedOperations, (unsigned)p11.subgroupQuadOperationsInAllStages,
            p13.minSubgroupSize, p13.maxSubgroupSize, (unsigned)p13.requiredSubgroupSizeStages);
        LOG("[vk] float controls: denorm independence %d, rounding independence %d, signed zero / inf / nan preserve f32 %u, "
            "denorm preserve f32 %u, denorm flush to zero f32 %u; shaderFloat16 %u\n",
            (int)p12.denormBehaviorIndependence, (int)p12.roundingModeIndependence,
            (unsigned)p12.shaderSignedZeroInfNanPreserveFloat32, (unsigned)p12.shaderDenormPreserveFloat32,
            (unsigned)p12.shaderDenormFlushToZeroFloat32, (unsigned)l12.shaderFloat16);
        LOG("[vk] shader demote to helper invocation %u, terminate invocation %u; driver id %d, driver version %#x, "
            "conformance %u.%u.%u.%u\n", (unsigned)l13.shaderDemoteToHelperInvocation, (unsigned)l13.shaderTerminateInvocation,
            (int)p12.driverID, (unsigned)g_vk.props.driverVersion, (unsigned)p12.conformanceVersion.major,
            (unsigned)p12.conformanceVersion.minor, (unsigned)p12.conformanceVersion.subminor,
            (unsigned)p12.conformanceVersion.patch);
    }
    {   // dynamic vertex input (exec.c): fewer pipelines; LARECOMP_VK_DYN_VERTEX=0 keeps the layout in each pipeline
        const char *e = getenv("LARECOMP_VK_DYN_VERTEX");
        bool off = e && *e && !atoi(e);
        // Intel's frozen Windows driver for its older integrated GPUs (UHD 630, Ice Lake...: Vulkan 1.3.215 and older)
        // draws nothing with it - a black picture (#8, #357); LARECOMP_VK_DYN_VERTEX=1 still turns it on there
        bool intel_legacy = false;
#ifdef _WIN32
        intel_legacy = g_vk.props.vendorID == 0x8086 && g_vk.props.apiVersion <= VK_MAKE_API_VERSION(0, 1, 3, 215);
#endif
        if (intel_legacy && !(e && *e)) off = true;
        g_vk.vids = vids_ext && have_vids.vertexInputDynamicState && !off;
        if (g_vk.vids) ext[n_ext++] = VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME;
        else LOG("[vk] vertex input: in each pipeline (%s)\n",
                 intel_legacy && !(e && *e) ? "Intel's older Windows driver: drew nothing with it" :
                 off ? "LARECOMP_VK_DYN_VERTEX=0" :
                 !vids_ext ? "no VK_EXT_vertex_input_dynamic_state" : "vertexInputDynamicState not supported");
    }
#ifdef VK_EXT_graphics_pipeline_library
    {   // LARECOMP_VK_GPL_PROBE=1: library builds timed after shader preparation (exec.c gpl_probe); nothing else uses it
        const char *e = getenv("LARECOMP_VK_GPL_PROBE");
        if (e && atoi(e)) {
            g_vk.gpl_probe = gpl_ext && have_gpl.graphicsPipelineLibrary;
            if (g_vk.gpl_probe) {
                ext[n_ext++] = VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME;
                ext[n_ext++] = VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME;
            } else LOG("[gpl] probe: the driver has no graphics pipeline library; skipped\n");
        }
    }
#else
    if (getenv("LARECOMP_VK_GPL_PROBE") && atoi(getenv("LARECOMP_VK_GPL_PROBE"))) LOG("[gpl] probe: this build's Vulkan headers have no graphics pipeline library; skipped\n");
#endif
#if defined(__linux__) && defined(VK_EXT_map_memory_placed)
    have12.pNext = NULL;
    g_vk.map_placed = placed_ext && have_placed.memoryMapPlaced;
    g_vk.unmap_reserve = g_vk.map_placed && have_placed.memoryUnmapReserve;
    if (g_vk.map_placed) {
        ext[n_ext++] = VK_KHR_MAP_MEMORY_2_EXTENSION_NAME;
        ext[n_ext++] = VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME;
    }
#endif
    bool probe;
    g_vk.ssbo_chunks = have.features.fragmentStoresAndAtomics && have.features.vertexPipelineStoresAndAtomics &&
                       have.features.robustBufferAccess;
#ifdef __linux__
    const char *cm = getenv("LARECOMP_VK_GMEM_CHUNK_MB");  // (=0: no chunks, exec.c gmem_chunk_decide)
    heap_block_choose(g_vk.host_import && have12.bufferDeviceAddress && g_vk.ssbo_chunks && !(cm && !strtoull(cm, NULL, 10)));
#endif
    g_vk.lazy_heap = lazy_heap_predicted(budget, &probe);
    g_vk.heap_probe = !g_vk.lazy_heap && probe && g_vk.host_import && have12.bufferDeviceAddress;
    g_vk.bda = (g_vk.lazy_heap || g_vk.heap_probe) && have12.bufferDeviceAddress;
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT div = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT,
        .vertexAttributeInstanceRateDivisor = VK_TRUE, .vertexAttributeInstanceRateZeroDivisor = VK_FALSE};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT cbc = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT, .customBorderColors = VK_TRUE,
        .customBorderColorWithoutFormat = VK_TRUE, .pNext = g_vk.divisor ? &div : NULL};
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .dynamicRendering = VK_TRUE, .synchronization2 = VK_TRUE,
                                            .shaderDemoteToHelperInvocation = VK_TRUE, .shaderTerminateInvocation = VK_TRUE,
                                            .maintenance4 = VK_TRUE,
                                            .pNext = g_vk.custom_border ? (void *)&cbc : g_vk.divisor ? (void *)&div : NULL};
    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                            .timelineSemaphore = VK_TRUE, .shaderInt8 = VK_TRUE, .samplerMirrorClampToEdge = VK_TRUE,
                                            .uniformAndStorageBuffer8BitAccess = VK_TRUE, .storageBuffer8BitAccess = VK_TRUE,
                                            .scalarBlockLayout = VK_TRUE, .bufferDeviceAddress = g_vk.bda, .pNext = &f13};
    VkPhysicalDeviceVulkan11Features f11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                                            .storageBuffer16BitAccess = VK_TRUE, .pNext = &f12};
    VkPhysicalDeviceFaultFeaturesEXT ff = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT, .deviceFault = VK_TRUE,
                                           .pNext = &f11};
    VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = fault ? (void *)&ff : (void *)&f11};
#if defined(__linux__) && defined(VK_EXT_map_memory_placed)
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT,
                                                         .memoryMapPlaced = VK_TRUE, .memoryUnmapReserve = g_vk.unmap_reserve,
                                                         .pNext = f.pNext};
    if (g_vk.map_placed) f.pNext = &placed;
#endif
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT en_vids = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT, .vertexInputDynamicState = VK_TRUE};
    if (g_vk.vids) en_vids.pNext = f.pNext, f.pNext = &en_vids;
    // RADV in Mesa 26.3.0 and 26.3.1 (Mesa issue 16948; fixed in 26.3.2) crashes in the first draw whose fragment shader
    // writes depth while the depth test enable is dynamic (all our pipelines, exec.c DYN), unless the device was created
    // with extendedDynamicState, graphics pipeline library, shader objects or some of extended dynamic state 3: only
    // those set up its fragment shader epilog cache. Seen on a ROG Ally (Bazzite, Mesa 26.3.1-2.fc45: SIGSEGV in
    // radv_shader_part_cache_get from radv_CmdDrawIndexed, before the first picture) and in issue #7 (RX 9060 XT, Arch,
    // 26.3.1). The states it covers are already core in Vulkan 1.3 and used as such, so turning the feature on changes
    // nothing else: on for every driver that has the extension. LARECOMP_VK_EDS=0 leaves it off.
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT en_eds = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, .extendedDynamicState = VK_TRUE};
    {
        const char *e = getenv("LARECOMP_VK_EDS");
        bool on = eds_ext && have_eds.extendedDynamicState && !(e && *e && !atoi(e));
        if (on) {
            ext[n_ext++] = VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME;
            en_eds.pNext = f.pNext, f.pNext = &en_eds;
        }
        LOG("[vk] extended dynamic state feature: %s\n", on ? "on" : e && *e && !atoi(e) ? "off (LARECOMP_VK_EDS=0)" :
            !eds_ext ? "off (no VK_EXT_extended_dynamic_state)" : "off (not supported)");
    }
#ifdef VK_EXT_graphics_pipeline_library
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT en_gpl = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT, .graphicsPipelineLibrary = VK_TRUE};
    if (g_vk.gpl_probe) en_gpl.pNext = f.pNext, f.pNext = &en_gpl;
#endif
    VkPhysicalDeviceFeatures *b = &f.features, *h = &have.features;
    b->independentBlend = h->independentBlend;
    b->dualSrcBlend = h->dualSrcBlend;
    b->fillModeNonSolid = h->fillModeNonSolid;
    b->samplerAnisotropy = h->samplerAnisotropy;
    b->textureCompressionBC = h->textureCompressionBC;
    b->shaderInt64 = h->shaderInt64;
    b->depthBiasClamp = h->depthBiasClamp;
    b->depthClamp = h->depthClamp;
    b->largePoints = h->largePoints;
    b->wideLines = h->wideLines;
    b->imageCubeArray = h->imageCubeArray;
    b->sampleRateShading = h->sampleRateShading;
    b->fragmentStoresAndAtomics = h->fragmentStoresAndAtomics;
    b->vertexPipelineStoresAndAtomics = h->vertexPipelineStoresAndAtomics;
    b->robustBufferAccess = h->robustBufferAccess;  // guest shaders index cbufs freely: keep OOB reads harmless
    b->shaderClipDistance = h->shaderClipDistance;
    {   // (SMRPG) Lossless Scaling frame generation (vk_lsfg.c) runs on this device: its shaders (from DXBC, through
        // DXVK's translator) need this, the way the lsfg-vk layer adds it to games; if the GPU has it (nothing changes
        // for the other shaders)
        b->shaderStorageImageExtendedFormats = h->shaderStorageImageExtendedFormats;
        b->shaderStorageImageReadWithoutFormat = h->shaderStorageImageReadWithoutFormat;
        b->shaderStorageImageWriteWithoutFormat = h->shaderStorageImageWriteWithoutFormat;
        b->shaderInt16 = h->shaderInt16;
        f12.shaderFloat16 = have12.shaderFloat16;
        f12.vulkanMemoryModel = have12.vulkanMemoryModel;
        f12.vulkanMemoryModelDeviceScope = have12.vulkanMemoryModelDeviceScope;
        g_vk.lsfg_features = h->shaderStorageImageExtendedFormats && h->shaderStorageImageReadWithoutFormat &&
                             h->shaderStorageImageWriteWithoutFormat && have12.vulkanMemoryModel;
    }
    if (!h->shaderInt64) LOG("[vk] warning: no shaderInt64 (64-bit address math in shaders)\n");
    // (SMRPG) AMD FSR: what its backend can use, if the device has it
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR en_coop = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
#ifdef VK_EXT_shader_float8
    VkPhysicalDeviceShaderFloat8FeaturesEXT en_f8 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT};
#endif
    if (fsr) {
        b->shaderInt16 = h->shaderInt16;
        b->shaderImageGatherExtended = h->shaderImageGatherExtended;
        b->shaderStorageImageReadWithoutFormat = h->shaderStorageImageReadWithoutFormat;
        b->shaderStorageImageWriteWithoutFormat = h->shaderStorageImageWriteWithoutFormat;
        f12.shaderFloat16 = have12.shaderFloat16;
        f12.storagePushConstant8 = have12.storagePushConstant8;
        f11.uniformAndStorageBuffer16BitAccess = have11.uniformAndStorageBuffer16BitAccess;
        f11.storagePushConstant16 = have11.storagePushConstant16;
        f13.subgroupSizeControl = have13.subgroupSizeControl;
        f13.computeFullSubgroups = have13.computeFullSubgroups;
        f13.shaderIntegerDotProduct = have13.shaderIntegerDotProduct;
        if (coop_ext && have_coop.cooperativeMatrix) {
            en_coop.cooperativeMatrix = VK_TRUE;
            en_coop.pNext = f.pNext, f.pNext = &en_coop;
        }
#ifdef VK_EXT_shader_float8
        if (f8_ext && have_f8.shaderFloat8) {
            en_f8.shaderFloat8 = VK_TRUE;
            en_f8.shaderFloat8CooperativeMatrix = have_f8.shaderFloat8CooperativeMatrix;
            en_f8.pNext = f.pNext, f.pNext = &en_f8;
        }
        LOG("[vk] AMD FSR next to the executable: cooperative matrices %d, float8 %d (cooperative %d), float16 %d, "
            "integer dot product %d\n", (int)en_coop.cooperativeMatrix, (int)en_f8.shaderFloat8,
            (int)en_f8.shaderFloat8CooperativeMatrix, (int)f12.shaderFloat16, (int)f13.shaderIntegerDotProduct);
#else
        LOG("[vk] AMD FSR next to the executable: cooperative matrices %d, float16 %d (no VK_EXT_shader_float8 in the "
            "headers)\n", (int)en_coop.cooperativeMatrix, (int)f12.shaderFloat16);
#endif
    }
    // (SMRPG) AMD frame generation (vk_fg.cpp) presents on a second queue of the graphics family and acquires on a
    // third (with only two, the same one); without its DLL, a single queue as usual
    static const float prio[3] = {1.0f, 1.0f, 1.0f};
    uint32_t nq = vk_fg_queue_count() < g_qfam_queues ? vk_fg_queue_count() : g_qfam_queues;
    if (nq < 1) nq = 1;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_vk.qfam,
                                  .queueCount = nq, .pQueuePriorities = prio};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f, .queueCreateInfoCount = 1,
                             .pQueueCreateInfos = &qi, .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext};
    VK_CHECK(vk_sl_create_device(g_vk.phys, &di, &g_vk.dev));  // (SMRPG: Streamline adds what its features need)
    vkGetDeviceQueue(g_vk.dev, g_vk.qfam, 0, &g_vk.queue);
    {
        VkQueue present = VK_NULL_HANDLE, acquire = VK_NULL_HANDLE;
        if (nq >= 2) {
            vkGetDeviceQueue(g_vk.dev, g_vk.qfam, 1, &present);
            vkGetDeviceQueue(g_vk.dev, g_vk.qfam, nq - 1, &acquire);
        }
        vk_fg_queues(g_vk.queue, g_vk.qfam, present, acquire);
        vk_fsr_set_queue(g_vk.queue);
        vk_sl_device_ready(g_vk.dev, g_vk.queue);  // (SMRPG: DLSS, DLSS-G and Reflex on this device)
        if (vk_fg_dll()) LOG("[vk] queues in the graphics family: %u of %u (AMD frame generation: %s)\n", nq, g_qfam_queues,
                             nq < 2 ? "no, there is no second queue"
                             : vk_fg_layer_blocks() ? "no, Mirillis Action!'s Vulkan layer is loaded" : "possible");
    }
    if (g_vk.vids) {
        g_vk.set_vertex_input = (PFN_vkCmdSetVertexInputEXT)vkGetDeviceProcAddr(g_vk.dev, "vkCmdSetVertexInputEXT");
        if (!g_vk.set_vertex_input) g_vk.vids = false;
        LOG("[vk] vertex input: %s\n", g_vk.vids ? "dynamic (VK_EXT_vertex_input_dynamic_state)" :
            "in each pipeline (vkCmdSetVertexInputEXT missing)");
    }

    VmaAllocatorCreateInfo ai = {.physicalDevice = g_vk.phys, .device = g_vk.dev, .instance = g_vk.inst,
                                 .vulkanApiVersion = VK_API_VERSION_1_3,
                                 .flags = budget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0};
    VK_CHECK(vmaCreateAllocator(&ai, &g_vk.vma));
    vk_log_memory("start");

    VkSemaphoreTypeCreateInfo st = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE, .initialValue = 0};
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &st};
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &g_vk.timeline));
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.qfam};
    VK_CHECK(vkCreateCommandPool(g_vk.dev, &pi, NULL, &g_vk.pool));

    // pipeline cache: cache/vk_pipelines.bin (written by vk_pipeline_cache_save), used only with its tag
    // (vk_pipelines.bin.tag: this build, the translator, the GPU and its driver - another one starts it empty)
    char tag[512];
    pipeline_cache_tag(tag, sizeof tag);
    size_t sz = 0;
    void *data = NULL;
    FILE *fp = shader_cache_tag_ok(PCACHE_TAG, tag) ? fopen(PCACHE_FILE, "rb") : NULL;
    if (!fp && !access(PCACHE_FILE, F_OK)) LOG("[vk] pipeline cache from another build / GPU / driver: starting a new one\n");
    if (fp) {
        fseek(fp, 0, SEEK_END);
        sz = (size_t)ftell(fp);
        fseek(fp, 0, SEEK_SET);
        data = malloc(sz);
        if (fread(data, 1, sz, fp) != sz) sz = 0;
        fclose(fp);
    }
    VkPipelineCacheCreateInfo pc = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = sz,
                                    .pInitialData = data};
    if (vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache) != VK_SUCCESS) {
        pc.initialDataSize = 0;
        VK_CHECK(vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache));
    }
    free(data);
    if (pc.initialDataSize) LOG("[vk] pipeline cache: loaded %zu bytes\n", pc.initialDataSize);
    pcache_saved = pc.initialDataSize;
    pthread_t t;  // (kept every few minutes while it grows, not only at a clean exit)
    pthread_create(&t, NULL, pipeline_cache_saver, NULL);
    pthread_detach(t);
}

// Saved atomically (temp file + rename: a crash mid-write leaves the previous one), with its tag; one save at a time
void vk_pipeline_cache_save(void) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    size_t sz = 0;
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, NULL) == VK_SUCCESS && sz && sz != pcache_saved) {
        void *data = malloc(sz);
        if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, data) == VK_SUCCESS && shader_cache_write(PCACHE_FILE, data, sz)) {
            char tag[512];
            pipeline_cache_tag(tag, sizeof tag);
            if (!shader_cache_tag_ok(PCACHE_TAG, tag)) shader_cache_tag_write(PCACHE_TAG, tag);
            pcache_saved = sz;
            LOG("[vk] pipeline cache: saved %zu bytes\n", sz);
        }
        free(data);
    }
    pthread_mutex_unlock(&lock);
}

// ================================================================== swapchain
// (SMRPG) the window without the runtime menu, for frame generation (further down, next to win_image)
typedef struct { VkImage img; VmaAllocation mem; VkImageView view; VkFormat fmt; VkExtent2D ext; } HudImg;
static HudImg hud_out;  // (in the swapchain's format)
static HudImg st_ui;    // (SMRPG, stereoscopic 3D: stereo_present) the runtime's menu and overlays, in the window's size
static void hud_free(HudImg *h);
void vk_frame_suspend(void);
void vk_frame_resume(void);

// (SMRPG) NVIDIA DLSS Frame Generation (vk_sl.cpp): wanted with the setting on and NVIDIA DLSS as anti-aliasing, on a
// GPU that runs it. The swapchain is made with it loaded (Streamline's), or without it when not wanted: loaded, every
// frame goes through its own swapchain even while it generates nothing (its guide, section 18).
bool vk_sl_fg_wanted(void) {
    if (stereo_on()) return false;  // (stereoscopic 3D: as fg_wanted)
    return g_settings.framegen && g_settings.antialias == AA_DLSS && vk_sl_fg_available();
}

// (SMRPG) AMD frame generation (vk_fg.cpp): wanted with the setting on, AMD FSR as anti-aliasing, its DLLs and the SDK
// loaded (vk_fsr_init, once); the window's swapchain is then AMD's (create_swapchain).
static bool fg_wanted(void) {
    if (stereo_on()) return false;  // (stereoscopic 3D: the window holds two pictures, and FSR is off - exec.c fsr_enabled)
    if (!g_settings.framegen || g_settings.antialias != AA_FSR || !vk_fg_dll()) return false;
    static int sdk = -1;
    if (sdk < 0) sdk = vk_fsr_init(g_vk.phys, g_vk.dev, vkGetDeviceProcAddr);
    return sdk > 0 && vk_fg_usable();
}

// (SMRPG) Lossless Scaling frame generation (vk_lsfg.c): whether it is in use, and how many extra swapchain images; and
// its pending real frame (it presents it one frame later), presented before the swapchain is recreated or dropped
bool vk_lsfg_wanted(void);
uint32_t vk_lsfg_extra_images(void);
void vk_lsfg_drop_pending(void);
// (SMRPG) the refresh rate of the window's display now, cached once per frame (60 if unknown)
static volatile float g_display_hz_cache = 0.0f;
// (SMRPG) the display's refresh rate, cached; returned by vk_display_hz_cached, or 0 before the first frame
float vk_display_hz_cached(void) {
    return g_display_hz_cache;
}
// (SMRPG, vk_lsfg.c) the refresh rate of the window's display now (60 if unknown)
// This still calls SDL from whichever thread it runs on; the cached version is used by settings_fps_limit.
float vk_display_hz(void) {
    const SDL_DisplayMode *dm = window ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window)) : NULL;
    return dm && dm->refresh_rate > 1 ? dm->refresh_rate : 60.0f;
}
// (SMRPG) why the swapchain's present mode was chosen (the log line in create_swapchain); filled by present_mode
static const char *g_present_why;
static VkPresentModeKHR present_mode(void) {
    // MAILBOX by default: the game paces itself (vi.c's emulated 60 Hz vsync), and with FIFO every submission queued
    // behind the one waiting for a window image, so the game's fence waits followed the presentation engine: a
    // throttled / captured / busy compositor slowed the whole game (4-21 fps with the GPU mostly idle; mailbox: 60). No
    // tearing. LARECOMP_VK_PRESENT=fifo|immediate|mailbox to choose.
    // (SMRPG) With Lossless Scaling frame generation, FIFO: each image (the generated ones and the real one) gets one
    // refresh; in MAILBOX the next one would replace the previous one (vk_lsfg.c). With V-sync on, FIFO too: frames are
    // locked to the display's refresh rate (an FPS limit above it is capped at it; the game still paces itself in vi.c,
    // so the two clocks just drift a frame apart at worst, like Metal's always-on display sync). The env still wins.
    if (g_vk.sc_lsfg) { g_present_why = " (Lossless Scaling)"; return VK_PRESENT_MODE_FIFO_KHR; }
    const char *e = getenv("LARECOMP_VK_PRESENT");
    bool vsync = !e && g_settings.vsync;
    VkPresentModeKHR want = e ? (!strcmp(e, "mailbox") ? VK_PRESENT_MODE_MAILBOX_KHR
                               : !strcmp(e, "immediate") ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_FIFO_KHR)
                              : vsync ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
    g_present_why = e ? " (LARECOMP_VK_PRESENT)" : vsync ? " (V-sync on)" : "";
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, NULL);
    VkPresentModeKHR m[16];
    if (n > 16) n = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, m);
    for (uint32_t i = 0; i < n; i++) if (m[i] == want) return want;
    if (want == VK_PRESENT_MODE_MAILBOX_KHR) g_present_why = " (no MAILBOX on this driver)";  // (FIFO fallback)
    return VK_PRESENT_MODE_FIFO_KHR;
}

static void create_swapchain(void) {
    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps));
    int w, h;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    VkExtent2D ext = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : (VkExtent2D){(uint32_t)w, (uint32_t)h};
    if (!ext.width || !ext.height) return;  // minimised
    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, NULL);
    VkSurfaceFormatKHR fmts[64];
    if (nf > 64) nf = 64;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, fmts);
    // scanout shows the bytes the game wrote (see the raw views in the present pass): a UNORM swapchain like Metal's
    VkSurfaceFormatKHR sf = fmts[0];
    for (uint32_t i = 0; i < nf; i++)
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { sf = fmts[i]; break; }
    if (!g_vk.win_format) g_vk.win_format = sf.format;  // (SMRPG: the SDR format the window is drawn in, for good)
    // (SMRPG) HDR10: A2B10G10R10 / A2R10G10B10 with ST2084 (PQ), if requested and the display offers it (Windows: "Use
    // HDR")
    g_vk.hdr_wanted = g_settings.hdr;
    bool hdr = false;
    if (g_settings.hdr && g_vk.hdr_ext) {  // (A2B10G10R10 first: AMD frame generation doesn't take the other one)
        for (int pass = 0; pass < 2 && !hdr; pass++)
            for (uint32_t i = 0; i < nf && !hdr; i++)
                if (fmts[i].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT &&
                    fmts[i].format == (pass ? VK_FORMAT_A2R10G10B10_UNORM_PACK32 : VK_FORMAT_A2B10G10R10_UNORM_PACK32))
                    sf = fmts[i], hdr = true;
    }
    if (g_settings.hdr && !hdr) {
        static int told;
        if (!told++) LOG("[vk] HDR requested, but the display offers no HDR10%s: SDR image\n",
                         g_vk.hdr_ext ? " (turn on \"Use HDR\" in the Windows display settings)" : " (no "
                                                                                                            "VK_EXT_swapchain_colorspace)");
    }
    // (SMRPG: with Lossless Scaling frame generation, one more image per generated frame - acquired after the real one
    // - and another for the real one, which is presented one frame later: vk_lsfg.c)
    g_vk.sc_lsfg = vk_lsfg_wanted();
    g_vk.sc_lsfg_extra = g_vk.sc_lsfg ? vk_lsfg_extra_images() : 0;
    uint32_t count = caps.minImageCount + 1 + g_vk.sc_lsfg_extra;
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    if (count > VK_SC_MAX - 4) count = VK_SC_MAX - 4;  // (room in the tables for any the system adds)
    VkSwapchainKHR old = g_vk.swapchain;
    VkSwapchainCreateInfoKHR ci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = g_vk.surface, .minImageCount = count,
        .imageFormat = sf.format, .imageColorSpace = sf.colorSpace, .imageExtent = ext, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = present_mode(), .clipped = VK_TRUE,
        .oldSwapchain = old};
    // (the previous swapchain's image views, before it goes; the GPU is idle: recreate_swapchain waited)
    for (uint32_t i = 0; i < g_vk.sc_count; i++) vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL);
    hud_free(&hud_out);  // (SMRPG: the window without the menu, in the swapchain's size and format)
    hud_free(&st_ui);    // (SMRPG: stereoscopic 3D, the menu's image - the same size)
    g_vk.sc_count = 0;
    // (SMRPG) NVIDIA Streamline (vk_sl.cpp): its swapchain goes before another is made, with DLSS-G off (with it loaded,
    // its own swapchain holds the surface); DLSS-G is then loaded or unloaded for the next one
    if (vk_sl_on() && !vk_fg_active() && old) {
        vk_sl_fg_off();
        vk_sc_destroy(old);
        old = VK_NULL_HANDLE, ci.oldSwapchain = VK_NULL_HANDLE, g_vk.swapchain = VK_NULL_HANDLE;
    }
    // (SMRPG) with frame generation, AMD's swapchain (vk_fg.cpp): the same one recreated in place; going from Vulkan's
    // to AMD's, Vulkan's goes first (a surface takes only one). If AMD's fails, Vulkan's.
    bool fg = fg_wanted();
    VkResult sr = VK_ERROR_FEATURE_NOT_PRESENT;
    if (vk_fg_active()) {
        vk_fg_destroy_swapchain(old);  // (only notes it: it is recreated in place, or vk_fg_release destroys it)
        old = VK_NULL_HANDLE, ci.oldSwapchain = VK_NULL_HANDLE, g_vk.swapchain = VK_NULL_HANDLE;
        if (fg) sr = vk_fg_create_swapchain(&ci, &g_vk.swapchain);
        else vk_fg_release();
    } else if (fg) {
        if (old) vk_sc_destroy(old);
        old = VK_NULL_HANDLE, ci.oldSwapchain = VK_NULL_HANDLE, g_vk.swapchain = VK_NULL_HANDLE;
        sr = vk_fg_create_swapchain(&ci, &g_vk.swapchain);
    }
    if (sr != VK_SUCCESS) {
        if (vk_fg_active()) vk_fg_release();
        vk_sl_fg_set_loaded(vk_sl_fg_wanted());  // (SMRPG: with Streamline on, no swapchain exists at this point)
        VK_CHECK(vk_sc_create(&ci, &g_vk.swapchain));
    } else {
        vk_sl_fg_set_loaded(false);  // (SMRPG: AMD's swapchain, without DLSS-G)
    }
    static const char *const modes[] = {"immediate", "mailbox", "fifo", "fifo-relaxed"};
    LOG("[vk] present mode: %s%s\n", ci.presentMode < 4 ? modes[ci.presentMode] : "other present mode", g_present_why ? g_present_why : "");
    LOG("[vk] swapchain %ux%u, %u images, %s%s\n", ext.width, ext.height, count,
        ci.presentMode < 4 ? modes[ci.presentMode] : "other present mode",
        vk_fg_active() ? " (AMD's, with frame generation)" : vk_sl_fg_loaded() ? " (NVIDIA DLSS Frame Generation's)" :
        vk_sl_on() ? " (through NVIDIA Streamline)" : "");
    if (old) vk_sc_destroy(old);
    g_vk.sc_format = sf.format;
    g_vk.sc_extent = ext;
    g_vk.sc_vsync = g_settings.vsync;  // (SMRPG: what this swapchain was made with; vk_frame_begin sees a menu change)
    // (SMRPG) cache the display's refresh rate when the swapchain is created/recreated
    g_display_hz_cache = vk_display_hz();
    g_vk.hdr_active = hdr;
    // (SMRPG) the intermediate HDR image (the window is drawn into it, in win_format), the size of the swapchain
    if (g_vk.hdr_img && (!hdr || g_vk.hdr_extent.width != ext.width || g_vk.hdr_extent.height != ext.height)) {
        vkDestroyImageView(g_vk.dev, g_vk.hdr_view, NULL);
        vmaDestroyImage(g_vk.vma, g_vk.hdr_img, g_vk.hdr_mem);  // (the queue is idle: recreate_swapchain waited)
        g_vk.hdr_img = VK_NULL_HANDLE, g_vk.hdr_view = VK_NULL_HANDLE, g_vk.hdr_mem = NULL;
    }
    if (hdr && !g_vk.hdr_img) {
        VkImageCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                .format = g_vk.win_format, .extent = {ext.width, ext.height, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateImage(g_vk.vma, &ic, &ai, &g_vk.hdr_img, &g_vk.hdr_mem, NULL));
        VkImageViewCreateInfo vc = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_vk.hdr_img,
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = g_vk.win_format,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VK_CHECK(vkCreateImageView(g_vk.dev, &vc, NULL, &g_vk.hdr_view));
        g_vk.hdr_extent = ext;
        LOG("[vk] HDR10 (PQ) active: %s, %ux%u\n", sf.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ? "A2B10G10R10" : "A2R10G10B10",
            ext.width, ext.height);
    }
    g_vk.sc_count = VK_SC_MAX;  // (SMRPG: the swapchain may come with more images than requested: up to VK_SC_MAX)
    if (vk_fg_active()) vk_fg_get_images(g_vk.swapchain, &g_vk.sc_count, g_vk.sc_images);
    else vk_sc_images(g_vk.swapchain, &g_vk.sc_count, g_vk.sc_images);
    for (uint32_t i = 0; i < g_vk.sc_count; i++) {
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_vk.sc_images[i],
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = sf.format,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VK_CHECK(vkCreateImageView(g_vk.dev, &vi, NULL, &g_vk.sc_views[i]));
    }
}

static void recreate_swapchain(void) {
    rec_drain();  // (every queued present and submission made: the queue is idle for the wait)
    vk_lsfg_drop_pending();  // (SMRPG: the real frame Lossless Scaling generation left for later, on the old swapchain)
    vk_fg_wait_presents();  // (SMRPG: and the presents of AMD's swapchain, which go to its queue from its own threads)
    vk_device_wait_idle();  // (SMRPG: Streamline's proxy with it on: DLSS-G's presents too)
    create_swapchain();
}

// Time this thread spends waiting here - for a frame slot's GPU work, a window image, the presentation engine -
// counts as idle for the frame pacer (pace.c), like the game's own waits: in FIFO (exclusive fullscreen
// on Windows offers no mailbox) acquire / present block until the display's refresh, and counted as busy that made
// every frame look ~16.6 ms: the game's 30 fps mode outdoors on a fast GPU (issue #44). GPU-bound frames still show
// in the game's GPU counters.
extern __thread uint64_t g_blocked_ns;  // kernel.c
#define WAITING(x) do { uint64_t w0_ = plat_now_ns(); rq_watch(#x, 0); x; rq_watch(NULL, 0); g_blocked_ns += plat_now_ns() - w0_; } while (0)
// the same, also counted by place (dynamic resolution's log / LARECOMP_VK_PROF: 0 frame slot, 1 acquire, 2 present)
uint64_t g_vk_frame_waits[4];
#define WAITING_AT(i, x) do { uint64_t w0_ = plat_now_ns(); rq_watch(#x, 0); x; rq_watch(NULL, 0); uint64_t w1_ = plat_now_ns() - w0_; \
                              g_blocked_ns += w1_; g_vk_frame_waits[i] += w1_; } while (0)

// ================================================================== frames (start screen and game)
// Acquire semaphores rotate per frame in flight; a slot is reused once the submission that waited on it is done.
#define FRAMES 3
static VkSemaphore acquire_sem[FRAMES], done_sem[8];
static uint64_t slot_seq[FRAMES];
static int slot;

static VkSemaphore binary_semaphore(void) {
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore s;
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &s));
    return s;
}

static void image_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .oldLayout = from, .newLayout = to, .image = img,
                               .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
    rec_CmdPipelineBarrier2(cb, &di);
}

// id: frames acquired so far; secondary: the window image's rendering open now is the overlay's (vk_overlay_end), for
// secondary command buffers only
typedef struct { uint32_t image; VkSemaphore acquired; bool ok, secondary; uint64_t id; } Frame;
static Frame cur_frame;

// Acquire the next window image and begin rendering into it (cleared to `clear`). Returns false when there is nothing
// to draw into (minimised window).
// (SMRPG) for the menu: whether HDR is active now (and whether the instance can offer it)
bool renderer_hdr_state(bool *offered) {
    if (offered) *offered = g_vk.hdr_ext;
    return g_vk.hdr_active;
}

// (SMRPG) where the window is drawn: the swapchain image, or with HDR the intermediate one (vk_frame_end encodes it).
// redirect (stereoscopic 3D, redirect_begin below): for a while, another image takes the window's place - what draws
// "into the window" (the present's passes, ImGui through vk_overlay_begin / vk_overlay_end) lands there.
static struct { bool on; VkImageView view; VkImage img; VkExtent2D ext; } redirect;
static VkImageView win_view(void) { return redirect.on ? redirect.view : g_vk.hdr_active ? g_vk.hdr_view : g_vk.sc_views[cur_frame.image]; }
static VkImage win_image(void) { return redirect.on ? redirect.img : g_vk.hdr_active ? g_vk.hdr_img : g_vk.sc_images[cur_frame.image]; }
static VkExtent2D win_extent(void) { return redirect.on ? redirect.ext : g_vk.sc_extent; }

// ---- (SMRPG) The window without the runtime menu, for frame generation (vk_fg.cpp, HUDLessColor).
// With generation on and the FPS counter or the timer showing, the window image is copied right before the menu draws
// over it (backend_present_now). AMD compares it with the one being presented and doesn't interpolate what differs:
// without it, the counter warped with the scene's motion in the generated frames. It stays in GENERAL, as AMD reads it.
// Only without HDR: with HDR (the copy of the intermediate image encoded to PQ like the swapchain's) AMD didn't extract
// the menu from the difference and the counter was missing from the generated frames (it flickered); without the copy
// it is interpolated with the scene.
static void hud_free(HudImg *h) {  // (with the GPU idle: create_swapchain)
    if (h->view) vkDestroyImageView(g_vk.dev, h->view, NULL);
    if (h->img) vmaDestroyImage(g_vk.vma, h->img, h->mem);
    memset(h, 0, sizeof *h);
}
static bool hud_make(HudImg *h, VkFormat fmt, VkExtent2D ext) {
    if (h->img) return h->fmt == fmt && h->ext.width == ext.width && h->ext.height == ext.height;
    VkImageCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
                            .extent = {ext.width, ext.height, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ic, &ai, &h->img, &h->mem, NULL) != VK_SUCCESS) { memset(h, 0, sizeof *h); return false; }
    VkImageViewCreateInfo vc = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = h->img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = fmt, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(g_vk.dev, &vc, NULL, &h->view) != VK_SUCCESS) { hud_free(h); return false; }
    h->fmt = fmt, h->ext = ext;
    return true;
}
bool vk_fg_hudless_wanted(void) {
    static int off = -1;  // (tests) LARECOMP_FG_NOHUD=1: without it
    if (off < 0) off = getenv("LARECOMP_FG_NOHUD") && atoi(getenv("LARECOMP_FG_NOHUD")) != 0;
    return !off && (vk_fg_active() || vk_sl_fg_loaded()) && !g_vk.hdr_active && (g_settings.show_fps || g_settings.timer);
}
// (exec.c, when preparing the frame) the image without the menu, which this frame fills before presenting; empty
// otherwise
VkImageView vk_fg_hudless_view(void) { return vk_fg_hudless_wanted() && hud_out.img ? hud_out.view : VK_NULL_HANDLE; }
FsrImage vk_fg_hudless(void) {
    FsrImage r = {0};
    if (vk_fg_hudless_wanted() && hud_out.img)
        r = (FsrImage){hud_out.img, hud_out.fmt, hud_out.ext.width, hud_out.ext.height,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    return r;
}
static void hud_copy(VkCommandBuffer cb) {  // (before the menu, with the window being drawn; without HDR)
    VkExtent2D ext = g_vk.sc_extent;
    if (g_vk.hdr_active || !hud_make(&hud_out, g_vk.sc_format, ext)) return;
    HudImg *dst = &hud_out;
    vk_frame_suspend();
    image_barrier(cb, win_image(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    image_barrier(cb, dst->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy rg = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .extent = {ext.width, ext.height, 1}};
    rec_CmdCopyImage(cb, win_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
    image_barrier(cb, win_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    image_barrier(cb, dst->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    vk_frame_resume();
}

// (SMRPG) the next window image: from AMD's swapchain with frame generation, otherwise from Vulkan's
static VkResult acquire_image(uint32_t *idx) {
    if (vk_fg_active()) return vk_fg_acquire(g_vk.swapchain, UINT64_MAX, acquire_sem[slot], idx);
    return vk_sc_acquire(g_vk.swapchain, UINT64_MAX, acquire_sem[slot], idx);
}

bool vk_frame_begin(const float clear[4]) {
    cur_frame.ok = false;
    if (rq_stopping()) return false;  // quitting: no window image after the window closed (#40)
    int w, h;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    if (!w || !h) return false;  // minimised
    // (SMRPG) cache the display's refresh rate once per frame so settings_fps_limit() won't
    // call SDL main-thread functions from the vsync thread.
    g_display_hz_cache = vk_display_hz();
    // The last present (the recorder's, record.c) must be done before the swapchain is used again - acquire and present
    // on the same swapchain are not allowed at the same time - and it may have asked for a new swapchain
    WAITING(rec_wait_presents(rec_presents_queued()));
    if (rec_present_recreate()) recreate_swapchain();
    if (!g_vk.swapchain || (uint32_t)w != g_vk.sc_extent.width || (uint32_t)h != g_vk.sc_extent.height ||
        g_vk.hdr_wanted != g_settings.hdr ||  // (SMRPG: the HDR setting changed in the menu)
        vk_fg_active() != fg_wanted() || vk_fg_rebuild_wanted() ||  // (SMRPG: frame generation, turned on or off)
        (vk_sl_on() && vk_sl_fg_loaded() != vk_sl_fg_wanted()) ||  // (SMRPG: NVIDIA's, likewise)
        g_vk.sc_lsfg != vk_lsfg_wanted() || (g_vk.sc_lsfg && g_vk.sc_lsfg_extra != vk_lsfg_extra_images()) ||  // (SMRPG: Lossless Scaling)
        g_vk.sc_vsync != g_settings.vsync)  // (SMRPG: V-sync changed in the menu: a new swapchain, right away)
        recreate_swapchain();
    if (!g_vk.swapchain) return false;
    static int trace = -1;
    if (trace < 0) trace = getenv("LARECOMP_VK_TRACE") != NULL;
    if (trace) LOG("[vk] frame begin %dx%d (swapchain %ux%u)\n", w, h, g_vk.sc_extent.width, g_vk.sc_extent.height);
    slot = (slot + 1) % FRAMES;
    if (!acquire_sem[slot]) acquire_sem[slot] = binary_semaphore();
    WAITING_AT(0, vk_wait_seq(slot_seq[slot]));
    VkResult r;
    WAITING_AT(1, r = acquire_image(&cur_frame.image));
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        recreate_swapchain();
        WAITING_AT(1, r = acquire_image(&cur_frame.image));
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { LOG("[vk] acquire failed: %d\n", r); return false; }
    cur_frame.acquired = acquire_sem[slot];
    cur_frame.id++;
    cur_frame.secondary = false;
    slot_seq[slot] = vk_pending_seq();
    VkCommandBuffer cb = vk_cmd();
    // (SMRPG: with HDR the window is drawn into the intermediate image; vk_frame_end encodes it into the swapchain's)
    image_barrier(cb, g_vk.hdr_active ? g_vk.hdr_img : g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    vk_gpu_timer_window_start();  // (the GPU timer: this submission's work starts after that barrier, which waits for the image)
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = g_vk.hdr_active ? g_vk.hdr_view : g_vk.sc_views[cur_frame.image],
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                    .clearValue.color.float32 = {clear[0], clear[1], clear[2], clear[3]}};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, g_vk.sc_extent}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    rec_CmdBeginRendering(cb, &ri);
    VkViewport vp = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    VkRect2D sc = {{0, 0}, g_vk.sc_extent};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    cur_frame.ok = true;
    return true;
}

// Passes of their own between vk_frame_begin and vk_frame_end (exec.c post passes): end the window image's
// rendering, and begin it again keeping what was drawn.
void vk_frame_suspend(void) {
    if (cur_frame.ok) rec_CmdEndRendering(vk_cmd());
}
void vk_frame_resume(void) {
    if (!cur_frame.ok) return;
    cur_frame.secondary = false;
    VkCommandBuffer cb = vk_cmd();
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = win_view(),
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, win_extent()}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    rec_CmdBeginRendering(cb, &ri);
    VkViewport vp = {0, 0, (float)win_extent().width, (float)win_extent().height, 0, 1};
    VkRect2D sc = {{0, 0}, win_extent()};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
}

VkExtent2D vk_frame_extent(void) { return win_extent(); }
// The window image's command buffer for direct recording (the start screen's ImGui): the recorder has recorded
// everything queued before it, and records what is queued after it.
void *vk_frame_cmd(void) {
    VkCommandBuffer cb = vk_cmd();
    rec_drain();
    return (void *)cb;
}

// ---- the overlay (menu.mm menu_render: ImGui's FPS counter, run timer, cards, the menu)
// ImGui's backend (imgui_impl_vulkan.cpp) makes its vkCmd* calls itself, on the thread that presents. With the recorder
// thread on (record.c), the window image's command buffer and its pool are the recorder's until it has caught up:
// ImGui recording into that buffer needed a full rec_drain first, every frame an overlay was up, which serialised the
// two threads (the render thread waited for the recorder to record the whole frame: ~5 ms a frame on a desktop, 20-30
// on a Steam Deck with only the FPS counter shown). Now ImGui records into a secondary command buffer from a pool of
// this file's - one per frame slot, never recorded by the recorder - and the recorder executes it in its place in the
// window image's commands: the window's rendering ends, a rendering of secondary command buffers begins on the same
// image (its contents loaded) and executes it. That rendering stays open for vk_frame_end to end: nothing is drawn
// into the window image inline after the overlay.
// A slot's buffer is recorded again (its pool reset) only once the GPU finished the submission that executed it - the
// slot comes round after vk_frame_begin waited for the window submission three frames back, so normally that is
// already so - which implies the recorder made that vkCmdExecuteCommands long before: the pool is this thread's alone
// whenever it touches it. ImGui's own objects (pipeline, buffers, descriptor sets) were only ever used by this thread.
// The recorder off, LARECOMP_VK_OVERLAY_DIRECT=1, or a second overlay in one frame: ImGui records into the window
// image's command buffer itself, after rec_drain (a no-op with the recorder off), as before.
static VkCommandPool ov_pool[FRAMES];
static VkCommandBuffer ov_cb[FRAMES];
static uint64_t ov_seq[FRAMES], ov_frame[FRAMES];  // the submission that executed the slot's buffer; the frame it was for
static VkCommandBuffer ov_open;                    // (handed out by vk_overlay_begin, until vk_overlay_end)
static int ov_direct = -1;
static bool ov_drawn;                              // (SMRPG, stereoscopic 3D) ImGui drew something since this was cleared

static bool ov_slot_ready(void) {  // (the slot's pool and buffer exist, and the buffer is free to record)
    if (!ov_pool[slot]) {
        VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                                      .queueFamilyIndex = g_vk.qfam};
        if (vkCreateCommandPool(g_vk.dev, &pi, NULL, &ov_pool[slot]) != VK_SUCCESS) { ov_pool[slot] = VK_NULL_HANDLE; return false; }
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = ov_pool[slot],
                                          .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY, .commandBufferCount = 1};
        if (vkAllocateCommandBuffers(g_vk.dev, &ai, &ov_cb[slot]) != VK_SUCCESS) {
            vkDestroyCommandPool(g_vk.dev, ov_pool[slot], NULL);
            ov_pool[slot] = VK_NULL_HANDLE;
            return false;
        }
        return true;
    }
    if (ov_seq[slot] > vk_completed_seq()) vk_wait_seq(ov_seq[slot]);  // (normally done already: see above)
    VK_CHECK(vkResetCommandPool(g_vk.dev, ov_pool[slot], 0));
    return true;
}

// The command buffer for ImGui to record the overlay into (window_cmd: the window image's, inside its rendering), then
// vk_overlay_end with both
void *vk_overlay_begin(void *window_cmd) {
    ov_drawn = true;
    if (ov_direct < 0) {
        const char *e = getenv("LARECOMP_VK_OVERLAY_DIRECT");
        ov_direct = !rec_on() || (e && atoi(e) != 0);
        LOG("[vk] overlay: %s\n", ov_direct ? "recorded into the window image's command buffer" : "a secondary command buffer the recorder executes");
    }
    if (ov_direct || !cur_frame.ok || ov_open || ov_frame[slot] == cur_frame.id || !ov_slot_ready()) {
        if (cur_frame.ok && cur_frame.secondary) {  // (a second overlay this frame: inline draws again, in a rendering of their own)
            vk_frame_suspend();
            vk_frame_resume();
        }
        rec_drain();  // (ImGui records into window_cmd itself: the recorder caught up and idle first)
        return window_cmd;
    }
    VkCommandBufferInheritanceRenderingInfo ir = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO,
                                                  .colorAttachmentCount = 1, .pColorAttachmentFormats = &g_vk.win_format,
                                                  .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkCommandBufferInheritanceInfo ii = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .pNext = &ir};
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT,
                                   .pInheritanceInfo = &ii};
    VK_CHECK(vkBeginCommandBuffer(ov_cb[slot], &bi));
    ov_frame[slot] = cur_frame.id;
    ov_open = ov_cb[slot];
    return (void *)ov_open;
}

void vk_overlay_end(void *window_cmd, void *cmd) {
    if (!cmd || cmd == window_cmd || (VkCommandBuffer)cmd != ov_open) return;  // (recorded into window_cmd directly)
    VkCommandBuffer sec = ov_open, cb = (VkCommandBuffer)window_cmd;
    ov_open = VK_NULL_HANDLE;
    VK_CHECK(vkEndCommandBuffer(sec));
    rec_CmdEndRendering(cb);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = win_view(),
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT,
                          .renderArea = {{0, 0}, win_extent()}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    rec_CmdBeginRendering(cb, &ri);
    rec_CmdExecuteCommands(cb, 1, &sec);
    cur_frame.secondary = true;
    ov_seq[slot] = vk_pending_seq();  // (the submission window_cmd goes in)
}

static void save_window_image(VkCommandBuffer cb, VkSpan *out) {
    uint32_t w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
    *out = vk_readback((uint64_t)w * h * 4);
    image_barrier(cb, win_image(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy rg = {.bufferOffset = out->off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                            .imageExtent = {w, h, 1}};
    rec_CmdCopyImageToBuffer(cb, win_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out->buf, 1, &rg);
    image_barrier(cb, win_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}

// (SMRPG, tests) LARECOMP_WINDOW_BURST=<frame>[,<count>[,<step>]]: the window image of <count> frames in a row from that
// one (16; up to 32; every <step>th: with frames shown several times each, a longer stretch) -> build/burst_NN.png, without holding the frames up: each is copied to a buffer of its own in the
// frame's own commands and they are all read once the last one is done. A shot waits for the GPU, which hides what
// only shows at full speed (flicker from one frame to the next).
static void burst_capture(VkCommandBuffer cb) {
    static long at = -1, count = 16, step = 1;
    static struct { VkBuffer buf; VmaAllocation mem; void *ptr; } b[32];
    static int n;
    static uint64_t last_seq;
    static uint32_t bw, bh;
    if (at < 0) {
        const char *e = getenv("LARECOMP_WINDOW_BURST");
        at = e ? atol(e) : 0;
        const char *c2 = e ? strchr(e, ',') : NULL, *c3 = c2 ? strchr(c2 + 1, ',') : NULL;
        if (c2) count = atol(c2 + 1);
        if (c3 && atol(c3 + 1) > 1) step = atol(c3 + 1);
        if (count < 2) count = 2;
        if (count > 32) count = 32;
    }
    if (!at) return;
    extern uint64_t renderer_exec_frame(void);
    long f = (long)renderer_exec_frame();
    if (n < count && f >= at) {
        if ((f - at) % step) return;
        uint32_t w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
        if (n && (w != bw || h != bh)) return;
        bw = w, bh = h;
        VkBufferCreateInfo bc = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (VkDeviceSize)w * h * 4,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ba = {.usage = VMA_MEMORY_USAGE_AUTO, .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
                                                                              VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo bi;
        if (vmaCreateBuffer(g_vk.vma, &bc, &ba, &b[n].buf, &b[n].mem, &bi) != VK_SUCCESS) { at = 0; return; }
        b[n].ptr = bi.pMappedData;
        image_barrier(cb, win_image(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy rg = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        rec_CmdCopyImageToBuffer(cb, win_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b[n].buf, 1, &rg);
        image_barrier(cb, win_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        last_seq = vk_pending_seq();
        n++;
        return;
    }
    if (n == count && vk_completed_seq() >= last_seq) {
        bool bgr = g_vk.win_format == VK_FORMAT_B8G8R8A8_UNORM || g_vk.win_format == VK_FORMAT_B8G8R8A8_SRGB;
        for (int i = 0; i < n; i++) {
            uint8_t *px = b[i].ptr;
            for (uint64_t k = 0; k < (uint64_t)bw * bh; k++) {
                if (bgr) { uint8_t t = px[k * 4]; px[k * 4] = px[k * 4 + 2]; px[k * 4 + 2] = t; }
                px[k * 4 + 3] = 255;
            }
            char path[64];
            snprintf(path, sizeof path, "build/burst_%02d.png", i);
            vk_save_png(path, px, bw, bh);
            vmaDestroyBuffer(g_vk.vma, b[i].buf, b[i].mem);
        }
        at = 0;
    }
}

// End rendering into the window image and present it. shot_path: also save the window image as PNG.
void vk_frame_end(const char *shot_path) {
    if (!cur_frame.ok) return;
    VkCommandBuffer cb = vk_cmd();
    rec_CmdEndRendering(cb);
    burst_capture(cb);
    vk_flicker_frame(cb, win_image(), g_vk.sc_extent);  // (diagnostics, LARECOMP_FLICKER=1)
    VkSpan shot = {0};
    if (shot_path) save_window_image(cb, &shot);
    if (g_vk.hdr_active) {  // (SMRPG) the SDR window to HDR10 (PQ) in the swapchain image: exec.c vk_hdr_encode
        extern void vk_hdr_encode(VkCommandBuffer cb, VkImageView src, VkImageView dst, VkFormat fmt, uint32_t w, uint32_t h);
        image_barrier(cb, g_vk.hdr_img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        image_barrier(cb, g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        vk_hdr_encode(cb, g_vk.hdr_view, g_vk.sc_views[cur_frame.image], g_vk.sc_format, g_vk.sc_extent.width, g_vk.sc_extent.height);
    }
    uint32_t img = cur_frame.image;
    if (!done_sem[img]) done_sem[img] = binary_semaphore();
    uint64_t seq = vk_pending_seq();
    // (SMRPG) Lossless Scaling frame generation (vk_lsfg.c): copies the window to its input, submits the frame and
    // queues the generation and the presents (the generated frames and this one); if it isn't running, the usual path
    extern bool vk_lsfg_frame_end(VkCommandBuffer cb, uint32_t img, VkSemaphore acquired, VkSemaphore done);
    if (g_vk.hdr_active || !vk_lsfg_frame_end(cb, img, cur_frame.acquired, done_sem[img])) {
        image_barrier(cb, g_vk.sc_images[img], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        if (vk_fg_active()) {  // (SMRPG) a frame that didn't reach FSR: no generation (vk_fg.cpp)
            static const int none = 0;
            rec_CmdCallback(cb, vk_fg_frame_end_record, &none, sizeof none);
        }
        if (vk_sl_fg_loaded()) {  // (SMRPG) likewise, a frame that didn't reach DLSS (vk_sl.cpp)
            extern uint64_t renderer_exec_frame(void);
            uint64_t f = renderer_exec_frame();
            rec_CmdCallback(cb, vk_sl_frame_end_record, &f, sizeof f);
        }
        vk_submit_extra(cur_frame.acquired, done_sem[img], VK_NULL_HANDLE);
        // the present follows the submission in the recorder's order (its wait for the display is the recorder's, counted
        // in g_vk_frame_waits[2]; an out-of-date result makes the next vk_frame_begin recreate the swapchain)
        rec_QueuePresentKHR(done_sem[img], g_vk.swapchain, img);
    }
    cur_frame.ok = false;
    if (shot_path) {
        vk_wait_seq(seq);
        uint32_t w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
        uint8_t *px = shot.ptr;
        bool bgr = g_vk.win_format == VK_FORMAT_B8G8R8A8_UNORM || g_vk.win_format == VK_FORMAT_B8G8R8A8_SRGB;
        for (uint64_t i = 0; bgr && i < (uint64_t)w * h; i++) { uint8_t t = px[i * 4]; px[i * 4] = px[i * 4 + 2]; px[i * 4 + 2] = t; }
        for (uint64_t i = 0; i < (uint64_t)w * h; i++) px[i * 4 + 3] = 255;
        vk_save_png(shot_path, px, w, h);
    }
}

void vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    SDL_Surface *s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, (void *)rgba, (int)w * 4);
    if (!s || !SDL_SavePNG(s, path)) LOG("[vk] saving %s failed: %s\n", path, SDL_GetError());
    else LOG("[vk] saved %s (%ux%u)\n", path, w, h);
    SDL_DestroySurface(s);
}

// ================================================================== game presentation (metal.m backend_present)
// Draws the game's image into the window with the widescreen crop, then the overlay menu.
extern void vk_present_draw(VkCommandBuffer cb, TexBackend *b, float vx, float vy, float vw, float vh, const float pv[8]);
extern bool g_debug_frame;  // (exec.c; set in present_hooks, read in the render thread's present)
void renderer_submit(void);
void renderer_set_scale(float sx, float sy);
uint64_t renderer_present_count(void);
void renderer_save_texture_tex(TexBackend *b, const char *path);

static uint64_t frames, total_frames, g_frame_counter;
uint64_t renderer_present_count(void) { return total_frames; }  // (the game thread's frame: the HLE hooks')
// The frame whose work is being translated (rqueue.h rq_frame): "once per frame" state of the translation. Without the
// render thread, total_frames.
uint64_t renderer_exec_frame(void) { return rq_current_item() ? rq_frame() : total_frames; }
uint64_t vk_frame_counter(void) { return renderer_exec_frame(); }  // (the translation's: g_frame_counter == total_frames)
static float g_shot_crop[4] = {0, 0, 1, 1};
static double last_fps_time;
static NvnTexture *g_last_presented;

const float *vk_shot_crop(void) { return g_shot_crop; }

void backend_present(NvnTexture *t);
void *backend_pool_push(void) { return NULL; }
void backend_pool_pop(void *p) { (void)p; }
void backend_window_extent(uint32_t *w, uint32_t *h) {  // (SMRPG, pause.c: a resized window needs a new frame)
    *w = g_vk.sc_extent.width, *h = g_vk.sc_extent.height;
}
void backend_represent(void) {
    if (!g_last_presented) { SDL_Delay(16); return; }
    if (rq_on()) rq_present(g_last_presented, total_frames, false);
    else rq_repeating = true, backend_present_now(g_last_presented, total_frames), rq_repeating = false;
}

// (LARECOMP_VK_PROF) the present's time by part, per frame in the fps line ("present/frame"): submit = the frame's
// last work submitted, acquire = frame slot + window image (waits included), scale = output scale / widescreen /
// dynamic resolution, blit = the game image into the window (FSR / blit / AA recording), overlay = menu_render (ImGui),
// end = the window image's submission + vkQueuePresentKHR, rest = test hooks and the fps line
enum { PP_SUBMIT, PP_ACQUIRE, PP_SCALE, PP_BLIT, PP_OVERLAY, PP_END, PP_REST, PP_N };
static int pp_on = -1;
static uint64_t pp_ns[PP_N], pp_frames, pp_t;
static void pp_mark(int part) {
    if (!pp_on) return;
    uint64_t t = SDL_GetTicksNS();
    pp_ns[part] += t - pp_t;
    pp_t = t;
}
static const char *pp_text(void) {
    static char s[192];
    s[0] = 0;
    if (!pp_on || !pp_frames) return s;
    double f = (double)pp_frames * 1e6;
    snprintf(s, sizeof s, " | present/frame submit %.3f acquire %.3f scale %.3f blit %.3f overlay %.3f end %.3f rest %.3f ms",
             pp_ns[PP_SUBMIT] / f, pp_ns[PP_ACQUIRE] / f, pp_ns[PP_SCALE] / f, pp_ns[PP_BLIT] / f, pp_ns[PP_OVERLAY] / f,
             pp_ns[PP_END] / f, pp_ns[PP_REST] / f);
    memset(pp_ns, 0, sizeof pp_ns);
    pp_frames = 0;
    return s;
}

// ---- (SMRPG) stereoscopic 3D: the two eyes' pictures into the window (runtime/nvn/stereo.h)
// With 3D on the game's image exists twice: the presented texture's backend is the left eye's, vk_stereo_other() the
// right's. Side by side or over-under, each goes into its half of the window, squeezed to half the width or height
// (what 3D televisions and projectors take). The runtime's own interface (the menu, the FPS counter) is drawn by ImGui
// once per frame, so it is drawn into an image of its own, transparent where it draws nothing, and laid over both
// halves: it is readable through the glasses, at the screen's depth.
// Another image in the window's place until redirect_end. clear: its contents start as that colour (NULL: kept).
static void redirect_begin(VkCommandBuffer cb, HudImg *h, const float *clear) {
    vk_frame_suspend();
    image_barrier(cb, h->img, clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    redirect.on = true, redirect.view = h->view, redirect.img = h->img, redirect.ext = h->ext;
    cur_frame.secondary = false;
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = h->view,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    if (clear) memcpy(ca.clearValue.color.float32, clear, 16);
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, h->ext}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    rec_CmdBeginRendering(cb, &ri);
    VkViewport vp = {0, 0, (float)h->ext.width, (float)h->ext.height, 0, 1};
    VkRect2D sc = {{0, 0}, h->ext};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
}
// ... and the window again, as it was (the image stays readable: GENERAL)
static void redirect_end(VkCommandBuffer cb) {
    rec_CmdEndRendering(cb);
    image_barrier(cb, redirect.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    redirect.on = false;
    vk_frame_resume();
}

extern void vk_blit_draw(VkCommandBuffer cb, VkImageView src, float x, float y, float w, float h, bool blend, bool linear, VkFormat fmt);

// LeiaSR displays (vk_leia.c, where the why is): both eyes side by side at full size into an image shared with
// Direct3D, woven there by the display's runtime into a second one, which goes into the window pixel for pixel. The
// frame's work so far is submitted in between (with the window image's wait: its first use is in it), and the two
// APIs take turns on the GPU through a shared fence - or, without one, the CPU waits for each.
// false: not possible - the caller draws side by side instead.
static bool leia_present(TexBackend *l, TexBackend *r, float vx, float vy, float vw, float vh, const float pv[8], VkImageView ui) {
    uint32_t w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
    if (g_vk.hdr_active) return false;  // (the weave is per subpixel: nothing may recode it afterwards)
    void *hwnd = NULL;
#ifdef _WIN32
    hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
#endif
    HudImg a = {.fmt = g_vk.win_format, .ext = {2 * w, h}}, b = {.fmt = g_vk.win_format, .ext = {w, h}};
    bool same = vk_leia_same(w, h, g_vk.win_format, hwnd);
    if (!same) vk_frame_suspend();  // (new images get their layout: not inside a rendering)
    bool ok = vk_leia_images(w, h, g_vk.win_format, hwnd, &a.img, &a.view, &b.img, &b.view);
    if (!same) vk_frame_resume();
    if (!ok) return false;
    VkCommandBuffer cb = vk_cmd();
    static const float black[4] = {0, 0, 0, 1};
    redirect_begin(cb, &a, black);
    vk_present_draw(cb, l, vx, vy, vw, vh, pv);
    vk_present_draw(cb, r, (float)w + vx, vy, vw, vh, pv);
    if (ui) {
        vk_blit_draw(cb, ui, 0, 0, (float)w, (float)h, true, false, g_vk.win_format);
        vk_blit_draw(cb, ui, (float)w, 0, (float)w, (float)h, true, false, g_vk.win_format);
    }
    redirect_end(cb);
    vk_frame_suspend();
    uint64_t seq = vk_pending_seq();
    VkSemaphore fence;
    uint64_t fv;
    bool gpu = vk_leia_fence_value(&fence, &fv);
    if (gpu) vk_submit_external_sync(fence, fv, 0);
    vk_submit_extra(cur_frame.acquired, VK_NULL_HANDLE, VK_NULL_HANDLE);
    cur_frame.acquired = VK_NULL_HANDLE;  // (waited for: the frame's last submission does not wait for it again)
    // Direct3D's queue waits for the value from here on: the driver must have the submission that signals it (the
    // recorder thread hands it over later) before the process can end - a test run's _exit in between left Direct3D
    // waiting for a signal never submitted, and the process could not be ended (its last thread stuck in the driver)
    if (gpu) rec_wait_submitted(seq);
    else WAITING(vk_wait_seq(seq));
    bool woven = vk_leia_weave();
    if (woven && gpu) vk_submit_external_sync(fence, 0, vk_leia_woven_value());  // (the copy below: after the weave)
    slot_seq[slot] = vk_pending_seq();  // (the frame's work ends in this submission now)
    vk_frame_resume();
    cb = vk_cmd();
    if (woven) vk_blit_draw(cb, b.view, 0, 0, (float)w, (float)h, false, false, g_vk.win_format);
    else vk_blit_draw(cb, a.view, 0, 0, (float)w, (float)h, false, true, g_vk.win_format);  // (this once: side by side)
    return true;
}

// Inside the window image's rendering, in place of the single present draw and of menu_render
static void stereo_present(VkCommandBuffer cb, NvnTexture *t, TexBackend *b, float vx, float vy, float vw, float vh, const float pv[8]) {
    float W = (float)g_vk.sc_extent.width, H = (float)g_vk.sc_extent.height;
    TexBackend *l = b, *r = vk_stereo_other(t);
    if (!r) r = b;  // (nothing drawn for the right eye alone: a movie, a loading screen - the same picture)
    r->presented = true;
    if (stereo_swapped()) { TexBackend *x = l; l = r; r = x; }
    if (stereo_mode() == STEREO_SBS_FULL) {
        // each half is a window of its own (vx, vy, vw, vh are in one): nothing is squeezed, and the menu draws itself
        // into both (menu_render)
        float half = (float)stereo_view_width(STEREO_SBS_FULL, (int)g_vk.sc_extent.width);
        vk_leia_idle();
        vk_present_draw(cb, l, vx, vy, vw, vh, pv);
        vk_present_draw(cb, r, half + vx, vy, vw, vh, pv);
        menu_render((void *)cb, g_vk.sc_extent.width, g_vk.sc_extent.height);
        return;
    }
    bool ui = false;
    if (hud_make(&st_ui, g_vk.win_format, g_vk.sc_extent)) {
        static const float none[4] = {0, 0, 0, 0};
        redirect_begin(cb, &st_ui, none);
        ov_drawn = false;
        menu_render((void *)cb, g_vk.sc_extent.width, g_vk.sc_extent.height);
        ui = ov_drawn;
        redirect_end(cb);
    }
    // (LeiaSR: woven for the display by its runtime, vk_leia.c; false - no such display, or its runtime is missing -
    // falls back to side by side, and the menu says why)
    if (stereo_mode() == STEREO_LEIA) {
        if (leia_present(l, r, vx, vy, vw, vh, pv, ui ? st_ui.view : VK_NULL_HANDLE)) return;
        cb = vk_cmd();
    } else {
        vk_leia_idle();  // (not in use: the display goes back to 2D)
    }
    bool tab = stereo_mode() == STEREO_TAB;
    if (tab) {
        vk_present_draw(cb, l, vx, vy / 2, vw, vh / 2, pv);
        vk_present_draw(cb, r, vx, H / 2 + vy / 2, vw, vh / 2, pv);
    } else {
        vk_present_draw(cb, l, vx / 2, vy, vw / 2, vh, pv);
        vk_present_draw(cb, r, W / 2 + vx / 2, vy, vw / 2, vh, pv);
    }
    if (ui) {
        if (tab) {
            vk_blit_draw(cb, st_ui.view, 0, 0, W, H / 2, true, true, g_vk.win_format);
            vk_blit_draw(cb, st_ui.view, 0, H / 2, W, H / 2, true, true, g_vk.win_format);
        } else {
            vk_blit_draw(cb, st_ui.view, 0, 0, W / 2, H, true, true, g_vk.win_format);
            vk_blit_draw(cb, st_ui.view, W / 2, 0, W / 2, H, true, true, g_vk.win_format);
        }
    } else if (!st_ui.img) {
        menu_render((void *)cb, g_vk.sc_extent.width, g_vk.sc_extent.height);  // (no image for it: flat, across both)
    }
}

// The GPU side of a present (the render thread when it's on, rqueue.c): the present pass, the overlay, shots.
// frame: the number of this present (the game thread's frame when it was queued).
void backend_present_now(NvnTexture *t, uint64_t frame) {
    if (pp_on < 0) pp_on = getenv("LARECOMP_VK_PROF") != NULL;
    if (pp_on) pp_t = SDL_GetTicksNS();
    extern void vk_stereo_present_begin(void);
    vk_stereo_present_begin();  // (SMRPG, stereoscopic 3D: the scene's depth grid if no pass took it; exec.c)
    TexBackend *b = vk_tex(t, true);
    b->presented = true;
    vk_end_pass();
    // the frame's work goes to the GPU now, in a submission of its own: it starts while we wait for the window's image.
    // Its GPU time is counted, and the window image's submission's from after its wait (exec.c gpu_timer_add)
    renderer_submit();
    pp_mark(PP_SUBMIT);
    static const float black[4] = {0, 0, 0, 1};
    uint64_t t0 = SDL_GetTicksNS(), fence0 = __atomic_load_n(&g_vk_frame_waits[0], __ATOMIC_RELAXED);
    bool have = vk_frame_begin(black);
    pp_mark(PP_ACQUIRE);
    // the wait for the screen alone: vk_frame_begin less its wait for the GPU's fence ([slow] and fps lines)
    uint64_t nd = SDL_GetTicksNS() - t0, fence = __atomic_load_n(&g_vk_frame_waits[0], __ATOMIC_RELAXED) - fence0;
    slow_note_screen_wait(nd > fence ? nd - fence : 0);
    if (have) {
        // (side by side at full width: everything from here on as in a window of one half, stereo_present shows it twice)
        double dw = stereo_view_width(stereo_mode(), (int)g_vk.sc_extent.width), dh = g_vk.sc_extent.height;
        extern void widescreen_frame_end(uint64_t frame);
        widescreen_frame_end(frame);
        extern void widescreen_set_factor(float f);
        extern bool widescreen_allowed(void);
        // render scale + placement in the window: runtime/nvn/output_scale.c (Video tab "Internal resolution");
        // GPU time since the last frame (exec.c's GPU timer; -1 without one: dynamic resolution goes by frame times):
        // the game's submissions and the window image's (LARECOMP_DYNRES_COUNT_PRESENT=0: the game's only, as before)
        static int count_present = -1;
        if (count_present < 0) count_present = !getenv("LARECOMP_DYNRES_COUNT_PRESENT") || atoi(getenv("LARECOMP_DYNRES_COUNT_PRESENT"));
        static uint64_t sp_prev[4], wt_prev[4], cw_prev;
        static bool sp_have;
        uint64_t sp[4], wt[4];
        for (int i = 0; i < 4; i++) wt[i] = __atomic_load_n(&g_vk_frame_waits[i], __ATOMIC_RELAXED);  // ([2], [3]: the recorder's)
        double game_ms = -1, win_ms = -1;
        if (vk_gpu_split_ns(sp)) {
            uint64_t cw = vk_cum_wait_ns();
            if (sp_have) {
                double game = (sp[0] - sp_prev[0]) / 1e6, win = (sp[1] - sp_prev[1]) / 1e6;
                game_ms = game, win_ms = count_present ? win : -1;
                double slotw = (wt[0] - wt_prev[0]) / 1e6;
                DynSplit ds = {game, win, (sp[2] - sp_prev[2]) / 1e6, (double)(sp[3] - sp_prev[3]), slotw,
                               (wt[1] - wt_prev[1]) / 1e6, (wt[2] - wt_prev[2]) / 1e6,
                               fmax(0, (cw - cw_prev) / 1e6 - slotw), count_present != 0};
                output_scale_note_split(&ds);
            }
            memcpy(sp_prev, sp, sizeof sp);
            memcpy(wt_prev, wt, sizeof wt_prev);
            cw_prev = cw;
            sp_have = true;
        }
        OutScale os;
        output_scale(dw, dh, widescreen_allowed(), SDL_GetTicksNS() / 1e9, game_ms, win_ms, &os);
        double sx = os.sx, sy = os.sy, vx = os.vx, vy = os.vy, vw = os.vw, vh = os.vh, shape = os.shape;
        output_scale_log((unsigned long long)frame, dw, dh, &os);  // (diagnostics: [scale] on a change)
        // interiors / dungeons: their 16:9 centre, or the part inside a room wider than one screen
        extern void widescreen_present_crop(uint64_t, double, float *, double *, double *, double *, double *);
        float crop[4];  // uv origin and size
        widescreen_present_crop(frame, shape, crop, &vx, &vy, &vw, &vh);
        {   // (SMRPG) where the game image ends up in the window: frame generation only generates there (exec.c)
            extern int g_fg_pic[4];
            g_fg_pic[0] = (int)lround(vx), g_fg_pic[1] = (int)lround(vy), g_fg_pic[2] = (int)lround(vw), g_fg_pic[3] = (int)lround(vh);
        }
        widescreen_set_factor((float)shape);
        extern void renderer_set_alloc_scale(float ax, float ay);
        renderer_set_alloc_scale((float)os.ax, (float)os.ay);
        renderer_set_scale((float)sx, (float)sy);
        pp_mark(PP_SCALE);
        VkCommandBuffer cb = vk_cmd();
        float pv[8] = {renderer_origin_lower_left() ? 1.0f : 0.0f, 0, 0, 0, crop[0], crop[1], crop[2], crop[3]};
        memcpy(g_shot_crop, crop, sizeof crop);
        bool st3d = stereo_on();
        vk_flicker_eyes(b, st3d ? vk_stereo_other(t) : NULL, crop, pv[0] != 0);
        if (st3d) {  // (SMRPG: both eyes, and the menu)
            stereo_present(cb, t, b, (float)vx, (float)vy, (float)vw, (float)vh, pv);
            cb = vk_cmd();  // (LeiaSR submits in between: the frame goes on in another command buffer)
        } else {
            vk_present_draw(cb, b, (float)vx, (float)vy, (float)vw, (float)vh, pv);
            vk_leia_idle();
        }
        pp_mark(PP_BLIT);
        {   // (tests) LARECOMP_SET="frame:setting=value,..." (also LARECOMP_FG_SET): changes video settings at those
            // frames, like the menu: framegen, fg_version, res_mode (0 match display, 1-8 = Nx...), supersample,
            // antialias (0 none, 1 SMAA, 2 FSR), fsr_mode
            static const char *spec;
            static int read;
            if (!read++) spec = getenv("LARECOMP_SET") ? getenv("LARECOMP_SET") : getenv("LARECOMP_FG_SET");
            static uint64_t done = UINT64_MAX;  // (once per frame: with the game waiting, one is presented many times)
            for (const char *p = frame != done ? spec : NULL; p && *p;) {
                long at = strtol(p, (char **)&p, 10);
                char key[16] = {0};
                int val = 0, n = 0;
                if (*p == ':' && sscanf(p + 1, "%15[a-z_]=%d%n", key, &val, &n) == 2) p += 1 + n;
                if (at == (long)frame) {
                    if (!strcmp(key, "framegen")) g_settings.framegen = val != 0;
                    else if (!strcmp(key, "fg_version")) g_settings.fg_version = val;
                    else if (!strcmp(key, "res_mode")) g_settings.res_mode = val, g_settings.res_auto = false;
                    else if (!strcmp(key, "supersample")) g_settings.supersample = val;
                    else if (!strcmp(key, "antialias")) g_settings.antialias = val;
                    else if (!strcmp(key, "fsr_mode")) g_settings.fsr_mode = val;
                    else if (!strcmp(key, "fsr_version")) g_settings.fsr_version = val;
                    else if (!strcmp(key, "aspect")) { extern double g_test_aspect; g_test_aspect = val / 1000.0; }
                    else if (!strcmp(key, "window_mode") || !strcmp(key, "out_w") || !strcmp(key, "out_h")) {
                        extern void menu_request_window_apply(void);
                        if (key[0] == 'w') g_settings.window_mode = val;
                        else if (key[4] == 'w') g_settings.out_w = val;
                        else g_settings.out_h = val;
                        g_settings.fullscreen = g_settings.window_mode != WIN_WINDOW;
                        menu_request_window_apply();
                    }
                    else if (!strcmp(key, "wide")) g_settings.aspect = val ? ASPECT_UNLOCKED : ASPECT_ORIGINAL;
                    else if (!strcmp(key, "aniso")) g_settings.aniso = val;
                    else if (!strcmp(key, "shadows")) g_settings.shadows = val;
                    else if (!strcmp(key, "sharpness")) g_settings.sharpness = val;
                    else if (!strcmp(key, "tex_detail")) g_settings.tex_detail = val;
                    else if (!strcmp(key, "fps_limit")) g_settings.fps_limit = val;
                    else if (!strcmp(key, "vsync")) g_settings.vsync = val != 0;
                    else if (!strcmp(key, "hdr")) g_settings.hdr = val != 0;
                    else if (!strcmp(key, "tex_dump")) g_settings.tex_dump = val != 0;
                    else if (!strcmp(key, "tex_pack")) g_settings.tex_pack = val != 0;
                    else if (!strcmp(key, "jump_with_talk")) g_settings.jump_with_talk = val != 0;
                    else if (!strcmp(key, "stereo")) g_settings.stereo_mode = stereo_mode_valid(val);
                    else if (!strcmp(key, "stereo_depth")) g_settings.stereo_depth = val;
                    else if (!strcmp(key, "stereo_conv")) g_settings.stereo_conv = val;
                    else if (!strcmp(key, "stereo_auto")) g_settings.stereo_auto = val != 0;
                    else if (!strcmp(key, "stereo_swap")) g_settings.stereo_swap = val != 0;
                    else if (!strcmp(key, "stereo_solid")) g_settings.stereo_solid = val != 0;
                    else if (!strcmp(key, "show_fps")) g_settings.show_fps = val != 0;
                    else if (!strcmp(key, "true_black")) g_settings.true_black = val != 0;
                    else if (!strcmp(key, "movie_fit")) g_settings.movie_fit = val != 0;
                    else if (!strcmp(key, "msg")) { extern void am_push_message(uint32_t msg); am_push_message((uint32_t)val); }
                    LOG("[test] %s = %d on frame %ld\n", key, val, at);
                }
                while (*p && *p != ',') p++;
                if (*p == ',') p++;
            }
            done = frame;
        }
        static long menu_at = -1;
        if (menu_at < 0) menu_at = getenv("LARECOMP_MENU_AT") ? atol(getenv("LARECOMP_MENU_AT")) : 0;
        if (menu_at && (long)frame + 1 == menu_at) { extern void menu_test_open(void); menu_test_open(); }
        if (vk_fg_hudless_wanted()) hud_copy(cb);  // (SMRPG: the window without the menu, for frame generation)
        // (ImGui records through vk_overlay_begin / vk_overlay_end, when it draws anything)
        if (!st3d) menu_render((void *)cb, g_vk.sc_extent.width, g_vk.sc_extent.height);
        pp_mark(PP_OVERLAY);
        static long win_shot = -1;
        if (win_shot < 0) win_shot = getenv("LARECOMP_WINDOW_SHOT") ? atol(getenv("LARECOMP_WINDOW_SHOT")) : 0;
        bool shot = win_shot && (long)frame + 1 == win_shot;
        // (SMRPG) also the tests that ask for a named window shot ("frame:shot:<name>" in LARECOMP_INPUT,
        // runtime/hle/hookshot.c), as in metal.m
        extern char g_window_shot_request[256];
        static char shot_req[256];
        const char *shot_path = shot ? "build/window.png" : NULL;
        if (!shot_path && g_window_shot_request[0]) {
            snprintf(shot_req, sizeof shot_req, "%s", g_window_shot_request);
            g_window_shot_request[0] = 0;
            shot_path = shot_req;
        }
        vk_frame_end(shot_path);
        if (shot && getenv("LARECOMP_EXIT_AFTER_SHOT")) exit_after_shot();
    } else {
        renderer_submit();
    }
    pp_mark(PP_END);
    pp_frames++;
    extern void vk_prof_frame(uint64_t frame, uint64_t present_ns);
    vk_prof_frame(frame, SDL_GetTicksNS() - t0);
    frames++;
    static long shot_every = -1;
    if (shot_every < 0) { const char *e = getenv("LARECOMP_SCREENSHOT_EVERY"); shot_every = e ? atol(e) : 0; }
    {   // LARECOMP_GPUPROF_AT=<frame>[,<frame>...]: GPU time per pass of those frames ("[gpuprof]" in the log)
        extern bool g_gpuprof_frame;
        extern void vk_gpuprof_report(void);
        if (g_gpuprof_frame) { g_gpuprof_frame = false; vk_gpuprof_report(); }
        const char *e = getenv("LARECOMP_GPUPROF_AT");
        for (const char *p = e; p && *p;) {
            long at = strtol(p, (char **)&p, 10);
            if (at == (long)frame) { g_gpuprof_frame = true; break; }
            if (*p == ',') p++; else break;
        }
    }
    if (g_debug_frame) LOG("===== debug frame %llu =====\n", (unsigned long long)frame);
    {   // LARECOMP_SHOT_AT=<frame>,<frame>,... (ascending): the game image at those frames -> build/frames/frame_N.png
        static const char *next;
        static int init;
        if (!init) { init = 1; next = getenv("LARECOMP_SHOT_AT"); if (next) mkdir("build/frames", 0755); }
        // (SMRPG: not from the panel's repeats of the last picture, which carry the next frame's number)
        while (next && *next && !rq_repeating) {
            long at = strtol(next, (char **)&next, 10);
            if ((long)frame < at) { while (next > getenv("LARECOMP_SHOT_AT") && next[-1] != ',') next--; break; }
            if ((long)frame == at) {
                char path[256];
                snprintf(path, sizeof path, "build/frames/frame_%05llu.png", (unsigned long long)frame);
                renderer_save_texture_tex(b, path);
                if (stereo_on() && vk_stereo_other(t)) {  // (SMRPG, stereoscopic 3D: the right eye's too)
                    snprintf(path, sizeof path, "build/frames/frame_%05llu_R.png", (unsigned long long)frame);
                    renderer_save_texture_tex(vk_stereo_other(t), path);
                }
            }
            if (*next == ',') next++;
        }
    }
    {   // LARECOMP_SHOT_STEPS=<from>,<to>,<every>: in battle, the game image on the frame that reaches each logic step
        // from..to every <every> -> build/frames/step_N.png (the same moment of the battle at any FPS limit)
        static long sf = -2, st, se;
        if (sf == -2) {
            const char *e = getenv("LARECOMP_SHOT_STEPS");
            sf = -1;
            if (e && sscanf(e, "%ld,%ld,%ld", &sf, &st, &se) == 3 && se > 0) mkdir("build/frames", 0755);
            else sf = -1;
        }
        if (sf >= 0) {
            extern long rt_battle_steps_total(void);
            static long last = -1;
            long s = rt_battle_steps_total();
            if (s >= 0 && s != last) {
                for (long k = last + 1; k <= s; k++)
                    if (k >= sf && k <= st && (k - sf) % se == 0) {
                        char path[256];
                        snprintf(path, sizeof path, "build/frames/step_%05ld.png", k);
                        renderer_save_texture_tex(b, path);
                        break;
                    }
                last = s;
            }
        }
    }
    static long shot_from = -1;
    if (shot_from < 0) { const char *e = getenv("LARECOMP_SCREENSHOT_FROM"); shot_from = e ? atol(e) : 0; }
    if (shot_every && frame % shot_every == 0 && (long)frame >= shot_from) {
        char path[256];
        if (shot_from) mkdir("build/frames", 0755);
        snprintf(path, sizeof path, shot_from ? "build/frames/frame_%05llu.png" : "build/frame_%05llu.png",
                 (unsigned long long)frame);
        renderer_save_texture_tex(b, path);
        // a series (SCREENSHOT_FROM) runs on until LARECOMP_WINDOW_SHOT exits
        if (getenv("LARECOMP_EXIT_AFTER_SHOT") && !shot_from) exit_after_shot();
    }
    double now = SDL_GetTicks() / 1000.0;
    static double fps_iv = -1, prev_present, max_gap;
    if (fps_iv < 0) fps_iv = getenv("LARECOMP_FPS_INTERVAL") ? atof(getenv("LARECOMP_FPS_INTERVAL")) : 2.0;
    if (prev_present > 0 && now - prev_present > max_gap) max_gap = now - prev_present;
    static double hitch_ms = -1;  // LARECOMP_LOG_HITCH_MS=<ms>: every present gap over that (tests: hitches per run)
    if (hitch_ms < 0) hitch_ms = getenv("LARECOMP_LOG_HITCH_MS") ? atof(getenv("LARECOMP_LOG_HITCH_MS")) : 0;
    if (hitch_ms > 0 && prev_present > 0 && (now - prev_present) * 1000 > hitch_ms)
        LOG("[hitch] t=%.2f frame %llu gap %.0f ms\n", now, (unsigned long long)frame, (now - prev_present) * 1000);
    prev_present = now;
    pp_mark(PP_REST);  // (the fps line itself is not counted)
    {   // (SMRPG, LARECOMP_LOG_PERF=1) the menu's meter in the log: runtime/perf_meter.c
        extern void perf_meter_log_tick(void);
        perf_meter_log_tick();
    }
    if (now - last_fps_time >= fps_iv) {
        const char *screen = slow_screen_text();  // (every window, printed or not: each starts from the last)
        if (last_fps_time > 0)
            LOG("[vk] t=%.1f frame %llu %.1f fps max %.0fms level %s (%s%s%s)\n", now, (unsigned long long)frame,
                frames / (now - last_fps_time), max_gap * 1000.0, slow_place(), renderer_stats(), screen, pp_text());
        max_gap = 0;
        frames = 0;
        last_fps_time = now;
    }
    {   // (SMRPG) stereoscopic 3D: the frame is done - the next one's mode, separation and convergence (stereo.h)
        extern void vk_stereo_frame_done(bool was_on);
        static uint64_t last_ns;
        uint64_t ns = SDL_GetTicksNS();
        bool was_on = stereo_on();
        if (stereo_frame_end(last_ns ? (double)(ns - last_ns) / 1e9 : 1.0 / 60)) vk_stereo_release();
        vk_stereo_frame_done(was_on);
        last_ns = ns;
    }
    vk_textures_evict();  // (SMRPG: video memory under pressure, textures.c)
    // (SMRPG, issue #37: the photo every minute; and the textures counted every 2 s, here, so that a photo taken by
    // another thread when a submission fails has recent figures)
    static double count_at, mem_at = 60.0;
    if (now >= count_at || now >= mem_at) { vk_textures_count(); count_at = now + 2.0; }
    if (now >= mem_at) { vk_log_memory("playing"); mem_at = now + 60.0; }
    vk_sl_submit_end(frame);  // (SMRPG: NVIDIA Reflex, the frame's work handed to the recorder)
}

// The game thread's side of a present: the frame counters and the per-frame hooks (input, pacing, test hooks).
static void present_hooks(void) {
    total_frames++;
    g_frame_counter++;
    pace_frame();  // (pace.c: the game's 30 fps mode when frames don't fit 60)
    extern void input_frame(uint64_t frame);
    input_frame(total_frames);
    static long slow_ms = -1;  // LARECOMP_SIM_SLOW_FRAME_MS=<ms>: sleep per presented frame (simulate a slow machine)
    if (slow_ms < 0) slow_ms = getenv("LARECOMP_SIM_SLOW_FRAME_MS") ? atol(getenv("LARECOMP_SIM_SLOW_FRAME_MS")) : 0;
    static long slow_until = -1;  // LARECOMP_SLOW_FRAME_UNTIL=<frame>: the stall ends there (frame pacing recovery tests)
    if (slow_until < 0) slow_until = getenv("LARECOMP_SLOW_FRAME_UNTIL") ? atol(getenv("LARECOMP_SLOW_FRAME_UNTIL")) : 0;
    if (slow_ms > 0 && total_frames > 2600 && (!slow_until || (long)total_frames < slow_until)) SDL_Delay((Uint32)slow_ms);
    extern void fnprof_frame(uint64_t frame);
    fnprof_frame(total_frames);
    extern void warp_frame(uint64_t frame);
    warp_frame(total_frames);
    extern void reboot_test_frame(uint64_t frame);  // runtime/main.c (LARECOMP_REBOOT_AT)
    reboot_test_frame(total_frames);
    extern void save_editor_frame(uint64_t frame);
    save_editor_frame(total_frames);
    extern void vk_level_change_check(void);
    vk_level_change_check();
    static long debug_at = -1;
    if (debug_at < 0) { const char *e = getenv("LARECOMP_DEBUG_FRAME"); debug_at = e ? atol(e) : 0; }
    extern volatile int g_debug_frame_request;
    if (g_debug_frame_request) { g_debug_frame_request = 0; debug_at = (long)total_frames + 1; }
    // LARECOMP_DEBUG_FRAMES=<n> (with LARECOMP_DEBUG_FRAME / F9): dump n consecutive frames (build/pass_<frame>_NNN.png)
    static long debug_n = -1;
    if (debug_n < 0) { const char *e = getenv("LARECOMP_DEBUG_FRAMES"); debug_n = e && atol(e) > 1 ? atol(e) : 1; }
    g_debug_frame = debug_at && total_frames >= (uint64_t)debug_at && total_frames < (uint64_t)debug_at + (uint64_t)debug_n;
}

void backend_present(NvnTexture *t) {
    { extern void rt_battle_poll(void); rt_battle_poll(); }  // (SMRPG: is the battle still on? hle/battle_rate.c)
    g_last_presented = t;
    uint64_t frame = total_frames, t0 = plat_now_ns();
    // (SMRPG) NVIDIA Reflex's markers (vk_sl.cpp), by this frame's number: the game thread's frame ends here and its
    // work goes to the render thread; the present markers are the recorder's (record.c)
    vk_sl_sim_end(frame);
    if (rq_on()) rq_present(t, frame, true);
    else backend_present_now(t, frame);
    uint64_t t1 = plat_now_ns();
    g_present_ns += t1 - t0;  // (LARECOMP_LOG_PACE, pace.c)
    present_hooks();
    g_hooks_ns += plat_now_ns() - t1;
    pause_frame_end();  // (SMRPG: with the settings panel open the game waits here)
    // (SMRPG) the next frame starts: Reflex's sleep, then its simulation. The sleep is a wait, idle for the frame pacer.
    uint64_t t2 = plat_now_ns();
    vk_sl_sim_start(total_frames);
    g_blocked_ns += plat_now_ns() - t2;
}

// ================================================================== UI thread
void vk_exec_init(void);
void vk_shaders_init(void);

// The end of a validation run (LARECOMP_VK_VALIDATION, after backend_quit: the GPU idle, the pipeline cache kept):
// the debug messenger goes, then the process ends at once - no vkDestroyDevice / vkDestroyInstance, no atexit
// handlers, no DLL teardown. _exit() alone isn't enough on Windows: it ends in ExitProcess, which runs the layer's
// and the driver's DLL teardown after every other thread is gone, and with the Khronos layer on NVIDIA that left the
// process hung there and unkillable (one thread waiting, gigabytes of the layer's state).
static _Noreturn void validation_exit(void) {
    if (messenger) {
        PFN_vkDestroyDebugUtilsMessengerEXT f =
            (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_vk.inst, "vkDestroyDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerEXT m = messenger;
        messenger = VK_NULL_HANDLE;
        if (f) f(g_vk.inst, m, NULL);
    }
    LOG("[vk] validation run: ending without GPU teardown\n");
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32) || defined(__linux__)
    plat_terminate();
#endif
    _Exit(0);
}

// LARECOMP_EXIT_AFTER_SHOT: the test run ends with its shot. As it always did (_exit: no cache save), except under
// validation: backend_quit, then validation_exit.
static void exit_after_shot(void) {
#ifdef _WIN32
    { extern void plat_sampler_stop(void); plat_sampler_stop(); }  // (debug: LARECOMP_SAMPLE, platform/windows.c)
#endif
    fflush(stderr);
    if (validating) {
        backend_quit();
        validation_exit();
    }
    _exit(0);
}

// Quitting, before exit() (the window closed; also from exit() itself, quick_exit_handler): the render thread stops
// between items, so no image is acquired or presented any more; the recorder thread stops making driver calls (the
// packets it still had are dropped, record.c rec_quit) and is idle; then the GPU finishes and the pipeline cache is
// kept. All of it before exit() runs the atexit handlers and the libraries' destructors: a Vulkan layer loaded with
// the instance (the Steam overlay on the Steam Deck, #40) tears its swapchain state down there, and a present from
// the render thread after that crashed in vkQueuePresentKHR. The swapchain, surface and window are never destroyed
// explicitly: the process ends with them.
void backend_quit(void) {
    static atomic_flag once = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&once)) return;
    static int trace = -1;
    if (trace < 0) trace = getenv("LARECOMP_VK_TRACE") != NULL;
    if (trace) LOG("[vk] quit: stopping the render thread\n");
    rq_stop();
    if (trace) LOG("[vk] quit: stopping the flicker recorder\n");
    vk_flicker_stop();  // (diagnostics, LARECOMP_FLICKER=1: its comparing thread reads the recorded frames)
    if (trace) LOG("[vk] quit: stopping the recorder\n");
    rec_quit();  // (what it still had is dropped, not run: no submission or present after this; the queue idle for the wait)
    if (!g_vk.dev) return;
    if (trace) LOG("[vk] quit: waiting for the GPU\n");
    vk_fg_wait_presents();  // (SMRPG: the in-flight presents of AMD's swapchain)
    vk_device_wait_idle();
    if (trace) LOG("[vk] quit: saving the pipeline cache\n");
    vk_pipeline_cache_save();
}

// exit() from any thread: backend_quit (when the window close didn't already), then end the process without the DLL
// teardown (driver / validation-layer threads can stall it for minutes while the game's threads still run).
static void quick_exit_handler(void) {
    backend_quit();
    if (validating) validation_exit();
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32) || defined(__linux__)
    plat_terminate();
#endif
}

// (SMRPG) The player's screen aspect ratio: the window's, which is what is seen in every display mode (borderless, the
// monitor's; fullscreen, the chosen mode; windowed, the window: LARECOMP_WINDOW=2560x1080 tests an ultrawide).
// runtime/hle/unity_screen.c asks for it when Unity picks its resolution, at startup (ui_window_init applies the mode
// first), and so does the menu, to warn of a new aspect that will apply on the next launch. Minimized: the last one.
// Side by side at full width (nvn/stereo_view.h): the aspect of one half of the window.
double g_test_aspect;  // (tests: LARECOMP_SET "aspect=<thousandths>", the aspect given to the game)
double renderer_display_aspect(void) {
    if (g_test_aspect > 0) return g_test_aspect;
    static double last = 16.0 / 9.0;
    int w = 0, h = 0;
    // (minimized, or with a ridiculous size while minimizing: the previous aspect. The game's screen follows the window
    // while running, runtime/hle/unity_screen.c: with a title bar's aspect it asked for a screen 6000 wide)
    if (window && !(SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) && SDL_GetWindowSizeInPixels(window, &w, &h) &&
        w >= 64 && h >= 64)
        last = (double)stereo_view_width(stereo_mode_wanted(), w) / (double)h;
    return last;
}

void ui_window_init(void) {
    if (window) return;
    atexit(quick_exit_handler);
    settings_load();
    input_apply_background();  // controllers in the background: "Allow background inputs" (Controls tab)
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) FATAL("SDL_Init: %s\n", SDL_GetError());
    input_load_user_mappings();
    int win_w = 1280, win_h = 720;
    if (getenv("LARECOMP_WINDOW")) sscanf(getenv("LARECOMP_WINDOW"), "%dx%d", &win_w, &win_h);
    SDL_WindowFlags wflags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (getenv("LARECOMP_HIDDEN")) wflags |= SDL_WINDOW_HIDDEN;
    {   // scripted test runs (user input ignored: runtime/hle/input.c input_user_blocked) open without taking the
        // keyboard focus from whatever the player is doing
        const char *v = getenv("LARECOMP_NO_USER_INPUT");
        bool scripted = v ? atoi(v) != 0 : (getenv("LARECOMP_INPUT") || getenv("LARECOMP_DOORJUMP_TEST") || getenv("LARECOMP_PLACE") ||
                                            getenv("LARECOMP_HOST_INPUT") || getenv("LARECOMP_BIND_TEST"));
        if (scripted) SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
    }
    window = SDL_CreateWindow("" APP_NAME "", win_w, win_h, wflags);
    if (!window) FATAL("SDL_CreateWindow: %s\n", SDL_GetError());
    rt_window_icon(window);
    // the Fullscreen setting applies from the start screen on (not only once the game runs); test windows stay windows
    {   // (SMRPG) the display mode (windowed, borderless, fullscreen) and its resolution, before the game asks for its
        // own (runtime/ui/menu.mm; test windows don't change)
        extern void menu_apply_window_mode_now(void *win);
        menu_apply_window_mode_now(window);
    }
    vk_sl_start();  // (SMRPG: NVIDIA Streamline must start before the instance; vk_sl.cpp)
    create_instance();
    void *hwnd = NULL;  // (SMRPG: with Streamline, its surface proxy keeps the surface's window, which DLSS-G presents to)
#ifdef _WIN32
    hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
#endif
    if (!vk_sl_create_surface(hwnd, g_vk.inst, &g_vk.surface) && !SDL_Vulkan_CreateSurface(window, g_vk.inst, NULL, &g_vk.surface))
        FATAL("SDL_Vulkan_CreateSurface: %s\n", SDL_GetError());
    pick_device();
    create_device();
    create_swapchain();
    vk_exec_init();
    vk_shaders_init();
}

SDL_Window *ui_window(void) { return window; }
bool ui_window_focused(void) { return window && (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS); }  // (any thread, for a log)

void backend_init(void) {
    while (!atomic_load(&ui_ready)) SDL_Delay(1);
    LOG("[vk] %s, swapchain %ux%u\n", g_vk.props.deviceName, g_vk.sc_extent.width, g_vk.sc_extent.height);
}

// ---- in-place reboot (runtime/main.c teardown; main thread, guest threads stopped)
void backend_reset(void) {
    if (!g_vk.dev) return;
    rq_drain();  // (the render thread: everything queued ran; it idles while the game is down)
    rec_drain();  // (the recorder: everything the render thread queued is recorded and submitted)
    vk_fg_wait_presents();  // (SMRPG: the in-flight presents of AMD's swapchain)
    vk_device_wait_idle();
    extern void vk_textures_reset(void);
    extern void vk_exec_reset(void);
    vk_textures_reset();
    vk_exec_reset();
    g_last_presented = NULL;
}
void backend_guest_memory_reset(void) {}  // (exec.c re-imports the heap on first use)
void backend_clear_window(void) {
    if (rq_stopping()) return;
    rq_drain();
    static const float black[4] = {0, 0, 0, 1};
    if (g_vk.dev && vk_frame_begin(black)) vk_frame_end(NULL);
}

int ui_run(void) {
    ui_window_init();
    atomic_store(&ui_ready, true);
    for (;;) {
        if (rt_reboot_requested()) return rt_reboot_requested();  // (runtime/main.c tears the game down)
        SDL_Event e;
        while (SDL_WaitEventTimeout(&e, 16)) {
            input_rumble_poll();
            if (e.type == SDL_EVENT_QUIT) {
                input_rumble_stop();
                input_led_stop();
                LOG("window closed\n");
                backend_quit();  // (before exit(): see there)
                exit(0);
            }
            extern bool input_user_blocked(const SDL_Event *e);
            if (input_user_blocked(&e)) continue;  // scripted test runs: the real keyboard / mouse / pads do nothing (as metal.m)
            input_cursor_event(&e);
            if (menu_handle_event(&e)) continue;
            input_handle_event(&e);
        }
        menu_apply_window_requests(window);
        {
            extern void input_cursor_idle(void);  // (SMRPG: the cursor hides after a while without mouse use)
            input_cursor_idle();
        }
        {   // (SMRPG) the game's screen follows the window if its aspect changes (runtime/hle/unity_screen.c)
            extern void rt_unity_screen_follow(void);
            rt_unity_screen_follow();
        }
        input_rumble_poll();
        input_led_poll();
    }
}
