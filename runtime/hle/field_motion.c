// (SMRPG 0.68.2) Field motion waits above 60 FPS (issue #24): a field script's wait for a character's motion also ends
// when that character is hidden.
//
// main 0x7001b23a00 = FieldCharacter.<SetAnimationEnumerator>d__63.MoveNext: the wait of a field script's motion
// command with "wait" (cmd_set_motion, cmd_set_motion_blend: ScriptCommandClass.SetScriptCharacterAnimation). Its
// first call starts the motion (FieldCharacter.SetAnimation(animationId, time)); then, once a frame, it waits until
// the character's animator is in that state (its short name hash, FieldCharacter.AnimationHash[animationId]) and then
// until the current state's normalized time reaches 1. A hidden animator doesn't advance, so while the character's
// object is hidden the wait stays open, and the script thread with it, until the object is shown again, maybe in a
// later part of the scene; only then does it go on with its commands.
// Issue #24, the throne room (m01c1f2a) the first time you talk to the Chancellor: the figure Mario turns into runs a
// loop of poses (52, 53, 54, idle) until the scene stops it. Above 60 FPS each waited pose ends closer to its clip's
// end, so the loop fits one more pass before the scene hides the figure; that pass's wait stayed open until the second
// time Mario turns into Peach, where the old loop and the new one drove the same figure: the old one's idle cut short
// the new one's crossfade into the pose, and the new one waited for that pose forever (at 240 FPS, 4 runs in 7).
// The wrapper runs the game's MoveNext; when that would wait one more frame (it returns true, in state 1 or 2) while
// the character's animator (FieldCharacter.m_animator, +0x68) is not active and enabled (Behaviour.isActiveAndEnabled),
// the wait ends there instead (state -1, false), as when the motion finishes. The old loop now ends when the figure is
// hidden, as it does at 60 FPS. A wait started on a hidden animator ends at once too: a motion set while its object is
// hidden doesn't play (its state never comes). No animator, or a destroyed one: the game's wait, untouched.
// MoveNext is only called through a pointer (IEnumerator.MoveNext: no BL or B to it, and no ADRP+ADD forming its
// address, in 1.0.0's or 1.0.1's main), and every indirect call goes through rt_dispatch, so hle_override catches every
// call (as in hle/movie_fit.c). It lives in the program, not in tools/game_overrides.c, so that the game code stays
// 0.68.1's (Makefile GAMELIB_SAME): updating builds nothing again.
// LARECOMP_ANIM_WAIT_HIDDEN=0: the game's wait. The log's "[field] the wait for motion ... ended" lines: the first 8.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "../game_addresses.h"
#include "../hle.h"

// the game's functions, by their address in main 1.0.0 (smrpg_addr: the same one in the version being played)
#define MOTION_WAIT smrpg_addr(0x7001b23a00ull)        // FieldCharacter.<SetAnimationEnumerator>d__63.MoveNext
#define MOTION_WAIT_RA smrpg_addr(0x7001b23ae0ull)     // (the return address of its GetCurrentAnimatorStateInfo call)
#define IS_ACTIVE_ENABLED smrpg_addr(0x7001799c00ull)  // Behaviour.get_isActiveAndEnabled

// (MOTION_WAIT, looked up once; MOTION_WAIT_RA: the return address given to the animator's check, a call site inside
// MoveNext as for its own calls, so that an exception's unwinding sees a frame of MoveNext there)
static uint64_t motion_wait_at, motion_wait_ra;
static GuestFn motion_wait_orig, f_is_active_enabled;
static int nlog;

// The enumerator: +0x10 its state (0 starts the motion; 1 waits for its state; 2 for its end; -1 done), +0x18 current,
// +0x20 the FieldCharacter, +0x28 animationId, +0x2c time, +0x30 the state's short name hash
static void motion_wait(Cpu *c) {
    uint64_t self = c->x[0], ret = c->x[30];
    motion_wait_orig(c);
    c->x[30] = ret;
    if (!(uint8_t)c->x[0]) return;  // (done by itself)
    int32_t state = (int32_t)LD32(self + 0x10);
    uint64_t chara = LD64(self + 0x20);
    uint64_t anim = chara ? LD64(chara + 0x68) : 0;
    if ((state != 1 && state != 2) || !anim || !LD64(anim + 0x10)) {  // (+0x10: a UnityEngine.Object's native object)
        c->x[0] = 1;
        return;
    }
    c->x[0] = anim, c->x[1] = 0, c->x[30] = motion_wait_ra;
    f_is_active_enabled(c);
    c->x[30] = ret;
    if ((uint8_t)c->x[0]) {  // (shown: it goes on waiting)
        c->x[0] = 1;
        return;
    }
    ST32(self + 0x10, 0xffffffffu);
    if (nlog < 8) {
        nlog++;
        LOG("[field] the wait for motion %d ended: its character's animator is hidden\n", (int32_t)LD32(self + 0x28));
    }
    c->x[0] = 0;
}

// (main.c, after dispatch_init: before the game runs)
void smrpg_field_motion_init(void) {
    const char *e = getenv("LARECOMP_ANIM_WAIT_HIDDEN");
    if (e && !atoi(e)) {
        LOG("[field] LARECOMP_ANIM_WAIT_HIDDEN=0: motion waits go on while their character is hidden (the game's)\n");
        return;
    }
    motion_wait_at = MOTION_WAIT, motion_wait_ra = MOTION_WAIT_RA;
    uint64_t iae = IS_ACTIVE_ENABLED;
    motion_wait_orig = motion_wait_at ? dispatch_lookup(motion_wait_at) : NULL;
    f_is_active_enabled = iae ? dispatch_lookup(iae) : NULL;
    if (!motion_wait_orig || !f_is_active_enabled || !motion_wait_ra) {
        LOG("[field] game functions missing: motion waits go on while their character is hidden (the game's)\n");
        return;
    }
    static bool registered;  // (boot() runs again on an in-process restart; hle_override only adds)
    if (!registered) {
        registered = true;
        hle_override(motion_wait_at, motion_wait, "FieldCharacter.SetAnimationEnumerator.MoveNext");
    }
}
