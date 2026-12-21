// (SMRPG, diagnostics) The flicker recorder: LARECOMP_FLICKER=1. See vk_flicker.c.
#pragma once
#include "vk.h"

enum {
    FLK_SKIPPED = 1,   // the draw was left out (a program or pipeline still building...)
    FLK_PATCHED = 2,   // a constant buffer of it got the eye's camera
    FLK_REFUSED = 4,   // ... or had a place known to hold one, and what is there now did not pass as a camera
    FLK_LEARNED = 8,   // a new place was learned at this draw
    FLK_SCREEN = 16,   // a pass that draws the screen (stereo_pass)
    FLK_MIRROR = 32,   // ... or a reflection
};
typedef struct {
    uint64_t fs_hash, tex;        // the fragment shader; the views of the textures it samples, hashed
    uint32_t vs, fs;              // the shaders' code addresses (low half)
    uint32_t count, inst;         // vertices or indices
    uint16_t rtw, rth;            // the target's size
    uint8_t flags, eye, patched, pad;
} FlickerDraw;

extern bool g_flicker;  // recording (read once, at the first frame)
void vk_flicker_draw(const FlickerDraw *d);
void vk_flicker_eyes(TexBackend *l, TexBackend *r, const float crop[4], bool flip);
void vk_flicker_frame(VkCommandBuffer cb, VkImage win, VkExtent2D ext);
void vk_flicker_stop(void);  // (quitting: the comparing thread ends and is waited for; device.c backend_quit)
