// Vulkan backend for the NVN layer (Windows; macOS uses runtime/nvn/metal.m + renderer.m).
// Files: device.c (instance, window, swapchain, present, screenshots, ImGui hooks), textures.c (images, uploads,
// views), exec.c (command execution: passes, draws, clears, copies, compute), shaders.c (GLSL -> SPIR-V, programs,
// pipelines). Mirrors the Metal backend's behaviour; differences are noted where they happen.
//
// Synchronisation model: every image lives in VK_IMAGE_LAYOUT_GENERAL, and a full memory barrier separates
// render passes, copies and dispatches (Metal tracks these hazards itself). Submissions are numbered; a timeline
// semaphore signals each number, which is what NVN fences (renderer_fence_seq / renderer_wait_seq) wait for.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#if __has_include(<vma/vk_mem_alloc.h>)
#include <vma/vk_mem_alloc.h>
#else
#include <vk_mem_alloc.h>  // (Debian / Ubuntu libvulkan-memory-allocator-dev)
#endif

#include "../nvn.h"
#include "../maxwell/shader.h"

void vk_device_fault_report(void);
#define VK_CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { if (r_ == VK_ERROR_DEVICE_LOST) vk_device_fault_report(); \
    FATAL("%s failed: %d (%s:%d)\n", #x, r_, __FILE__, __LINE__); } } while (0)

typedef struct {
    VkInstance inst;
    VkPhysicalDevice phys;
    VkDevice dev;
    VkQueue queue;
    uint32_t qfam;
    uint32_t ts_bits;          // the queue's timestampValidBits (0: no timestamps)
    VmaAllocator vma;
    VkPhysicalDeviceProperties props;
    VkPipelineCache pcache;
    VkSemaphore timeline;      // value = last completed submission number
    VkCommandPool pool;        // render thread only
    bool custom_border, divisor, host_import, dmabuf;
    // VK_EXT_vertex_input_dynamic_state (exec.c): the vertex layout is set per draw (vkCmdSetVertexInputEXT), not
    // baked into each pipeline - fewer pipelines. Off: no extension / feature, or LARECOMP_VK_DYN_VERTEX=0.
    bool vids;
    PFN_vkCmdSetVertexInputEXT set_vertex_input;
    // LARECOMP_VK_GPL_PROBE=1 only (exec.c gpl_probe, measurement): VK_EXT_graphics_pipeline_library enabled
    bool gpl_probe;
    bool map_placed, unmap_reserve;  // VK_EXT_map_memory_placed: driver memory mapped at a given address (exec.c guest_heap_dmabuf)
    bool ssbo_chunks;  // stores and atomics from fragment and vertex shaders (exec.c: the heap in chunks counts misses)
    bool lazy_heap, bda;  // the heap imported chunk by chunk (device.c lazy_heap_predicted), buffer device addresses enabled for it
    bool heap_probe;      // one import tried at the start, lazy chunks if it runs out of memory (exec.c whole_import_probe_oom)
    bool heap_block;      // (Linux) the heap as one block of driver memory, of this memory type (device.c heap_block_choose)
    int heap_block_type;
    // on by default on integrated GPUs only (device.c; LARECOMP_VK_LEAN_USAGE / LARECOMP_VK_SMAA_STENCIL /
    // LARECOMP_NO_FRAME_CLEAR =0 / =1 override):
    bool lean_usage;      // colour images list their view formats instead of a bare MUTABLE_FORMAT (textures.c create_image)
    bool smaa_stencil;    // SMAA's weights pass only where the edge pass found edges (exec.c post_process)
    bool no_frame_clear;  // scene targets not cleared at their first use in each frame (textures.c renderer_texture_frame_fresh)
    // window
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat sc_format;
    VkExtent2D sc_extent;
    uint32_t sc_count;
    // (SMRPG: the swapchain can have more images than requested - with LSFG, FIFO and more images - and one acquired
    // outside these tables would crash the game inside vkCmdBlitImage)
#define VK_SC_MAX 16
    VkImage sc_images[VK_SC_MAX];
    VkImageView sc_views[VK_SC_MAX];
    // (SMRPG) HDR: with "HDR" on and a display that offers HDR10 (VK_EXT_swapchain_colorspace), the swapchain is
    // A2B10G10R10 + ST2084 (PQ); the window (game + menu) is drawn into hdr_img, in the usual SDR format (win_format),
    // and vk_frame_end encodes it (exec.c vk_hdr_encode). win_format: the format the window is drawn in (the first SDR
    // swapchain's: the present and ImGui pipelines don't change when HDR is turned on or off).
    VkFormat win_format;
    bool hdr_ext, hdr_active, hdr_wanted;
    bool lsfg_features;  // (SMRPG) the GPU has what the Lossless Scaling shaders need (vk_lsfg.c)
    bool sc_lsfg;        // (SMRPG) the swapchain was made for Lossless Scaling generation (FIFO, more images)
    uint32_t sc_lsfg_extra;  // (SMRPG) how many extra images
    bool sc_vsync;       // (SMRPG) the V-sync setting the swapchain was made with (vk_frame_begin recreates on a change)
    bool d3d_wanted;     // (SMRPG) LeiaSR display was the saved (or LARECOMP_STEREO=3 forced) mode at startup: the
                         // two extensions below were asked for (device.c create_device)
    bool d3d_share;      // (SMRPG) VK_KHR_external_memory_win32 enabled: images shared with Direct3D (vk_leia.c)
    bool d3d_fence;      // (SMRPG) VK_KHR_external_semaphore_win32 enabled too: a Direct3D fence as a timeline semaphore
    bool budget_ext;     // (SMRPG) VK_EXT_memory_budget enabled: what the process uses, according to the driver (vk_lsfg.c)
    VkImage hdr_img;
    VmaAllocation hdr_mem;
    VkImageView hdr_view;
    VkExtent2D hdr_extent;
} VkG;
void vk_log_memory(const char *why);  // (device.c: per-heap budget and use, at start and on allocation failures)
// (SMRPG, issue #37: the same photo says who holds the memory)
void vk_log_memory_failed(const char *why);  // (device.c) a submission failed or the GPU is lost: the photo, once
typedef struct {  // what the game's textures held, and the settings that cost the most, as the render thread counted them
    uint64_t textures, could_go;  // bytes filled from the game's memory; of those, what eviction could take just then
    uint64_t drawn, hd;           // bytes the GPU draws or writes; bytes of HD replacements
    uint32_t w, h;                // the internal resolution the targets are made at
    int stereo;                   // STEREO_*
    bool hd_on, dump_on;
    uint64_t at_ns;               // when (plat_now_ns)
} VkMemCount;
void vk_textures_count(void);                // (textures.c, render thread alone)
bool vk_textures_counted(VkMemCount *out);   // (any thread) the last count; false: none yet
// (exec.c, any thread) the upload ring's chunks, and of those the ones outside video memory
void vk_ring_count(uint32_t *n, uint64_t *bytes, uint32_t *sys_n, uint64_t *sys_bytes);
extern VkG g_vk;

// ---- submissions (exec.c)
// Work is recorded into the current command buffer; uploads go into a separate one that runs first.
VkCommandBuffer vk_cmd(void);         // current command buffer (outside any rendering unless exec.c began one)
VkCommandBuffer vk_upload_cmd(void);  // upload command buffer of the pending submission
uint64_t vk_pending_seq(void);        // number the pending submission will get
uint64_t vk_completed_seq(void);
void vk_wait_seq(uint64_t seq);
void vk_full_barrier(VkCommandBuffer cb);
void vk_end_pass(void);
void vk_submit_extra(VkSemaphore wait, VkSemaphore signal, VkCommandBuffer extra);  // submit + one more cb (present)
// (SMRPG) the next submission also signals sem's signal_value and/or waits for its wait_value (0: not): another API's
// timeline fence (vk_leia.c)
void vk_submit_external_sync(VkSemaphore sem, uint64_t signal_value, uint64_t wait_value);
// GPU timer (exec.c gpu_timer_add): the window image's submission starts its counted work here (after its acquire wait)
void vk_gpu_timer_window_start(void);
bool vk_gpu_split_ns(uint64_t out[4]);  // cumulative: game GPU ns, window GPU ns, frame spans' ns, frames; false: no timer
uint64_t vk_cum_wait_ns(void);          // cumulative vk_wait_seq time
// (device.c) CPU time blocked presenting, cumulative ns: [0] frame slot's fence, [1] window image acquire, [2] present;
// [3]: frames presented
extern uint64_t g_vk_frame_waits[4];

// Transient GPU-visible memory that lives until the submission it was allocated for completes.
typedef struct { VkBuffer buf; uint64_t off; void *ptr; } VkSpan;
VkSpan vk_transient(uint64_t size, uint64_t align);
VkSpan vk_transient_copy(const void *data, uint64_t size, uint64_t align);
VkSpan vk_readback(uint64_t size);  // host-cached GPU -> CPU staging (read right after the copy completes)
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout layout);

// ---- textures (textures.c)
typedef struct TexBackend {
    VkImage image;
    VmaAllocation mem;
    VkFormat format;
    VkImageViewType base_type;
    uint32_t width, height, depth, layers, levels, samples;
    VkImageAspectFlags aspect;
    bool gpu_owned, uploaded, dynamic;
    uint64_t data_hash, sample_hash, checked_frame, full_frame;
    uint32_t wgen;  // page write tracking generation at the last upload check (textures.c)
    bool scalable, presented;
    uint64_t touched_frame, frame_cleared;
    uint32_t level_gen;
    float sx, sy;        // the scale the contents were drawn at (scalable textures)
    float ax, ay;        // the allocation scale (the image's size; Dynamic: the contents use a part of it)
    void *pending_rgba;  // host-produced pixels (video) waiting to be uploaded on the render thread
    uint32_t pending_w, pending_h, pending_stride;
    bool pending_nv12;        // pending_rgba holds NV12 (Y, then UV at pending_uv_off): converted on the GPU
    uint32_t pending_uv_off;
    uint8_t astc_bw, astc_bh;  // ASTC without GPU support: decoded to RGBA8 on upload (runtime/nvn/astc.c)
    bool astc_srgb;
    int tp;              // runtime/nvn/texpatch.c: 0 not checked yet, -1 none, else known UI texture + 1
    uint32_t tp_gen;     // texpatch_generation() it was last uploaded with
    int reg;  // slot in textures.c's live list + 1 (a reboot destroys them all)
    // (g_vk.lean_usage) the only formats views of this image may have: nview_fmt 0 = any compatible one
    VkFormat view_fmt[2];
    uint8_t nview_fmt;
    // (SMRPG) HD textures (vulkan/texpack.c): the image is that of a PNG from the textures folder, rx / ry times the
    // original; rkey, the hash of the game data it replaces
    bool replaced;
    uint64_t rkey;
    float rx, ry;
    // (SMRPG) the last frame a draw or copy used it (vk_tex), and whether its image was given back under video memory
    // pressure (textures.c vk_textures_evict: made and filled again at its next use)
    uint64_t used_frame;
    bool evicted;
    bool stale;  // (SMRPG, stereoscopic 3D) the texture changed size while this was the other eye's: made again at its next use
} TexBackend;

// (SMRPG) stereoscopic 3D (textures.c): the right eye's own images of what the GPU draws
bool vk_stereo_fork(NvnTexture *t);
void vk_stereo_swap(void);
void vk_stereo_release(void);
int vk_stereo_pairs(void);
TexBackend *vk_stereo_other(NvnTexture *t);

// (SMRPG) vulkan/texpack.c
uint64_t texpack_key(const uint8_t *data, uint32_t row_bytes, uint32_t nrows, uint64_t pitch, uint32_t w, uint32_t h, uint32_t fmt);
const char *texpack_lookup(uint64_t key);
bool texpack_active(void);
uint8_t *texpack_load(const char *path, uint32_t *w, uint32_t *h);
void texpack_dump_rgba(uint64_t key, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t fmt);
void texpack_dump_rgba_own(uint64_t key, uint8_t *rgba, uint32_t w, uint32_t h, uint32_t fmt);  // (takes the copy over)
void texpack_dump_quit(void);  // (at exit: drain up to 3 s, then stop the dump thread; registered with atexit)
// vulkan/textures.c: replacing (and restoring) a texture's image
bool vk_texpack_replace(NvnTexture *t, uint64_t key, const char *path);
void vk_texpack_unreplace(NvnTexture *t);
bool vk_texpack_candidate(NvnTexture *t);

TexBackend *vk_tex(NvnTexture *t, bool for_render);  // backend image (uploads CPU contents unless for_render)
VkFormat vk_format(uint32_t nvn_format);
VkFormat vk_image_format(uint32_t nvn_format, VkImageAspectFlags *aspect);  // (shader preparation)
void vk_pipeline_cache_save(void);
bool vk_format_alpha_one(uint32_t nvn_format);
// View of t (optionally through an NVN texture view) for rendering or sampling.
VkImageView vk_view(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype);
VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0, uint32_t nlv, uint32_t ly0,
                          uint32_t nly, VkComponentMapping sw, VkImageAspectFlags aspect);
VkImageView vk_dummy_view(int textype);
VkImageView vk_magenta_view(int textype);
VkImageView vk_dummy_depth_view(int textype);  // shadow (depth compare) slots: 1x1 depth, cleared to 1.0
bool vk_format_depth_compare(VkFormat f);  // SAMPLED_IMAGE_DEPTH_COMPARISON
bool vk_tex_depth_compare(NvnTexture *t);  // t's image can be sampled with a depth compare
VkFormat vk_view_format(TexBackend *b, VkFormat want);  // want, or the image's own format where want isn't allowed
void vk_convert_nv12(TexBackend *b, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off);  // exec.c
VkImageView vk_dummy_color_view(uint32_t w, uint32_t h, uint32_t samples);
VkSampler vk_sampler(NvnSamplerDesc *d);
VkSampler vk_default_sampler(bool linear);
void vk_image_init_layout(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect);
// Destruction once every submission that may use the object has completed.
void vk_defer_image(VkImage img, VmaAllocation mem);
void vk_defer_view(VkImageView v);
void vk_defer_buffer(VkBuffer b, VkDeviceMemory m);  // raw memory (an import); destroyed once the pending submission is done
void vk_views_forget(TexBackend *b);  // drop (deferred) the cached views of an image being replaced
uint64_t vk_frame_counter(void);
void vk_textures_evict(void);  // (SMRPG, textures.c: at the end of each frame, render thread)
bool vk_vram_pressure(uint64_t *used, uint64_t *budget);  // (SMRPG, device.c)

// ---- shaders / pipelines (shaders.c)
VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name);  // NULL on failure (logged)
VkShaderModule vk_builtin_shader(const char *name);  // internal shaders (clear, copy, present)

// ---- device / window (device.c)
void vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);
