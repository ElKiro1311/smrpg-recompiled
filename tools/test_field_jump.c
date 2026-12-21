// Test of "Jump with the talk button" (runtime/hle/field_jump.c) together with the minigame hold
// (runtime/hle/minigame_rate.c), without the game: the two real files are compiled with the minimum
// around them - the settings, the clock (plat_now_ns), smrpg_addr and the game's memory (LD64 reads
// the address directly, so reserving a page where the function looks for FieldSystem is enough).
//
// usage: test_field_jump [basic|mg60off]     (tools/test_field_jump.sh builds and runs it; the
// mg60off case is run with LARECOMP_MINIGAME_60=0, which minigame_rate.c reads once, at first use)
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "settings.h"

// ---- what field_jump.c and minigame_rate.c need from the rest of the runtime
Settings g_settings;  // (jump_with_talk, world_map_above_60: set by each case below)

static uint64_t fake_now;
uint64_t plat_now_ns(void) { return fake_now; }  // (the clock both files read: advanced by the cases)

// The game's memory, as field_jump.c reaches it: slot = smrpg_addr(0x7003a579d8) (FieldSystem's
// TypeInfo variable); var = LD64(slot), klass = LD64(var), statics = LD64(klass + 0xb8), and the
// fields at statics + 0x250 (TalkableCharacter), +0x204 / +0x208 (ButtonGuideType / LastType) and
// +0x1f0 (MapPipeExitId).
static unsigned char fake[8192];
enum { F_SLOT = 0x000, F_VAR = 0x100, F_KLASS = 0x200, F_STATICS = 0x400 };
uint64_t smrpg_addr(uint64_t a) {
    (void)a;
    return (uint64_t)(uintptr_t)fake;
}
static void put64(int off, uint64_t v) { memcpy(fake + off, &v, sizeof v); }
static void put32(int off, uint32_t v) { memcpy(fake + off, &v, sizeof v); }
static void reset_field(void) {
    memset(fake, 0, sizeof fake);
    put64(F_SLOT, (uint64_t)(uintptr_t)(fake + F_VAR));
    put64(F_VAR, (uint64_t)(uintptr_t)(fake + F_KLASS));
    put64(F_KLASS + 0xb8, (uint64_t)(uintptr_t)(fake + F_STATICS));
}
static void set_talkable(int v) { put64(F_STATICS + 0x250, v ? 1 : 0); }
static void set_prompt(int off, int v) { put32(F_STATICS + off, (uint32_t)v); }
static void set_pipe(int v) { put32(F_STATICS + 0x1f0, (uint32_t)v); }

// ---- the real files under test
int rt_field_jump_buttons(void);                    // (runtime/hle/field_jump.c)
void rt_minigame_note(uint64_t inst, const char *cls);  // (runtime/hle/minigame_rate.c, once per frame)
void rt_minigame_update(void);                      // (the minigame's Update ran this frame)
int rt_minigame_vsync_hz(int hz);                   // (the vsync's period)
bool rt_minigame_60(void);                          // (hle/vk_lsfg: while a minigame holds the vsync at 60 Hz)

enum { NPAD_A = 1, NPAD_B = 2 };
static int failures;
static void check(int got, int want, const char *what) {
    if (got != want) {
        failures++;
        fprintf(stderr, "FAIL %s: got %d, want %d\n", what, got, want);
    } else {
        fprintf(stderr, "ok   %s (%d)\n", what, got);
    }
}
static void check_buttons(int want, const char *what) { check(rt_field_jump_buttons(), want, what); }
static void check_hz(int want180, int want60, const char *what) {
    char b[128];
    snprintf(b, sizeof b, "%s: vsync_hz(180)", what);
    check(rt_minigame_vsync_hz(180), want180, b);
    snprintf(b, sizeof b, "%s: vsync_hz(60)", what);
    check(rt_minigame_vsync_hz(60), want60, b);
    snprintf(b, sizeof b, "%s: rt_minigame_60", what);
    check(rt_minigame_60() ? 1 : 0, want180 == 60 ? 1 : 0, b);
}
static void note(uint64_t inst, const char *cls) { rt_minigame_note(inst, cls); }
static void frame(uint64_t inst, const char *cls) {  // (one frame: the minigame was updated, then noted)
    rt_minigame_update();
    rt_minigame_note(inst, cls);
}

static void field_cases(void) {
    // Option off: only B - with nothing near and with someone to talk to.
    g_settings.jump_with_talk = false;
    reset_field();
    check_buttons(NPAD_B, "option off, nothing near");
    set_talkable(1);
    check_buttons(NPAD_B, "option off, someone in reach");
    reset_field();

    // Option on, and A has nothing else to do: A and B.
    g_settings.jump_with_talk = true;
    check_buttons(NPAD_A | NPAD_B, "option on, nothing near");

    // ...but not when A talks (someone in reach, the "A: Talk" prompt) or goes into a pipe.
    set_talkable(1);
    check_buttons(NPAD_B, "option on, someone in reach");
    set_talkable(0);
    set_prompt(0x204, 1);  // ButtonGuideType ("A: Talk" this frame)
    check_buttons(NPAD_B, "option on, A: Talk prompt");
    set_prompt(0x204, 0);
    set_prompt(0x208, 2);  // ButtonGuideLastType (the prompt on the screen)
    check_buttons(NPAD_B, "option on, A: Talk prompt (last)");
    set_prompt(0x208, 0);
    set_pipe(5);  // MapPipeExitId
    check_buttons(NPAD_B, "option on, on a pipe");
    set_pipe(0);
    check_buttons(NPAD_A | NPAD_B, "option on, nothing near again");
}

static void basic(void) {
    const char *some = "SomeMiniGame";
    fake_now = 1000000000ull;
    g_settings.world_map_above_60 = false;
    field_cases();

    note(0, NULL);
    check_hz(180, 60, "no minigame");
    check_buttons(NPAD_A | NPAD_B, "option on, no minigame");

    // A minigame runs: A is the minigame's, only B jumps - and the vsync holds at 60 Hz.
    frame(0x1000, some);
    note(0x1000, some);
    check_buttons(NPAD_B, "option on, minigame running");
    check_hz(60, 60, "minigame running");
    // With the option off it is B either way.
    g_settings.jump_with_talk = false;
    check_buttons(NPAD_B, "option off, minigame running");
    g_settings.jump_with_talk = true;
    check_buttons(NPAD_B, "option on, minigame running again");

    // The world map is a minigame too: held at 60 Hz by default, not above it on request - but A
    // never jumps in it either way.
    frame(0x2000, "MiniGameMap");
    note(0x2000, "MiniGameMap");
    check_buttons(NPAD_B, "option on, world map running");
    check_hz(60, 60, "world map running");
    g_settings.world_map_above_60 = true;
    note(0x2000, "MiniGameMap");
    check_buttons(NPAD_B, "option on, world map above 60");
    check_hz(180, 60, "world map above 60");
    g_settings.world_map_above_60 = false;
    note(0x2000, "MiniGameMap");
    check_buttons(NPAD_B, "option on, world map running again");
    check_hz(60, 60, "world map running again");

    // When the minigame ends, A jumps again.
    note(0, NULL);
    check_buttons(NPAD_A | NPAD_B, "option on, minigame ended");
    check_hz(180, 60, "minigame ended");

    // A minigame not updated for 30 s is abandoned: A jumps again (and the vsync is released, as
    // before); updated again, it holds both back.
    frame(0x4000, some);
    note(0x4000, some);
    check_buttons(NPAD_B, "option on, minigame running (stale case)");
    fake_now += 29000000000ull;  // 29 s without an update: still running
    note(0x4000, some);
    check_buttons(NPAD_B, "option on, minigame 29 s not updated");
    check_hz(60, 60, "minigame 29 s not updated");
    fake_now += 2000000000ull;  // 31 s in all
    note(0x4000, some);
    check_buttons(NPAD_A | NPAD_B, "option on, minigame 31 s not updated");
    check_hz(180, 60, "minigame 31 s not updated");
    frame(0x4000, some);
    note(0x4000, some);
    check_buttons(NPAD_B, "option on, minigame updated again");
    check_hz(60, 60, "minigame updated again");

    note(0, NULL);
    check_buttons(NPAD_A | NPAD_B, "option on, minigame ended (final)");
    check_hz(180, 60, "minigame ended (final)");
}

// LARECOMP_MINIGAME_60=0 (read once, by the shell): the minigames no longer command the vsync, but
// A still does not jump in them, and the abandoned one still frees it.
static void mg60off(void) {
    const char *some = "SomeMiniGame";
    fake_now = 1000000000ull;
    g_settings.world_map_above_60 = false;
    g_settings.jump_with_talk = true;
    reset_field();

    note(0, NULL);
    check_buttons(NPAD_A | NPAD_B, "mg60off, no minigame");
    check_hz(180, 60, "mg60off, no minigame");

    frame(0x1000, some);
    note(0x1000, some);
    check_buttons(NPAD_B, "mg60off, minigame running");
    check_hz(180, 60, "mg60off, minigame running");

    fake_now += 31000000000ull;  // 31 s without an update
    note(0x1000, some);
    check_buttons(NPAD_A | NPAD_B, "mg60off, minigame 31 s not updated");
    check_hz(180, 60, "mg60off, minigame 31 s not updated");
    frame(0x1000, some);
    note(0x1000, some);
    check_buttons(NPAD_B, "mg60off, minigame updated again");
    check_hz(180, 60, "mg60off, minigame updated again");

    g_settings.world_map_above_60 = true;
    frame(0x2000, "MiniGameMap");
    note(0x2000, "MiniGameMap");
    check_buttons(NPAD_B, "mg60off, world map above 60");
    check_hz(180, 60, "mg60off, world map above 60");

    note(0, NULL);
    check_buttons(NPAD_A | NPAD_B, "mg60off, minigame ended");
    check_hz(180, 60, "mg60off, minigame ended");
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "basic";
    if (!strcmp(what, "basic"))
        basic();
    else if (!strcmp(what, "mg60off"))
        mg60off();
    else {
        fprintf(stderr, "usage: %s [basic|mg60off]\n", argv[0]);
        return 2;
    }
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    fprintf(stderr, "all checks passed\n");
    return 0;
}
