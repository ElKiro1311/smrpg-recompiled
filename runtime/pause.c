// SMRPG: with the settings panel open the game waits, as the console's does on HOME (the panel's "Pause the game while
// this panel is open", settings menu_pause). The game stops at a frame's end: the thread that presented it stays here,
// showing that frame again with the panel on top; every other guest thread stops at its next safe point (kernel.c);
// the game's clock stands (pause_game_ns: rt_ticks and its timed waits); no vsync is signalled (hle/vi.c); and the
// audio devices pause with what they hold (services/audio.c). All of it goes on from there when the panel closes.
// Not while the on-screen keyboard is up (the game waits for its answer) nor during a load. A setting that needs the
// game to draw again lets a few frames through. (Stopping Unity's time instead would not stop battles: they count
// frames.)
//
// LARECOMP_PAUSE_TEST="<frame>:<ms>[:<key>[:<shot>]];..." (tests): opens the panel once that frame was presented and
// <ms> later (of real time: no frames pass while the game waits) presses <key> (an SDL key name, F1 by default);
// <shot>: the window with the panel, halfway, to build/<shot>.png.
#include <SDL3/SDL.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "kernel.h"
#include "nvn/rqueue.h"
#include "nvn/slowframe.h"
#include "pause.h"
#include "perf_meter.h"
#include "platform.h"
#include "settings.h"
#include "ui/menu.h"

#define LOAD_QUIET_NS 500000000ull  // a load: a game file read in the last half second
#define REDRAW_FRAMES 4             // frames the game draws for a changed setting
#define REDRAW_WAIT 180             // ... and the most it goes on while its screen is still changing size

uint64_t renderer_present_count(void);             // nvn/vulkan/device.c
void backend_represent(void);
void backend_window_extent(uint32_t *w, uint32_t *h);
bool rt_unity_screen_wanted(int *w, int *h);       // hle/unity_screen.c
bool rt_unity_screen_follow_failed(void);
void pace_hitch(const char *why);                  // nvn/pace.c
int settings_fps_limit(void);                      // settings.c
void input_test_key(const char *name);             // hle/input.c
extern char g_window_shot_request[256];            // hle/hookshot.c
extern __thread uint64_t g_blocked_ns;             // kernel.c

static atomic_bool held, sound_held;
static _Atomic uint32_t holds;
static __thread bool showing;  // this thread holds the game and shows the panel

// The game's clock: a sequence lock, so that no reader sees it go back
static _Atomic uint32_t clock_seq;
static _Atomic uint64_t stopped_at, stopped_total;  // (stopped_at 0: running)

uint64_t pause_game_ns(void) {
    for (;;) {
        uint32_t s = clock_seq;
        uint64_t at = stopped_at, total = stopped_total, now = plat_now_ns();
        if (!(s & 1) && s == clock_seq) return (at ? at : now) - total;
    }
}
static void clock_stop(void) {
    clock_seq++;
    stopped_at = plat_now_ns();
    clock_seq++;
}
static void clock_go(void) {
    clock_seq++;
    stopped_total += plat_now_ns() - stopped_at;
    stopped_at = 0;
    clock_seq++;
}

bool pause_held(void) { return held; }
bool pause_stops_me(void) { return held && !showing; }
uint32_t pause_holds(void) { return holds; }
bool pause_audio_held(void) { return sound_held && menu_is_open(); }

static _Atomic uint64_t read_at;
void pause_note_read(const char *path) {
    // (the sound banks and the movies are read all along while they play; anything else is the game loading)
    if (strstr(path, "/sound/") || strstr(path, "/movies/")) return;
    read_at = plat_now_ns();
}

// ---- what the picture is drawn with: a change needs the game to draw again
#define PICTURE_N 36
static void picture(int *v) {
    const Settings *s = &g_settings;
    uint32_t w = 0, h = 0;
    backend_window_extent(&w, &h);
    const int now[PICTURE_N] = {
        (int)w, (int)h, s->aspect, s->window_mode, s->out_w, s->out_h, s->res_mode, s->upscaler, s->antialias,
        s->supersample, s->sharpness, s->aniso, s->shadows, s->tex_detail, s->tex_pack, s->fsr_mode, s->fsr_version,
        s->framegen, s->fg_version, s->lsfg, s->lsfg_flow, s->lsfg_perf, s->hdr, s->hdr_paper, s->hdr_peak,
        s->hdr_boost, s->true_black, s->movie_fit, s->stereo_mode, s->stereo_depth, s->stereo_conv, s->stereo_auto,
        s->stereo_swap, s->stereo_solid, s->world_map_above_60, s->battles_above_60};
    memcpy(v, now, sizeof now);
}
static int drawn_with[PICTURE_N];
static int redraw, redraw_wait;  // frames still to draw for it

// ---- (tests) LARECOMP_PAUSE_TEST
static uint64_t test_opened, test_ms;
static char test_key[16], test_shot[64];
// (tests) <key> "keyboard": the game's name entry, as nn::swkbd opens it: its picture after 1.5 s, typed and accepted at 3
static Uint32 SDLCALL test_type(void *step, SDL_TimerID id, Uint32 interval) {
    (void)id;
    if ((*(int *)step)++) {
        input_test_key("type:abc{Return}");
        return 0;
    }
    if (test_shot[0]) snprintf(g_window_shot_request, sizeof g_window_shot_request, "build/%s.png", test_shot);
    return interval;
}
static void test_keyboard(void) {
    extern int menu_keyboard_run(const char *initial, int max_len, char *out, int cap);  // runtime/ui/menu.mm
    static int step;
    char name[64] = "";
    step = 0;
    SDL_AddTimer(1500, test_type, &step);
    int ok = menu_keyboard_run("Mario", 10, name, sizeof name);
    LOG("[pause] test: the keyboard %s \"%s\"\n", ok ? "gave" : "was cancelled", name);
}
static void test_tick(bool frame_end) {
    static const char *spec;
    static int read;
    if (!read++) spec = getenv("LARECOMP_PAUSE_TEST");
    if (!spec) return;
    if (test_opened) {
        uint64_t ms = (plat_now_ns() - test_opened) / 1000000;
        if (test_shot[0] && ms >= test_ms / 2) {
            snprintf(g_window_shot_request, sizeof g_window_shot_request, "build/%s.png", test_shot);
            test_shot[0] = 0;
        }
        if (ms >= test_ms) {
            test_opened = 0;
            LOG("[pause] test: %s\n", test_key);
            input_test_key(test_key);
        }
        return;
    }
    if (!frame_end || menu_is_open()) return;
    for (const char *p = spec; p && *p; p = strchr(p, ';'), p = p ? p + 1 : NULL) {
        unsigned long long frame = 0, ms = 0;
        char key[16] = "F1", shot[64] = "";
        if (sscanf(p, "%llu:%llu:%15[^:;]:%63[^;]", &frame, &ms, key, shot) < 2) continue;
        if (frame != renderer_present_count()) continue;
        if (!strcmp(key, "keyboard")) {
            snprintf(test_shot, sizeof test_shot, "%s", shot);
            test_keyboard();
            return;
        }
        test_opened = plat_now_ns(), test_ms = ms;
        snprintf(test_key, sizeof test_key, "%s", key);
        snprintf(test_shot, sizeof test_shot, "%s", shot);
        LOG("[pause] test: the panel opens at frame %llu for %llu ms\n", frame, ms);
        menu_test_open();
        return;
    }
}

// ----
static bool wanted(void) {
    return g_settings.menu_pause && menu_is_open() && !menu_keyboard_active() && !g_rt_unwind && !rq_stopping();
}

static bool screen_changing(void) {
    int w, h;
    return rt_unity_screen_wanted(&w, &h) && !rt_unity_screen_follow_failed();
}

void pause_frame_end(void) {
    perf_meter_tick();  // (the meter's base while the game plays: once a second, and only what is cheap)
    test_tick(true);
    if (!wanted()) {
        sound_held = false, redraw = redraw_wait = 0;
        return;
    }
    // (a screen changing size: REDRAW_FRAMES more once it has, its first picture may still be empty)
    if (redraw_wait > 0 && screen_changing()) { redraw_wait--, redraw = REDRAW_FRAMES; return; }
    if (redraw > 0) { redraw--; return; }
    redraw_wait = 0;
    uint64_t t0 = plat_now_ns();
    if (t0 - read_at < LOAD_QUIET_NS || slow_scene_loading(t0)) return;  // a load: it finishes first

    if (!sound_held) picture(drawn_with);
    showing = true;
    perf_meter_freeze();  // (the panel's meter from the last second played, before the game's clock stops)
    clock_stop();
    holds++;
    held = sound_held = true;
    kernel_hold();
    kernel_presenter_stopped(true);
    {
        const PerfNow *n = perf_meter_now();
        LOG("[pause] the game waits at frame %llu cpu %.1f%% gpu %.1f%% %.2f ms/frame ram %.2f GB disk %.1f MB/s "
            "vram %.2f/%.2f GB\n",
            (unsigned long long)renderer_present_count(), n->cpu_pct, n->gpu_pct, n->gpu_ms, n->ram_gb, n->io_mbs,
            n->vram_gb, n->vram_budget_gb);
    }
    while (wanted()) {
        uint64_t t = plat_now_ns();
        backend_represent();
        test_tick(false);
        int now[PICTURE_N];
        picture(now);
        if (memcmp(now, drawn_with, sizeof now)) {
            memcpy(drawn_with, now, sizeof now);
            redraw = REDRAW_FRAMES, redraw_wait = REDRAW_WAIT;
            break;
        }
        int hz = settings_fps_limit();  // (the panel as smooth as the game was)
        hz = hz < 60 ? 60 : hz > 240 ? 240 : hz;
        plat_sleep_until_ns(t + 1000000000ull / (uint64_t)hz);
    }
    clock_go();
    held = false;
    if (!wanted()) sound_held = false, redraw = redraw_wait = 0;
    kernel_release();
    showing = false;
    kernel_presenter_stopped(false);
    uint64_t dt = plat_now_ns() - t0;
    g_blocked_ns += dt;  // (idle, for the frame pacer)
    pace_hitch("the settings panel");
    slow_note_stopped();
    LOG("[pause] the game goes on after %.3f s%s\n", (double)dt / 1e9, redraw ? " (to draw a changed setting)" : "");
    kernel_pause_point();  // (a pause the game asked for meanwhile)
}

RT_ON_RESET(pause_reset) {
    sound_held = false;
    redraw = redraw_wait = 0;
}
