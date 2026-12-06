// (SMRPG) The setup step, apart from who shows it: puts the player's copy of the game in the data folder's extracted/
// and builds the game code there for this PC (runtime/prepare_posix.c holds the work).
//  - "smrpg-recomp --prepare" (RecompLauncher's setup step) prints its progress as "progress <0..1> <text>" lines;
//  - a double click on Linux shows it as a window (runtime/ui/setup_linux.mm).
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // now and then, from the thread prepare_run runs on: how far the whole setup is (0..1) and what it is doing. step
    // is true when the text is a new step (a new line for the log); otherwise it is the same step going on.
    void (*progress)(void *ud, double fraction, const char *text, int step);
    // 1: for the setup window - the texts in the player's language (as the menu's), and the build's steps on their own
    // (the window's headline says what they are part of). 0: as --prepare prints them for RecompLauncher, in English.
    int window;
} PrepareCb;

// Puts the copy at `game` in place and builds the game code (NULL: the copy an earlier setup left in extracted/).
// 0: the game is ready to start (it was built already, too); 1: it failed and why says why, in words the player can
// act on; 2: *cancel was set (the player closed or cancelled the setup window) - what was put in place so far stays,
// and the next run goes on from there.
int prepare_run(const char *game, const PrepareCb *cb, void *ud, volatile int *cancel, char *why, size_t n);

#ifdef __cplusplus
}
#endif
