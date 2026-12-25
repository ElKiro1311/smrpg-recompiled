// Slow-frame log (slowframe.c): every presented frame that took longer than 1.5 times the frame time aimed at (25 ms
// at 60; in the 2 s after a scene load, 50 ms) from the previous present gets one "[slow]" line in the log saying where
// the game was and what happened in that time:
//   [slow] frame 4123 83 ms in d01f1b/battle-12: 3 pipelines built (41 ms, 1 from cache), 2 programs compiled (12 ms),
//          2 shaders translated (3 ms), 12 texture uploads 4.1 MB, 5 full texture hashes, 9 submissions,
//          gpu wait 2 ms, screen wait 9 ms, render cpu 18 ms, game cpu 11 ms, threads: UnityMain 11 ms, ...
// LARECOMP_SLOW_FRAME_MS=<ms>: that limit instead, for every frame (0 = no [slow] lines). Frames within 2 s of a scene
// load are marked "(load)" after the place. At most 20 lines a minute; the slow frames past that are only counted, in
// one summary line per minute. A frame costs its thread a few counter reads and waking the log's own thread, which
// reads the game threads' CPU times and writes the [slow] line (so it can follow lines written just after the frame).
//
// "in": the map's scene (battle backgrounds and menu scenes loaded over it don't replace it), in a battle with its
// encounter number; "-" before the first. A change writes "[scene] <place>". "gpu wait": waits for the GPU's fence, any
// thread; "screen wait": waiting for the window's image (vk_frame_begin, its fence wait left out); "present": inside
// vkQueuePresentKHR. "threads": the three game threads that used most CPU. "[gc] N ms (who)": a garbage collection.
//
// The counts are what happened between the two presents, on any thread: builds finish on worker threads, the render
// thread translates the game's command lists, the game thread presents. Builds are counted (and timed) when they
// finish; "from cache": pipelines the driver's cache (Vulkan) or the shader archive (Metal) had.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "maxwell/shader.h"

// (the backends, any thread) events, counted
void slow_note_build(const char *what, uint64_t ns);  // what: "pipeline ..." (graphics / compute pipeline), else a
                                                      // program's shaders compiled (SPIR-V modules / MSL libraries)
void slow_note_cache_hit(void);                       // a pipeline build the driver's / archive's cache served
void slow_note_upload(uint64_t bytes);                // a texture's contents uploaded (guest bytes)
void slow_note_full_hash(void);                       // a texture's contents hashed in full
// Extra work timed outside the renderer (fs.c, textures.c, hwopus.c, movie.c). Any thread; just sums. The [slow]
// line adds one when its time between two presents is 5 ms or more.
void slow_note_disk_read(uint64_t ns, uint64_t bytes);  // romfs_read: disk read time and bytes
void slow_note_create_image(uint64_t ns);               // textures.c create_image
void slow_note_upload_texture(uint64_t ns);             // textures.c upload_texture
void slow_note_save_commit(uint64_t ns);                // fs.c commit (a save)
void slow_note_sound_open(uint64_t ns);                 // hwopus.c decoder open
void slow_note_video_open(uint64_t ns);                 // movie.c video decoder open
// maxwell_translate, counted and timed (the backends call this instead)
ShaderInfo *slow_translate(const uint8_t *code, size_t max_size, int stage, const ShaderKey *key);

// Where the game is, for the log only (hle/slow_hooks.c; game_level_name() is another thing and stays as it is)
void slow_note_scene(const char *scene, uint64_t now_ns);  // a scene load was asked for (a name or a path)
void slow_note_battle(int encounter);                      // a battle is being set up
const char *slow_place(void);                              // "d01f1b", "d01f1b/battle-12" or "-"
void slow_note_gc(uint64_t ns, const char *who);           // one "[gc]" line

// (vulkan) one frame's wait for the window's image, without its fence wait; over 30 ms: "acquire blocked", counted
void slow_note_screen_wait(uint64_t ns);
// (vulkan's 2 s fps line, its one caller) since the last call: ", screen wait Nms, present Nms, acquire blocked N"
const char *slow_screen_text(void);

// (each backend) its own running totals: GPU submissions, time any thread waited for the GPU (ns), time inside the
// present call (ns), guest heap ranges imported as GPU buffers (Vulkan's lazy heap; Metal shares the heap once: 0)
void renderer_slow_counters(uint64_t *submits, uint64_t *gpu_wait_ns, uint64_t *present_ns, uint64_t *imports);

// (tools/test_slow_frame_log.c) waits until the log's thread has done every frame handed over
void slow_flush(void);

// (kernel.c; the log's thread) the n (at most 8) game threads that used most CPU since the last call, most first;
// returns how many
typedef struct {
    char name[40];
    uint64_t ns;
} SlowThread;
int kernel_top_threads(SlowThread *top, int n);

// (pause.c, the presenting thread) the game waited with the settings panel up: the present that ends that frame is
// not a slow one
void slow_note_stopped(void);
// (pause.c) a scene load was asked for a moment ago: the game is loading it, or fading it in
bool slow_scene_loading(uint64_t now);

// (pace.c) once per presented frame on the presenting (game) thread, with the present's time and that thread's CPU
// time, both read there already
void slow_frame_present(uint64_t now_ns, uint64_t thread_cpu_ns);
