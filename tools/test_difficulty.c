// (SMRPG) Difficulty: its arithmetic (runtime/difficulty.h) and its settings (runtime/settings.c). No game files.
// Run by tools/test_difficulty.py.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "difficulty.h"
#include "settings.h"

float vk_display_hz_cached(void) { return 0; }  // (settings.c's vsync clamp: unknown, as before the first frame)
bool bind_settings_load(const char *key, const char *val) { (void)key; (void)val; return false; }
void bind_settings_save(FILE *file) { (void)file; }

static int failed;
#define IS(got, want) do { long long g_ = (got), w_ = (want); \
    if (g_ != w_) { printf("line %d: %s is %lld, not %lld\n", __LINE__, #got, g_, w_); failed = 1; } } while (0)

static void arithmetic(void) {
    IS(diff_percent(100), 100);
    IS(diff_percent(-7), 50);
    IS(diff_percent(0), 50);
    IS(diff_percent(49), 50);
    IS(diff_percent(1000), 300);
    IS(diff_percent(112), 100);
    IS(diff_percent(113), 125);
    IS(diff_percent(287), 275);
    IS(diff_percent(288), 300);
    for (int p = DIFF_MIN; p <= DIFF_MAX; p += DIFF_STEP) IS(diff_percent(p), p);

    // at 100% every number is the game's, whatever the enemy
    static const int ids[] = {1, 1503, 1510, 1538, 1572, 1590, 1593};
    static const int values[] = {0, 1, 7, 320, 2000, 4600, 9999, 89991};
    for (int i = 0; i < (int)(sizeof ids / sizeof ids[0]); i++)
        for (int k = 0; k < (int)(sizeof values / sizeof values[0]); k++) {
            IS(diff_scale(values[k], 100), values[k]);
            IS(diff_enemy_hp(ids[i], values[k], 100), values[k]);
        }

    // to the nearest whole number; 0 stays 0 and nothing above 0 ends at 0
    IS(diff_scale(6, 125), 8);  // (7.5)
    IS(diff_scale(5, 50), 3);   // (2.5)
    IS(diff_scale(7, 75), 5);   // (5.25)
    IS(diff_scale(1, 50), 1);
    IS(diff_scale(0, 300), 0);
    IS(diff_scale(355, 300), 1065);
    // the most HP the game has, and the elite's x3 on it: far inside an int, and never past one
    IS(diff_scale(9999, 300), 29997);
    IS(diff_scale(89991, 300), 269973);
    IS(diff_scale(INT32_MAX, 300), INT32_MAX);

    // an ordinary enemy and a boss whose fight reads no fixed number
    IS(diff_enemy_hp(1503, 50, 200), 100);
    IS(diff_enemy_hp(1503, 50, 50), 25);
    // fights that read fixed HP numbers: never below the game's, up as usual
    static const int fixed[] = {1504, 1507, 1509, 1510, 1513, 1517, 1522, 1533, 1534, 1535, 1538, 1542, 1590};
    for (int i = 0; i < (int)(sizeof fixed / sizeof fixed[0]); i++) {
        IS(diff_enemy_hp(fixed[i], 800, 50), 800);
        IS(diff_enemy_hp(fixed[i], 800, 200), 1600);
    }
    // 1572: not past 3999
    IS(diff_enemy_hp(1572, 2000, 50), 1000);
    IS(diff_enemy_hp(1572, 2000, 175), 3500);
    IS(diff_enemy_hp(1572, 2000, 200), 3999);
    IS(diff_enemy_hp(1572, 2000, 300), 3999);

    // the current HP follows the maximum. A full bar stays full, whatever the enemy and the percent
    for (int i = 0; i < (int)(sizeof ids / sizeof ids[0]); i++)
        for (int k = 0; k < (int)(sizeof values / sizeof values[0]); k++)
            for (int p = DIFF_MIN; p <= DIFF_MAX; p += DIFF_STEP) {
                int max2 = diff_enemy_hp(ids[i], values[k], p);
                IS(diff_current(values[k], values[k], max2), max2);
            }
    // 400 of 800: half stays half; a maximum that did not move leaves it where it was
    IS(diff_current(400, 800, diff_enemy_hp(1503, 800, 50)), 200);
    IS(diff_current(400, 800, diff_enemy_hp(1510, 800, 50)), 400);
    IS(diff_current(400, 800, diff_enemy_hp(1510, 800, 200)), 800);
    IS(diff_current(1000, 2000, diff_enemy_hp(1572, 2000, 300)), 2000);  // (of 3999: not 3000)
    IS(diff_current(1, 9999, 4999), 1);
    IS(diff_current(0, 800, 400), 0);
}

// Loads the settings file in LARECOMP_SETTINGS (once a run), checks the three percents and saves it
static void settings(int hp, int attack, int magic) {
    settings_load();
    IS(g_settings.cheat_enemy_hp, hp);
    IS(g_settings.cheat_enemy_attack, attack);
    IS(g_settings.cheat_enemy_magic, magic);
    settings_save();
}

int main(int argc, char **argv) {
    if (argc == 4) settings(atoi(argv[1]), atoi(argv[2]), atoi(argv[3]));
    else arithmetic();
    return failed;
}
