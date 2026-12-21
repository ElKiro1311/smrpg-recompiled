// (SMRPG) "Jump with the talk button" (Menu > Controls): on the field, A (talk / confirm) also makes Mario jump.
//
// The field reads its buttons through FieldInput's own getters: Button.get_Talk (A) and Button.get_Jump (B), each false
// while the field's input is locked (an event, a message, a menu), else NpadState.GetButtonDown(that button) - pressed
// now and not in the frame before. tools/patches.py (FIELD_JUMP_SITE) has get_Jump ask for the buttons given here. So
// nothing else sees a button that was not pressed (in a menu or a message B is "cancel"), and the press that closes a
// message does not jump: A is still down when the field takes its input back, and that is no new press.
//
// A jumps only when it has nothing else to do. The game says so in FieldSystem's statics: TalkableCharacter (+0x250),
// who or what stands in reach; ButtonGuideType (+0x204), the "A: Talk" prompt this frame's events ask for, and
// ButtonGuideLastType (+0x208), the one on the screen; MapPipeExitId (+0x1f0), the pipe Mario stands on (A goes in).
// Not in a minigame: there the game reads A itself (in the mine cart, held, it brakes), so making it jump too would
// double the button up. While a minigame runs (hle/minigame_rate.c), get_Jump gives only B.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "../game_addresses.h"
#include "../hle.h"
#include "../settings.h"

enum { NPAD_A = 1, NPAD_B = 2 };

// (the game's main thread, from Button.get_Jump: FieldSystem's class is set up, a character of its is being updated)
int rt_field_jump_buttons(void) {
    if (!g_settings.jump_with_talk) return NPAD_B;
    extern bool rt_minigame_running(void);  // (hle/minigame_rate.c: a minigame running, not abandoned)
    static int log_on = -1, was = -1;  // (mode: -1 none yet, 0 A jumps, 1 A talks, 2 A is the minigame's)
    if (log_on < 0) log_on = getenv("LARECOMP_LOG_JUMP") != NULL;
    if (rt_minigame_running()) {
        if (log_on && was != 2) {
            was = 2;
            LOG("[field] A is the minigame's\n");
        }
        return NPAD_B;
    }
    static uint64_t slot;  // (FieldSystem's TypeInfo variable)
    if (!slot) slot = smrpg_addr(0x7003a579d8ull);
    uint64_t var = slot ? LD64(slot) : 0, klass = var ? LD64(var) : 0, st = klass ? LD64(klass + 0xb8) : 0;
    if (!st) return NPAD_B;
    bool busy = LD64(st + 0x250) || (int32_t)LD32(st + 0x204) > 0 || (int32_t)LD32(st + 0x208) > 0 ||
                (int32_t)LD32(st + 0x1f0) > 0;
    if (log_on && was != busy) {
        was = busy;
        LOG("[field] A %s (in reach %d, prompt %d / %d, pipe %d)\n", busy ? "talks" : "jumps", LD64(st + 0x250) != 0,
            (int32_t)LD32(st + 0x204), (int32_t)LD32(st + 0x208), (int32_t)LD32(st + 0x1f0));
    }
    return busy ? NPAD_B : NPAD_A | NPAD_B;
}
