// (SMRPG) Difficulty (the "Cheats" tab): the arithmetic of Enemy HP / attack / magic attack, apart from the game so
// that tools/test_difficulty.py can check it.
#pragma once
#include <stdint.h>

#define DIFF_MIN 50
#define DIFF_MAX 300
#define DIFF_STEP 25

// A percent as the setting keeps it: 50..300 in steps of 25 (a hand-written one moves to the nearest)
static inline int diff_percent(int pct) {
    if (pct < DIFF_MIN) return DIFF_MIN;
    if (pct > DIFF_MAX) return DIFF_MAX;
    return (pct + DIFF_STEP / 2) / DIFF_STEP * DIFF_STEP;
}

// A stat times the percent, to the nearest whole number: 0 stays 0, and a stat above 0 never ends at 0
static inline int diff_scale(int value, int pct) {
    if (value <= 0 || pct == 100) return value;
    int64_t v = ((int64_t)value * pct + 50) / 100;
    return v < 1 ? 1 : v > INT32_MAX ? INT32_MAX : (int)v;
}

// Enemy HP. The game reads some enemies' HP against fixed numbers, not against their maximum, so their fights are
// left as they are where another HP would break them:
//  - a phase, a line or a move that comes at "HP <= N" (BattleEvent's triggers, EnemyEventAI, and
//    after_app_skill_ev_depends_on_chara_id): with less HP than the game's it would come too early, some at the first
//    hit, so theirs never goes below the game's (with more, every phase still comes, in the same order);
//  - 1572 picks another move above 3999 HP (ai_smithy_body), more than the game ever gives it: it stops there.
static inline int diff_enemy_hp(int enemy_id, int hp, int pct) {
    static const int fixed[] = {1504, 1507, 1509, 1510, 1513, 1517, 1522, 1533, 1534, 1535, 1538, 1542, 1590};
    int v = diff_scale(hp, pct);
    for (int i = 0; i < (int)(sizeof fixed / sizeof fixed[0]); i++)
        if (enemy_id == fixed[i] && v < hp) return hp;
    if (enemy_id == 1572 && v > 3999) return hp > 3999 ? hp : 3999;
    return v;
}

// The current HP of a bar whose maximum went from max to max2: the same share of it, to the nearest, and never 0 for
// an enemy still standing. The floor and the cap above are the maximum's alone: the current HP just follows.
static inline int diff_current(int cur, int max, int max2) {
    if (cur <= 0 || max <= 0 || max2 == max) return cur;
    int64_t v = ((int64_t)cur * max2 + max / 2) / max;
    return v < 1 ? 1 : v > INT32_MAX ? INT32_MAX : (int)v;
}
