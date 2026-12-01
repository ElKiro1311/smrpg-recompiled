// (SMRPG) NVIDIA Streamline on NVIDIA GPUs: DLSS as anti-aliasing (DLAA, or DLSS upscaling to the internal resolution),
// DLSS Frame Generation and Reflex (vulkan/vk_sl.cpp). Off on every other GPU, without its signed DLLs next to the
// executable, or with LARECOMP_SL=0: then every call below goes straight to Vulkan, as before.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "vk_fsr.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- start (device.c ui_window_init, in this order; the UI thread)
void vk_sl_start(void);  // before the instance: an NVIDIA adapter, the DLLs there and signed, slInit
bool vk_sl_on(void);     // Streamline is in charge: the instance, device, surface and swapchain go through its proxies
VkResult vk_sl_create_instance(const VkInstanceCreateInfo *ci, VkInstance *inst);
// the window's surface through Streamline's proxy (it keeps the surface's window); false: not on, SDL makes it
bool vk_sl_create_surface(void *hwnd, VkInstance inst, VkSurfaceKHR *surface);
void vk_sl_physical(VkInstance inst, VkPhysicalDevice phys, uint32_t vendor);  // the GPU pick_device chose
VkResult vk_sl_create_device(VkPhysicalDevice phys, const VkDeviceCreateInfo *ci, VkDevice *dev);
void vk_sl_device_ready(VkDevice dev, VkQueue game);  // which features run on this GPU; Reflex (game: the game queue)

// ---- the window's swapchain: always through these (Streamline's proxies while it is on, Vulkan's otherwise)
VkResult vk_sc_create(const VkSwapchainCreateInfoKHR *ci, VkSwapchainKHR *sc);
void vk_sc_destroy(VkSwapchainKHR sc);
VkResult vk_sc_images(VkSwapchainKHR sc, uint32_t *n, VkImage *img);
VkResult vk_sc_acquire(VkSwapchainKHR sc, uint64_t timeout, VkSemaphore sem, uint32_t *idx);
// (recorder thread, under the queue lock) frame: the present's number (its Reflex present markers); UINT64_MAX: none
VkResult vk_sc_present(VkQueue q, const VkPresentInfoKHR *pi, uint64_t frame);
VkResult vk_device_wait_idle(void);

// ---- Reflex markers (PC latency) and sleep, by frame number (the game thread's present count)
void vk_sl_sim_start(uint64_t frame);   // game thread, as its next frame starts: Reflex sleep, simulation start
void vk_sl_sim_end(uint64_t frame);     // game thread, at its present: simulation end, render submit start
void vk_sl_submit_end(uint64_t frame);  // render thread, the frame's work handed to the recorder: render submit end

// ---- DLSS and DLSS Frame Generation
bool vk_sl_dlss_available(void);  // DLSS runs on this GPU (exec.c, menu)
bool vk_sl_fg_available(void);    // DLSS Frame Generation runs on this GPU (RTX 40 and later)
bool vk_sl_reflex_available(void);
bool vk_sl_fg_generating(void);   // DLSS-G generating now (the FPS counter)
bool vk_sl_fg_loaded(void);       // the swapchain was made with DLSS-G loaded (its proxy owns the presents)
// (device.c create_swapchain, the GPU idle and the old swapchain gone) DLSS-G loaded or not for the next swapchain:
// unloaded it costs nothing; loaded, the frames go through its own swapchain even while it generates nothing
void vk_sl_fg_set_loaded(bool on);
void vk_sl_fg_off(void);          // (device.c, the GPU idle) no generation, before the swapchain goes away

// The frame's camera from URP's view-projections (exec.c fsr_camera_scan), by columns (clip = vp * world)
typedef struct {
    float vp[4][4];       // this frame's (unjittered)
    float vp_prev[4][4];  // the previous frame's, as the motion vectors were drawn with
    float pos[3], up[3], right[3], fwd[3];
    float fov_y, znear, zfar;
    int ok;               // 0: no camera this frame (no generation)
} SlCamera;

// What the recorder thread's packet records on every frame with DLSS (exec.c fsr_dispatch -> vk_sl_frame_record)
typedef struct {
    FsrDispatch f;                         // the same inputs as AMD FSR's (color, depth, motion vectors, jitter...)
    VkImageView color_view, depth_view, mv_view;
    uint64_t frame;                        // the frame number (its present's), for Streamline's frame token
    int mode;                              // 0 DLAA, 1 quality, 2 balanced, 3 performance, 4 ultra performance
    bool dlss;                             // evaluate DLSS (the anti-aliasing)
    bool fg;                               // DLSS-G is loaded: its inputs and options for this frame
    bool paused;                           // the runtime menu is open: no generation
    int pic[4];                            // where the game image is in the window (x, y, width, height)
    FsrImage hudless;                      // the window without the runtime menu (image 0: none)
    VkImageView hudless_view;
    uint32_t win_w, win_h;                 // the swapchain's size
    SlCamera cam;
} SlFrame;
void vk_sl_frame_record(VkCommandBuffer cb, const void *frame);     // (recorder thread) an SlFrame
void vk_sl_frame_end_record(VkCommandBuffer cb, const void *frame); // (recorder) a uint64_t: frames without one, no FG

const char *vk_sl_dlss_status(void);    // for the menu
const char *vk_sl_fg_status(void);
const char *vk_sl_reflex_status(void);

#ifdef __cplusplus
}
#endif
