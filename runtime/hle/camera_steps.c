// (SMRPG) Field scripts that move the camera in a chain of short moves no longer stop between them (issue #29).
//
// A scene script moves the field camera with commands that take a number of frames (at 60 FPS) and wait for the move:
// the camera's target, its angles and distance, its field of view. Each frame the game adds the frame's step
// (FieldSystem's deltaTime * 60) to a float counter and ends the move once the counter reaches the number of frames.
// With a step a hair under 1.0 (0.99996 for a 16666 us frame), 5 frames add up to 4.9998: the camera is all but there,
// the move isn't over, and the next frame moves nothing - then the script starts the next move. In a chain of short
// moves (the arrival at Bowser's castle) that is one still frame in every six.
//
// Here, when a command of such a chain has just started a move that would end that way, the move is spread over the
// frames it takes anyway: the counter's end becomes a little less than what the counter will read on the extra frame.
// The camera advances the same on each frame, arrives on the frame on which the game ended the move, and the script
// goes on exactly when it did. A move that isn't followed by another camera move is left as it was.
// The frames are not all the same length (16666 or 16667 us), so a move spread over six may be one the game would
// have ended in five. A chain is allowed to fall one frame behind that way, no more: after that such a move ends
// when the game's would have.
// Only the script commands are wrapped (they are only called through the command table, so hle_override catches every
// call): the cameras of walking around, combat and the minigames are not touched.
// LARECOMP_CAMERA_STEPS=0: the game's moves. The log's "[camera]" lines: the first 8 moves spread.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../game_addresses.h"
#include "../hle.h"

// the game's data, by its address in main 1.0.0 (smrpg_addr: the same one in the version being played)
#define FIELD_CAMERA smrpg_addr(0x7003a5f088ull)    // FieldCamera's class variable
#define SCRIPT_COMMAND smrpg_addr(0x7003a5f0f8ull)  // ScriptCommandClass's class variable
#define FIELD_SYSTEM smrpg_addr(0x7003a579d8ull)    // FieldSystem's class variable

// FieldCamera's static fields: each move's end (frames; 0 when it isn't running) and its counter
enum { TARGET_END = 0x84, TARGET_FRAME = 0x88, ANGLE_END = 0xb0, ANGLE_FRAME = 0xc0, FOV_FRAME = 0xe8, FOV_END = 0xec };

// The camera's script commands: their number in a script (their place in ScriptCommandClass's command table), what
// they move and which of their arguments, when it isn't 0, says that the script doesn't wait for the move (-1: it
// always waits; as ScriptCommandClass.ChangeCameraAngle, ...Distance and ...Fov read them)
enum { MOVE_TARGET, MOVE_ANGLE, MOVE_DISTANCE, MOVE_FOV };
#define CAMERA_COMMANDS(X)                                        \
    X(angle, 0x7001ae4710ull, 28, MOVE_ANGLE, 3)                  \
    X(angle_easing, 0x7001ae47f0ull, 266, MOVE_ANGLE, 3)          \
    X(distance, 0x7001ae4c90ull, 42, MOVE_DISTANCE, 2)            \
    X(distance_easing, 0x7001ae4d00ull, 235, MOVE_DISTANCE, 2)    \
    X(fov, 0x7001ae5130ull, 224, MOVE_FOV, 2)                     \
    X(fov_easing, 0x7001ae51a0ull, 236, MOVE_FOV, 2)              \
    X(position_to_object, 0x7001ae5210ull, 29, MOVE_TARGET, -1)   \
    X(change_target_object, 0x7001ae5430ull, 86, MOVE_TARGET, -1)

#define AS_INDEX(name, addr, id, kind, no_wait) C_##name,
enum { CAMERA_COMMANDS(AS_INDEX) N_COMMANDS };
#define AS_ROW(name, addr, id, kind, no_wait) {id, kind, no_wait},
static const struct { int id, kind, no_wait; } commands[N_COMMANDS] = {CAMERA_COMMANDS(AS_ROW)};

static uint64_t camera_at, command_at, system_at;
static GuestFn originals[N_COMMANDS];
// the script and the place in it of the camera move that follows the last one spread (so the last of a chain, which
// nothing follows, is spread too)
static uint64_t chain_script;
static int chain_next = -1;
// the move in hand: the script waiting for it, where its end and counter are, the game's end and the spread one; and
// whether this chain already ends a frame after the game's would have
static struct {
    uint64_t script, end, frame;
    float was, spread;
} moving;
static bool late;
static int nlog;

static float read_float(uint64_t a) {
    uint32_t w = LD32(a);
    float f;
    memcpy(&f, &w, 4);
    return f;
}
static void write_float(uint64_t a, float f) {
    uint32_t w;
    memcpy(&w, &f, 4);
    ST32(a, w);
}
static uint64_t statics_of(uint64_t var) {  // (a class's static fields; 0 before the class is loaded)
    uint64_t slot = LD64(var), klass = slot ? LD64(slot) : 0;
    return klass ? LD64(klass + 0xb8) : 0;
}

// The script's ints: its length at +0x18, its elements from +0x20. A command is its number, its length (counting the
// length itself; the low byte) and its arguments (ScriptObjectClass.Process)
static int script_int(uint64_t data, int i) {
    return data && i >= 0 && i < (int)LD32(data + 0x18) ? (int)LD32(data + 0x20 + 4 * (uint64_t)i) : -1;
}

static bool waits(uint64_t data, int at, int k) {  // (the command at `at`, number k: does the script wait for its move?)
    return commands[k].no_wait < 0 || script_int(data, at + 2 + commands[k].no_wait) == 0;
}

// Where the next camera move the script waits for is, when only camera commands it doesn't wait for come before it:
// else -1 (the move after a sound, as in the castle's chain, is still known as the chain's: chain_next)
static int next_camera_move(uint64_t data, int at) {
    for (int n = 0; n < 16; n++) {
        int id = script_int(data, at), len = script_int(data, at + 1) & 0xff;
        int k = 0;
        while (k < N_COMMANDS && commands[k].id != id) k++;
        if (k == N_COMMANDS || len < 1) return -1;
        if (waits(data, at, k)) return at;
        at += 1 + len;
    }
    return -1;
}

// The new end of a move of `end` frames that has just started, at `step` per frame; 0: leave it. The game takes the
// frames its counter needs to reach `end`; when the last of them moves less than the others (nothing at all when the
// counter was a hair short on the frame before), the end that spreads the move over those same frames.
static float spread_end(float end, float step) {
    if (!(step > 0.01f && step < 8) || !(end >= 2 && end <= 10000)) return 0;
    float counter = 0, before = 0;
    while (counter < end) before = counter, counter += step;  // (as the game adds it up)
    if (end - before >= 0.98f * step) return 0;               // (its last frame is as long as the others)
    return counter - 0.02f * step;                            // (a hair under, so that it still ends on that frame)
}

// A frame of the wait for a spread move (the script runs before the camera, and the frame's step is already set, so
// this frame's counter is known): the game would end it now and the spread one would not
static void keep_time(uint64_t script) {
    uint64_t fs = statics_of(system_at);
    if (!fs || script != moving.script || !moving.spread || read_float(moving.end) != moving.spread) return;
    float counter = read_float(moving.frame) + read_float(fs + 4);
    if (counter < moving.was || counter >= moving.spread) return;
    if (late) write_float(moving.end, moving.was);
    late = true;
    moving.spread = 0;
}

// A command of the camera: the game's, then the move it has just started, when another one follows
static void camera_command(Cpu *c, int k) {
    uint64_t sc = statics_of(command_at), script = sc ? LD64(sc + 8) : 0;
    bool first = script && !LD8(script + 0x34);  // (bContinue_: clear on the command's first call)
    uint64_t data = first ? LD64(script + 0x10) : 0;
    int at = first ? (int)LD32(script + 0x20) - 2 : -1;          // (this command: dataIndex_ is at its arguments)
    int next = first ? (int)LD32(script + 0x24) : -1;            // (the command after it)
    int axis = first && commands[k].kind == MOVE_ANGLE ? script_int(data, at + 2) : 0;
    originals[k](c);
    if (!first) {
        if (script) keep_time(script);
        return;
    }
    uint64_t cam = statics_of(camera_at), fs = statics_of(system_at);
    if (!cam || !fs) return;
    uint64_t end, frame;
    switch (commands[k].kind) {
    case MOVE_TARGET: end = cam + TARGET_END, frame = cam + TARGET_FRAME; break;
    case MOVE_DISTANCE: end = cam + ANGLE_END + 12, frame = cam + ANGLE_FRAME + 12; break;
    case MOVE_FOV: end = cam + FOV_END, frame = cam + FOV_FRAME; break;
    default:
        if (axis < 0 || axis > 2) return;
        end = cam + ANGLE_END + 4 * (uint64_t)axis, frame = cam + ANGLE_FRAME + 4 * (uint64_t)axis;
    }
    if (read_float(frame) != 0 || !(read_float(end) > 0)) return;  // (it started none)
    if (!waits(data, at, k)) return;  // (the script doesn't stop for it: no joint after it)
    int follower = next_camera_move(data, next);
    bool goes_on = script == chain_script && at == chain_next;
    bool chained = follower >= 0 || goes_on;
    if (!goes_on) late = false;  // (another chain)
    chain_script = script, chain_next = follower;
    if (!chained) return;
    float step = read_float(fs + 4), was = read_float(end), spread = spread_end(was, step);
    if (!spread) return;
    write_float(end, spread);
    moving.script = script, moving.end = end, moving.frame = frame, moving.was = was, moving.spread = spread;
    if (nlog < 8) {
        nlog++;
        LOG("[camera] a move of %g frames at %.5f per frame in a chain: spread evenly over its frames (end %.3f)\n", was,
            step, spread);
    }
}

#define AS_WRAPPER(name, addr, id, kind, no_wait) \
    static void name##_command(Cpu *c) { camera_command(c, C_##name); }
CAMERA_COMMANDS(AS_WRAPPER)

// (main.c, after dispatch_init: before the game runs)
void smrpg_camera_steps_init(void) {
    const char *e = getenv("LARECOMP_CAMERA_STEPS");
    if (e && !atoi(e)) {
        LOG("[camera] LARECOMP_CAMERA_STEPS=0: the camera moves of field scripts are the game's\n");
        return;
    }
#define AS_ADDRESS(name, addr, id, kind, no_wait) smrpg_addr(addr),
    const uint64_t at[N_COMMANDS] = {CAMERA_COMMANDS(AS_ADDRESS)};
#define AS_HANDLER(name, addr, id, kind, no_wait) name##_command,
    static const GuestFn wrappers[N_COMMANDS] = {CAMERA_COMMANDS(AS_HANDLER)};
    camera_at = FIELD_CAMERA, command_at = SCRIPT_COMMAND, system_at = FIELD_SYSTEM;
    bool all = camera_at && command_at && system_at;
    for (int k = 0; all && k < N_COMMANDS; k++) all = at[k] && (originals[k] = dispatch_lookup(at[k]));
    if (!all) {
        LOG("[camera] game functions missing: the camera moves of field scripts are the game's\n");
        return;
    }
    static bool registered;  // (boot() runs again on an in-process restart; hle_override only adds)
    if (!registered) {
        registered = true;
        for (int k = 0; k < N_COMMANDS; k++) hle_override(at[k], wrappers[k], "ScriptCommandClass.cmd_set_camera");
    }
}
