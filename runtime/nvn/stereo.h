// (SMRPG) Stereoscopic 3D: the game drawn from two cameras, one per eye (Menu > Video > Display > "3D").
//
// How it works. The game draws one view. With 3D on, the Vulkan backend runs each of the game's command lists twice
// (vulkan/exec.c backend_execute): once for the left eye and once for the right, each into its own images of whatever
// the GPU draws (vulkan/textures.c vk_stereo_fork). The two runs differ in one thing only: the camera. The game hands
// its shaders the camera as matrices in its uniform buffers (URP's unity_MatrixVP, the projection, their inverses...);
// the copy of a uniform buffer a draw binds gets those matrices replaced by the eye's (stereo_scan / stereo_patch
// below). So everything a shader derives from the camera - positions, screen coordinates, the world position rebuilt
// from the depth buffer by decals, soft particles and fog - is that eye's: lighting and shadows come out right without
// per-shader fixes. A pond's reflection, drawn first into a square image of its own with the camera mirrored in the
// water, gets each eye's camera the same way. Matrices that are not a camera of the screen's shape (the sun's shadow map, a spot light's,
// bones, the interface's orthographic projection) are left alone, so shadow maps are drawn once per eye but identical,
// and the interface sits at the screen's depth in both eyes.
//
// The eye's camera is the game's moved sideways with its frustum sheared back (parallel axes, no toe-in), written on
// clip space: x' = x + k (w - c). k: half the separation, in units of half the screen's width, negative for the left
// eye; c: the convergence, the view depth that lands on the screen's plane (nearer comes out of the screen, farther
// goes in). For a matrix M to clip space that is row 0 += k (row 3 - c e3).
//
// Auto-convergence (stereo_depth_grid / stereo_frame_end): a coarse grid of the scene's depth is read back every
// frame; the convergence follows its near part, smoothed, and the separation is fitted to the scene's depth. At a
// camera cut the picture goes flat for the few frames it takes to know the new shot's depth, then comes back in.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- the frame (the render thread)
// The settings are latched between frames (stereo_frame_end, at the present): a frame is 3D or not as a whole.
bool stereo_on(void);            // this frame is drawn once per eye
int stereo_mode(void);           // its STEREO_* (settings.h)
// the mode the next frames will have (the setting, or LARECOMP_STEREO): for what is decided before a frame, as the
// aspect the game is asked for (vulkan/device.c renderer_display_aspect). Any thread.
int stereo_mode_wanted(void);
int stereo_eye(void);            // the eye being drawn: 0 left, 1 right
void stereo_set_eye(int eye);
void stereo_eye_params(int eye, float *k, float *c);
// The frame is done: the next one's mode, separation and convergence. dt: seconds since the last one.
// true: 3D was turned off just now (the caller drops the right eye's images)
bool stereo_frame_end(double dt);
bool stereo_swapped(void);       // (the present: left and right exchanged)
// (memory failure, vulkan/exec.c and textures.c: out of memory mid-frame must not crash the game) 3D goes off until
// the player chooses it again: stereo_frame_end then keeps it off whatever the setting or LARECOMP_STEREO say, until
// the setting's value differs from what was latched when it went off (choosing another entry, or off and on again).
// what: what could not be reserved; logs "[stereo] off: no memory for ...".
void stereo_off_nomem(const char *what);
bool stereo_fail_alloc(void);    // (tests) LARECOMP_STEREO_FAIL_ALLOC=<n>: true only for the n-th 3D reservation
                                 // (the undo log and bytes, and in a fork the pair table, the forked backend and its image, in call order)
// (diagnostics, vulkan/vk_flicker.c) the camera and what the eyes use in the frame being drawn, and the same as text
#define STEREO_STATE_N 14
void stereo_state(float out[STEREO_STATE_N]);
void stereo_state_text(const float s[STEREO_STATE_N], char *out, size_t size);
float stereo_convergence(void);  // (the menu, the log) the convergence in use, in the game's world units

// ---- camera matrices in a uniform buffer
// kind: 1 a matrix to clip space (projection, view-projection), 2 from clip space (their inverses);
// layout: 0 the rows in memory order, 1 the columns
typedef struct { uint16_t off; uint8_t kind, layout; } StereoHit;
#define STEREO_MAX_HITS 8
// What a program's uniform buffer was found to hold (exec.c keeps one per program, stage and buffer): the offsets are
// fixed by the shader, so after a few scans only these are looked at (and still checked at every draw)
// sig: a hash of h (0: none), so that a patched copy is shared only by what looks at the same places
typedef struct { uint8_t n, scans; uint16_t uses; uint32_t sig; StereoHit h[STEREO_MAX_HITS]; } StereoLearn;
// The camera matrices in size bytes at p (16-byte steps). aspect: the render target's width / height. read: the vec4s
// the shader reads, one bit each - a matrix is one only where all four of its vec4s are read. (At a constant offset:
// what is indexed with a register is a list, the lights of an object, not a camera.)
int stereo_scan(const float *p, uint32_t size, float aspect, const uint32_t *read, StereoHit *out, int max);
// The eye's version of the matrix src (16 floats, which h says is one) into dst. false, dst untouched: it is not a
// camera matrix now. mirror_only: only if it is the camera of a water surface's reflection (the game's, mirrored).
bool stereo_patch(float *dst, const float *src, const StereoHit *h, float aspect, bool mirror_only, float k, float c);
// (learning) folds a scan's hits into l
void stereo_learn(StereoLearn *l, const StereoHit *hits, int n);

// ---- auto-convergence
// The frame's camera, from the first camera matrix found in it (src, as stereo_patch takes it), before anything is
// patched with it: gives the view depth of a depth buffer value and tells a camera cut, after which the frame's
// separation is 0 until the new shot's depth is known (stereo.c). minus_one: clip z runs -1..1 (NVN depth mode 0).
void stereo_note_camera(const float *src, const StereoHit *h, float aspect, bool minus_one);
bool stereo_camera_noted(void);   // (this frame)
// A grid of depth buffer values of this frame's scene (w x h floats, read back from the GPU some frames later).
// tag: what stereo_depth_tag() returned when the grid was taken
uint64_t stereo_depth_tag(void);
void stereo_depth_grid(const float *z, int w, int h, uint64_t tag);
