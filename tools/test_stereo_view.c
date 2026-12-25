// The 3D modes without the game: the menu list and the saved values, and side by side at full width's halves
// (runtime/nvn/stereo_view.h), through the real settings parser. Run by tools/test_stereo_view.py.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "settings.h"
#include "nvn/stereo_view.h"

float vk_display_hz_cached(void) { return 0; }
bool bind_settings_load(const char *key, const char *val) { (void)key; (void)val; return false; }
void bind_settings_save(FILE *file) { (void)file; }

int main(int argc, char **argv) {
    if (argc == 2) {  // the saved value read by the parser, and written back
        settings_load();
        assert(g_settings.stereo_mode == atoi(argv[1]));
        settings_save();
        return 0;
    }
    // the saved values never change: they are in players' settings
    assert(STEREO_OFF == 0 && STEREO_SBS == 1 && STEREO_TAB == 2 && STEREO_LEIA == 3 && STEREO_SBS_FULL == 4);
    // the menu's list: the new one right after "Side by side", every value once, and back
    static const int list[STEREO_LIST_N] = {0, 1, 4, 2, 3};
    for (int i = 0; i < STEREO_LIST_N; i++) {
        assert(stereo_list_mode(i) == list[i]);
        assert(stereo_list_pos(list[i]) == i);
    }
    assert(stereo_list_mode(-1) == STEREO_OFF && stereo_list_mode(STEREO_LIST_N) == STEREO_OFF);
    assert(stereo_list_pos(-1) == 0 && stereo_list_pos(5) == 0);
    // what everything is laid out for: half the window at full width, the window otherwise
    for (int m = 0; m <= STEREO_SBS_FULL; m++) {
        bool full = m == STEREO_SBS_FULL;
        assert(stereo_view_width(m, 2560) == (full ? 1280 : 2560));
        assert(stereo_view_width(m, 3840) == (full ? 1920 : 3840));
        assert(stereo_view_width(m, 2561) == (full ? 1280 : 2561));  // (odd: the last column stays black)
        assert(stereo_view_width(m, 1) == 1 && stereo_view_width(m, 0) == 0);
        // the pointer: either half is the same place
        for (int x = 0; x < 2560; x++) {
            float got = stereo_view_x(m, 2560, x + 0.5f);
            assert(got == (full && x >= 1280 ? x - 1280 + 0.5f : x + 0.5f));
        }
    }
    assert(stereo_view_x(STEREO_SBS_FULL, 2560, 0) == 0 && stereo_view_x(STEREO_SBS_FULL, 2560, 1280) == 0);
    assert(stereo_view_x(STEREO_SBS_FULL, 2560, 1279.5f) == 1279.5f);
    assert(stereo_view_x(STEREO_SBS_FULL, 2560, -3) == -3);  // (dragged out of the window)
    puts("list, widths and pointer passed");
    return 0;
}
