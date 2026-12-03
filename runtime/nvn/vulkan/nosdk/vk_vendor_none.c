// (SMRPG) Linux: AMD FSR and its frame generation (vk_fsr.cpp, vk_fg.cpp) are the AMD SDK's DLLs for Windows, and
// NVIDIA Streamline (vk_sl.cpp: DLSS, DLSS Frame Generation, Reflex) is Windows only too. The Makefile builds this file
// instead of those three on Linux. Outwardly it is the same as Windows without the DLLs: "not available" in the menu,
// one graphics queue and Vulkan's own instance, device and swapchain (vk_sl.cpp with Streamline off).
// Kept out of the folder's wildcard (nosdk/): on Windows the real files are built.
#ifndef _WIN32
#include "../../../ui/tr.h"
#include "../vk.h"
#include "../vk_fg.h"
#include "../vk_fsr.h"
#include "../vk_sl.h"

// ------------------------------------------------------------------ AMD FSR (vk_fsr.cpp)
const FsrApi *vk_fsr_api(void) { return NULL; }
bool vk_fsr_pick_version(uint64_t create_desc_type, int want, void *override_out) {
    (void)create_desc_type, (void)want, (void)override_out;
    return false;
}
bool vk_fsr_available(void) { return false; }
bool vk_fsr_init(VkPhysicalDevice phys, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
    (void)phys, (void)dev, (void)gdpa;
    return false;
}
void vk_fsr_jitter(uint64_t index, uint32_t render_w, uint32_t display_w, float *jx, float *jy) {
    (void)index, (void)render_w, (void)display_w;
    *jx = *jy = 0;
}
void vk_fsr_record(VkCommandBuffer cb, const void *dispatch) { (void)cb, (void)dispatch; }
void vk_fsr_release(void) {}
void vk_fsr_set_queue(VkQueue q) { (void)q; }
const char *vk_fsr_status(void) { return tr("not available on Linux (AMD FSR 3 and 4 are for Windows)"); }
uint64_t vk_fsr_vram(void) { return 0; }  // (runtime/perf_meter.c)

// ------------------------------------------------------------------ AMD frame generation (vk_fg.cpp)
// (vk_fg_hudless_wanted and vk_fg_hudless are in device.c)
uint64_t vk_fg_vram(void) { return 0; }
bool vk_fg_dll(void) { return false; }
uint32_t vk_fg_queue_count(void) { return 1; }
bool vk_fg_layer_blocks(void) { return false; }
void vk_fg_queues(VkQueue game, uint32_t family, VkQueue present, VkQueue acquire) {
    (void)game, (void)family, (void)present, (void)acquire;
}
bool vk_fg_usable(void) { return false; }
bool vk_fg_active(void) { return false; }
bool vk_fg_generating(void) { return false; }
bool vk_fg_rebuild_wanted(void) { return false; }
VkResult vk_fg_create_swapchain(const VkSwapchainCreateInfoKHR *ci, VkSwapchainKHR *sc) {
    (void)ci, (void)sc;
    return VK_ERROR_FEATURE_NOT_PRESENT;
}
void vk_fg_destroy_swapchain(VkSwapchainKHR sc) { (void)sc; }
VkResult vk_fg_get_images(VkSwapchainKHR sc, uint32_t *n, VkImage *img) {
    (void)sc, (void)n, (void)img;
    return VK_ERROR_FEATURE_NOT_PRESENT;
}
VkResult vk_fg_acquire(VkSwapchainKHR sc, uint64_t timeout, VkSemaphore sem, uint32_t *idx) {
    (void)sc, (void)timeout, (void)sem, (void)idx;
    return VK_ERROR_FEATURE_NOT_PRESENT;
}
VkResult vk_fg_present(VkQueue queue, const VkPresentInfoKHR *pi) {
    (void)queue, (void)pi;
    return VK_ERROR_FEATURE_NOT_PRESENT;
}
void vk_fg_prepare_record(VkCommandBuffer cb, const void *prepare) { (void)cb, (void)prepare; }
void vk_fg_frame_end_record(VkCommandBuffer cb, const void *unused) { (void)cb, (void)unused; }
void vk_fg_wait_presents(void) {}
void vk_fg_release(void) {}
const char *vk_fg_status(void) { return tr("not available on Linux (AMD frame generation is for Windows)"); }

// ------------------------------------------------------------------ NVIDIA Streamline (vk_sl.cpp), always off
void vk_sl_start(void) {}
bool vk_sl_on(void) { return false; }
VkResult vk_sl_create_instance(const VkInstanceCreateInfo *ci, VkInstance *inst) { return vkCreateInstance(ci, NULL, inst); }
bool vk_sl_create_surface(void *hwnd, VkInstance inst, VkSurfaceKHR *surface) {
    (void)hwnd, (void)inst, (void)surface;
    return false;  // (SDL's surface)
}
void vk_sl_physical(VkInstance inst, VkPhysicalDevice phys, uint32_t vendor) { (void)inst, (void)phys, (void)vendor; }
VkResult vk_sl_create_device(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci, VkDevice *dev) {
    return vkCreateDevice(phys, ci, NULL, dev);
}
void vk_sl_device_ready(VkDevice dev, VkQueue game) { (void)dev, (void)game; }
VkResult vk_sc_create(const VkSwapchainCreateInfoKHR *ci, VkSwapchainKHR *sc) {
    return vkCreateSwapchainKHR(g_vk.dev, ci, NULL, sc);
}
void vk_sc_destroy(VkSwapchainKHR sc) { vkDestroySwapchainKHR(g_vk.dev, sc, NULL); }
VkResult vk_sc_images(VkSwapchainKHR sc, uint32_t *n, VkImage *img) { return vkGetSwapchainImagesKHR(g_vk.dev, sc, n, img); }
VkResult vk_sc_acquire(VkSwapchainKHR sc, uint64_t timeout, VkSemaphore sem, uint32_t *idx) {
    return vkAcquireNextImageKHR(g_vk.dev, sc, timeout, sem, VK_NULL_HANDLE, idx);
}
VkResult vk_device_wait_idle(void) { return vkDeviceWaitIdle(g_vk.dev); }
VkResult vk_sc_present(VkQueue q, const VkPresentInfoKHR *pi, uint64_t frame) {
    (void)frame;
    return vkQueuePresentKHR(q, pi);
}
void vk_sl_sim_start(uint64_t frame) { (void)frame; }
void vk_sl_sim_end(uint64_t frame) { (void)frame; }
void vk_sl_submit_end(uint64_t frame) { (void)frame; }
bool vk_sl_dlss_available(void) { return false; }
bool vk_sl_fg_available(void) { return false; }
bool vk_sl_reflex_available(void) { return false; }
bool vk_sl_fg_loaded(void) { return false; }
bool vk_sl_fg_generating(void) { return false; }
void vk_sl_fg_set_loaded(bool on) { (void)on; }
void vk_sl_fg_off(void) {}
void vk_sl_frame_record(VkCommandBuffer cb, const void *frame) { (void)cb, (void)frame; }
void vk_sl_frame_end_record(VkCommandBuffer cb, const void *frame) { (void)cb, (void)frame; }
const char *vk_sl_dlss_status(void) { return tr("not available on Linux (NVIDIA DLSS is for Windows here)"); }
const char *vk_sl_fg_status(void) { return tr("not available on Linux (NVIDIA DLSS is for Windows here)"); }
const char *vk_sl_reflex_status(void) { return tr("not available on Linux (NVIDIA DLSS is for Windows here)"); }
#endif
