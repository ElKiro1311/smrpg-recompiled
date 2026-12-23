// Test of the camera moves of field scripts (runtime/hle/camera_steps.c) without the game: the real file is compiled
// with the game's side rebuilt around it, as main 1.0.0 does it - ScriptObjectClass.Process's command loop, the camera
// commands' "start the move, then wait for it", and FieldCamera's per-frame counter (frame += step; while it is under
// the move's end the camera is at counter/end of the way; else it is there and the move is over).
// usage: test_camera_steps      (tools/test_camera_steps.py builds and runs it)
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "hle.h"

void smrpg_camera_steps_init(void);

// ---- the game's memory: three classes' static fields, the script object and its ints
static unsigned char cam[0x200], sc[0x40], fs[0x40], script[0x60], data[0x20 + 4 * 512];
static uint64_t klass_of[3][0xc0 / 8 + 1], slot_of[3], var_of[3];
enum { CAMERA, COMMAND, SYSTEM };

uint64_t smrpg_addr(uint64_t a) {
    if (a == 0x7003a5f088ull) return (uint64_t)(uintptr_t)&var_of[CAMERA];
    if (a == 0x7003a5f0f8ull) return (uint64_t)(uintptr_t)&var_of[COMMAND];
    if (a == 0x7003a579d8ull) return (uint64_t)(uintptr_t)&var_of[SYSTEM];
    return a;  // (the commands' code)
}
static void put32(unsigned char *p, int32_t v) { memcpy(p, &v, 4); }
static void putf(unsigned char *p, float v) { memcpy(p, &v, 4); }
static void put64(unsigned char *p, uint64_t v) { memcpy(p, &v, 8); }
static int32_t get32(const unsigned char *p) { int32_t v; memcpy(&v, p, 4); return v; }
static float getf(const unsigned char *p) { float v; memcpy(&v, p, 4); return v; }

// ---- the moves: channel 0-2 the angles, 3 the distance, 4 the target, 5 the field of view
enum { CHANNELS = 6 };
static const int END[CHANNELS] = {0xb0, 0xb4, 0xb8, 0xbc, 0x84, 0xec};
static const int FRAME[CHANNELS] = {0xc0, 0xc4, 0xc8, 0xcc, 0x88, 0xe8};
static double from[CHANNELS], to[CHANNELS], at_now[CHANNELS];

static void start_move(int ch, int frames, double by) {
    from[ch] = at_now[ch], to[ch] = to[ch] + by;
    putf(cam + END[ch], (float)frames);
    putf(cam + FRAME[ch], 0);
}
// (frame times vary: when a pattern is set, each frame's step is the next of it)
static const float *pattern;
static int pattern_len;

static void camera_update(void) {
    float step = getf(fs + 4);
    for (int ch = 0; ch < CHANNELS; ch++) {
        float end = getf(cam + END[ch]);
        if (!(end > 0)) continue;
        float counter = getf(cam + FRAME[ch]) + step;
        putf(cam + FRAME[ch], counter);
        if (counter < end) {
            at_now[ch] = from[ch] + (to[ch] - from[ch]) * (double)(counter / end);
        } else {
            at_now[ch] = to[ch];
            putf(cam + END[ch], 0);
        }
    }
}

// ---- the script: [number][length][arguments...], ended by -1
static int n_ints;
static void emit(int id, int n, const int *args) {
    put32(data + 0x20 + 4 * n_ints++, id);
    put32(data + 0x20 + 4 * n_ints++, n + 1);
    for (int i = 0; i < n; i++) put32(data + 0x20 + 4 * n_ints++, args[i]);
}
// (no_wait: the game's argument, not 0 when the script goes on without waiting for the move)
static void angle(int axis, int frames, int no_wait) { emit(28, 5, (int[]){axis, 0, frames, no_wait, 1}); }
static void target(int frames) { emit(29, 2, (int[]){frames, 1}); }
static void distance(int frames, int no_wait) { emit(42, 3, (int[]){0, frames, no_wait}); }
static void fov(int frames, int no_wait) { emit(224, 3, (int[]){0, frames, no_wait}); }
static void sound(void) { emit(7, 1, (int[]){0}); }  // (any other command that doesn't wait)
static int waited;
static void pause_frames(int frames) { emit(5, 1, (int[]){frames}); }  // (any other command that waits)

static int arg(int i) { return get32(data + 0x20 + 4 * (get32(script + 0x20) + i)); }
static int busy(int ch) { return getf(cam + END[ch]) > 0; }

// the commands as the game runs them: started on the first call, then waited for (bContinue_) if they say so
static void command(Cpu *c, int ch, int frames, int no_wait) {
    (void)c;
    if (!script[0x34]) start_move(ch, frames, 1.0);
    if (!no_wait) script[0x34] = (unsigned char)busy(ch);
}
static void cmd_angle(Cpu *c) { command(c, arg(0), arg(2), arg(3)); }
static void cmd_distance(Cpu *c) { command(c, 3, arg(1), arg(2)); }
static void cmd_fov(Cpu *c) { command(c, 5, arg(1), arg(2)); }
static void cmd_target(Cpu *c) { command(c, 4, arg(0), 0); }
static void cmd_sound(Cpu *c) { (void)c; }
static void cmd_pause(Cpu *c) {
    (void)c;
    if (!script[0x34]) waited = arg(0);
    script[0x34] = waited-- > 0;
}

static const struct { uint64_t addr; int id; GuestFn game; } table[] = {
    {0x7001ae4710ull, 28, cmd_angle},     {0x7001ae47f0ull, 266, cmd_angle},
    {0x7001ae4c90ull, 42, cmd_distance},  {0x7001ae4d00ull, 235, cmd_distance},
    {0x7001ae5130ull, 224, cmd_fov},      {0x7001ae51a0ull, 236, cmd_fov},
    {0x7001ae5210ull, 29, cmd_target},    {0x7001ae5430ull, 86, cmd_target},
    {0, 5, cmd_pause},                    {0, 7, cmd_sound},
};
static GuestFn runs[16], overrides[16];  // (the command table: the game's, or the override once there is one)

GuestFn dispatch_lookup(uint64_t a) {
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        if (table[i].addr == a) return table[i].game;
    return NULL;
}
void hle_override(uint64_t a, GuestFn fn, const char *name) {
    (void)name;
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        if (table[i].addr == a) overrides[i] = fn;
}

// ScriptObjectClass.Process: the command in hand, then the next ones until one waits
static int pending = -1;
static bool process(void) {
    static Cpu c;
    for (;;) {
        if (pending >= 0) {
            runs[pending](&c);
            if (script[0x34]) return true;
            pending = -1;
            put32(script + 0x20, get32(script + 0x24));
        }
        int at = get32(script + 0x20), id = get32(data + 0x20 + 4 * at);
        if (id < 0) return false;
        int len = get32(data + 0x20 + 4 * (at + 1));
        put32(script + 0x20, at + 2);
        put32(script + 0x24, at + 1 + len);
        for (pending = 0; table[pending].id != id; pending++) {}
    }
}

static void reset(void) {
    memset(cam, 0, sizeof cam), memset(script, 0, sizeof script), memset(data, 0, sizeof data);
    memset(from, 0, sizeof from), memset(to, 0, sizeof to), memset(at_now, 0, sizeof at_now);
    n_ints = 0, pending = -1;
}

// a run of the script at `step` per frame: where each channel is after each frame, and how many frames it took
enum { MAX_FRAMES = 4000 };
typedef struct { int frames; double at[MAX_FRAMES][CHANNELS]; } Run;
static void play(Run *r, float step, void (*build)(void), bool wrapped) {
    reset();
    build();
    put32(data + 0x18, n_ints + 1);
    put32(data + 0x20 + 4 * n_ints, -1);
    put64(script + 0x10, (uint64_t)(uintptr_t)data);
    put64(sc + 8, (uint64_t)(uintptr_t)script);
    putf(fs + 4, step);
    if (wrapped) smrpg_camera_steps_init();
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        runs[i] = wrapped && overrides[i] ? overrides[i] : table[i].game;
    bool running = true;
    for (r->frames = 0; r->frames < MAX_FRAMES; r->frames++) {
        if (pattern_len) putf(fs + 4, pattern[r->frames % pattern_len]);
        if (running) running = process();
        camera_update();
        memcpy(r->at[r->frames], at_now, sizeof at_now);
        bool moving = false;
        for (int ch = 0; ch < CHANNELS; ch++) moving |= busy(ch);
        if (!running && !moving) break;
    }
}

static double travelled(const Run *r, int f) {  // (this frame's movement, over every channel, in units of a move)
    double d = 0;
    for (int ch = 0; ch < CHANNELS; ch++) {
        double m = r->at[f][ch] - (f ? r->at[f - 1][ch] : 0);
        d += m < 0 ? -m : m;
    }
    return d;
}

static int failures;
static void check(bool ok, const char *what, float step, double got) {
    if (!ok) {
        failures++;
        printf("FAIL %s at step %.6f (%.5f)\n", what, step, got);
    }
}

// ---- the scenes
static void chain_angles(void) {  // the castle's arrival: a run of short waited moves
    for (int i = 0; i < 12; i++) {
        angle(0, 5, 0);
        if (i == 5) sound();  // (as in the castle's)
    }
}
static void chain_long(void) {
    for (int i = 0; i < 6; i++) angle(0, 12, 0);
}
static void chain_mixed(void) {  // target, distance and view, with moves it doesn't wait for in between
    target(6), distance(20, 1), target(6), fov(30, 1), target(6), target(6);
}
static void chain_distance(void) {
    for (int i = 0; i < 4; i++) distance(5, 0);
}
static void chain_fov(void) {
    for (int i = 0; i < 4; i++) fov(5, 0);
}
static void one_pan(void) { target(60); }
static void pans_apart(void) { target(60), pause_frames(10), target(45), pause_frames(3), angle(1, 5, 0); }
static void not_waited(void) { angle(0, 5, 1), angle(1, 30, 1), pause_frames(40); }

// the steps: exactly 1 (a fixed step), a hair under 1 (a 16666 us frame: the report), 120, 240 and 30 FPS
static const float steps[] = {1.0f, 0.99996f, 1.00002f, 0.499998f, 0.249999f, 1.999992f};

static Run game, port;

// a chain: the same length and end as the game's, and no frame that moves much less than the others
static void chain(const char *name, void (*build)(void), int ch) {
    for (size_t s = 0; s < sizeof steps / sizeof steps[0]; s++) {
        float step = steps[s];
        play(&game, step, build, false);
        play(&port, step, build, true);
        check(port.frames == game.frames, name, step, port.frames - game.frames);
        check(port.at[port.frames][ch] == game.at[game.frames][ch], name, step, port.at[port.frames][ch]);
        double least = 1e9, most = 0;
        int last = 0;  // (the frame on which this channel arrives: other moves may go on after it)
        while (last < port.frames && port.at[last][ch] != port.at[port.frames][ch]) last++;
        for (int f = 0; f <= last; f++) {
            double d = port.at[f][ch] - (f ? port.at[f - 1][ch] : 0);
            if (d < least) least = d;
            if (d > most) most = d;
        }
        check(least >= 0.9 * most, name, step, most > 0 ? least / most : 0);
    }
}

// left alone: the same as the game, frame by frame
static void same(const char *name, void (*build)(void)) {
    for (size_t s = 0; s < sizeof steps / sizeof steps[0]; s++) {
        play(&game, steps[s], build, false);
        play(&port, steps[s], build, true);
        check(port.frames == game.frames, name, steps[s], port.frames - game.frames);
        for (int f = 0; f <= game.frames && f <= port.frames; f++)
            if (memcmp(game.at[f], port.at[f], sizeof game.at[f])) {
                check(false, name, steps[s], f);
                break;
            }
    }
}

// frames of 16666 and 16667 us mixed: a chain never ends more than one frame after the game's, nor before it
static void uneven(const char *name, void (*build)(void)) {
    static const float mixes[][7] = {
        {0.99996f, 1.00002f, 1.00002f}, {1.00002f, 0.99996f, 0.99996f},
        {0.99996f, 0.99996f, 0.99996f, 0.99996f, 0.99996f, 0.99996f, 1.00002f},
        {0.99996f, 0.99996f, 0.99996f, 0.99996f, 1.00002f, 1.00002f, 1.00002f},
        {0.99996f, 1.00002f, 1.00002f, 1.00002f, 1.00002f, 1.00002f, 1.00002f},  // (a short first frame, then long
    };                                                                           //  ones: the game takes five)
    static const int lengths[] = {3, 3, 7, 7, 7};
    for (int m = 0; m < 5; m++) {
        pattern = mixes[m], pattern_len = lengths[m];
        play(&game, mixes[m][0], build, false);
        play(&port, mixes[m][0], build, true);
        check(port.frames - game.frames >= 0 && port.frames - game.frames <= 1, name, mixes[m][0], port.frames - game.frames);
        check(port.at[port.frames][0] == game.at[game.frames][0], name, mixes[m][0], port.at[port.frames][0]);
        pattern_len = 0;
    }
}

static void chain_castle(void) {  // the castle's 24
    for (int i = 0; i < 24; i++) angle(0, 5, 0);
}

int main(void) {
    for (int i = 0; i < 3; i++) {
        klass_of[i][0xb8 / 8] = (uint64_t)(uintptr_t)(i == CAMERA ? cam : i == COMMAND ? sc : fs);
        slot_of[i] = (uint64_t)(uintptr_t)klass_of[i];
        var_of[i] = (uint64_t)(uintptr_t)&slot_of[i];
    }
    // the model does what the game did: one still frame in each six of the castle's chain at a 16666 us frame
    play(&game, 0.99996f, chain_angles, false);
    int still = 0;
    for (int f = 0; f < game.frames; f++) still += travelled(&game, f) < 0.01 / 5;  // (under 1 % of a frame's share)
    check(game.frames >= 71 && still >= 11, "the game's still frames (the model)", 0.99996f, still);

    chain("a chain of 5-frame angle moves", chain_angles, 0);
    chain("a chain of 12-frame angle moves", chain_long, 0);
    chain("a chain of target moves", chain_mixed, 4);
    chain("a chain of distance moves", chain_distance, 3);
    chain("a chain of field of view moves", chain_fov, 5);
    same("one pan", one_pan);
    same("pans with waits between", pans_apart);
    same("moves the script doesn't wait for", not_waited);
    uneven("the castle's chain with uneven frames", chain_castle);
    if (failures) printf("%d checks failed\n", failures);
    else printf("camera steps: every chain moves on every frame, as long as the game's; lone moves are the game's\n");
    return failures != 0;
}
