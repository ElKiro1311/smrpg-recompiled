// (SMRPG) Stereoscopic 3D: what does not need the game or the window. The saved values, their order in the menu's list,
// and STEREO_SBS_FULL's halves (tools/test_stereo_view.py).
//
// STEREO_SBS_FULL is side by side for glasses and headsets that show each half of a double-wide screen as a screen of
// its own: everything laid out for the window (the picture's shape and size, the menu and what is drawn with it) is
// laid out for one half, and shown in both, not squeezed.
#pragma once
#include "../settings.h"

#define STEREO_LIST_N 5  // the menu's "3D" list: a saved value per place, which need not be the place's number
static inline int stereo_list_mode(int i) {
    static const int list[STEREO_LIST_N] = {STEREO_OFF, STEREO_SBS, STEREO_SBS_FULL, STEREO_TAB, STEREO_LEIA};
    return list[i >= 0 && i < STEREO_LIST_N ? i : 0];
}
static inline int stereo_list_pos(int mode) {
    for (int i = 0; i < STEREO_LIST_N; i++)
        if (stereo_list_mode(i) == mode) return i;
    return 0;
}
static inline int stereo_mode_valid(int n) { return n >= STEREO_OFF && n <= STEREO_SBS_FULL ? n : STEREO_OFF; }
// the width of what is laid out for a window this wide (an odd one: its last column stays black)
static inline int stereo_view_width(int mode, int window_w) {
    return mode == STEREO_SBS_FULL && window_w >= 2 ? window_w / 2 : window_w;
}
// a pointer's x in the window, as an x in that: the two halves are the same place
static inline float stereo_view_x(int mode, int window_w, float x) {
    float w = (float)stereo_view_width(mode, window_w);
    return mode == STEREO_SBS_FULL && x >= w ? x - w : x;
}
