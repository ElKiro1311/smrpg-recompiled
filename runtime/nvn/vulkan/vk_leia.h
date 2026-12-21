// (SMRPG) Stereoscopic 3D on LeiaSR displays: see vk_leia.c.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

// (any thread, the menu) the display's software is installed on this PC; and why the mode is not running ("" if it
// is, or has not been tried yet)
bool vk_leia_installed(void);
const char *vk_leia_status(void);
// ---- the render thread, outside any rendering
// The two images of a w x h window in format fmt: a, 2w x h, where both eyes are drawn side by side, and b, w x h,
// where the woven picture comes out. Makes (or makes again, for another size) the runtime's context, the Direct3D
// device and the weaver. false: not possible (vk_leia_status says why), until vk_leia_idle.
// (true: vk_leia_images has nothing to make - it may be called inside a rendering)
bool vk_leia_same(uint32_t w, uint32_t h, VkFormat fmt, void *hwnd);
bool vk_leia_images(uint32_t w, uint32_t h, VkFormat fmt, void *hwnd, VkImage *a, VkImageView *av, VkImage *b, VkImageView *bv);
// a -> b. With the fence (vk_leia_fence_value): Vulkan's drawing of a submitted with that value to signal; returns with
// the weave queued, signalling vk_leia_woven_value. Without: Vulkan must be done drawing a (submitted and waited for);
// returns with Direct3D done with b.
bool vk_leia_weave(void);
// (Windows) Vulkan and Direct3D take turns through a shared fence: the value the frame's Vulkan work signals before
// vk_leia_weave (false: no such fence, the CPU waits; the value is spent when given out, so a failed weave never
// hands it out again), and the one the weave signalled, for the copy to wait for
bool vk_leia_fence_value(VkSemaphore *sem, uint64_t *value);
uint64_t vk_leia_woven_value(void);
// Another 3D mode, or none: everything above is released (the display goes back to 2D)
void vk_leia_idle(void);
