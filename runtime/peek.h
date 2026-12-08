// (SMRPG) The Thought Peek panel's data: what the game thread copies out of the battle (tools/game_overrides.c peek_tick ->
// runtime/hle/cheats_smrpg.c) and the menu's drawing code reads (runtime/ui/cheats_smrpg.mm). Plain data, no guest pointers.
#pragma once
#include <stdint.h>

enum { PEEK_MAX_ROWS = 8, PEEK_NAME_BYTES = 100, PEEK_NAME_UNITS = 30 /* UTF-16 units kept of a name */, PEEK_ELEMENTS = 4 /* Jump, Fire, Thunder, Ice */ };
// An element's state in the game (ElementManager.ElementState): 0 normal, 1 no effect, 2 weak, 3 reduce, 4 high reduce
typedef struct {
    char name[PEEK_NAME_BYTES];  // UTF-8
    uint8_t wide;                // a code point above 0xFF: the menu font (Latin-1 only) has no glyph for it
    int hp, hp_max;
    int8_t element[PEEK_ELEMENTS];
} PeekRow;

#ifdef __cplusplus
extern "C" {
#endif
// The UI side: a copy of the last snapshot (up to max rows); returns how many rows (0: nothing to show)
int rt_peek_get(PeekRow *out, int max);
#ifdef __cplusplus
}
#endif
