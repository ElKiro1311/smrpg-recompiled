// Exercise the actual parser/resolver/save path with isolated configuration files.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "settings.h"

float vk_display_hz_cached(void) { return 0; }  // (settings.c's vsync clamp: unknown, as before the first frame)
bool bind_settings_load(const char *key, const char *val) { (void)key; (void)val; return false; }
void bind_settings_save(FILE *file) { (void)file; }

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "upscaler-auto")) {  // "upscaler = auto" / no upscaler line: the GPU's default
        settings_load();
        assert(g_settings.upscaler_auto);
        settings_resolve_defaults(true);
        assert(g_settings.upscaler == UPSCALE_BILINEAR && g_default_upscaler == UPSCALE_BILINEAR);
        settings_resolve_defaults(false);
        assert(g_settings.upscaler == UPSCALE_SHARP);
        settings_save();  // (still "auto")
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "res-auto")) {  // "resolution = auto" / none: Match display on every GPU (Dynamic is no default yet)
        settings_load();
        assert(g_settings.res_auto);
        settings_resolve_defaults(true);
        assert(g_settings.res_mode == RES_MATCH && g_default_res_mode == RES_MATCH && g_gpu_integrated);
        settings_resolve_defaults(false);
        assert(g_settings.res_mode == RES_MATCH && !g_gpu_integrated);
        settings_save();  // (still "auto")
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "res-chosen")) {  // a saved resolution is kept on an integrated GPU
        settings_load();
        assert(!g_settings.res_auto);
        int mode = g_settings.res_mode;
        settings_resolve_defaults(true);
        assert(g_settings.res_mode == mode);
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "upscaler-chosen")) {  // a choice is kept on an integrated GPU
        settings_load();
        assert(!g_settings.upscaler_auto);
        settings_resolve_defaults(true);
        assert(g_settings.upscaler == UPSCALE_SHARP);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "colours")) {  // Cosmetics colour rows: palette names, #RRGGBB, older names
        settings_load();
        assert(g_settings.tunic.pick == 3);                                          // Yellow (older tunic) -> Gold
        assert(g_settings.hearts.pick == 9);                                         // Pink
        assert(g_settings.hair.pick == COL_CUSTOM && g_settings.hair.rgb == 0x12AB34);
        assert(g_settings.shield.pick == COL_DEFAULT);                               // unknown -> Default
        assert(g_settings.skin.pick == COL_RANDOM);
        settings_save();
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "rando-options")) {  // the New seed options (an opaque seed ID), kept as saved
        settings_load();
        assert(!strcmp(g_settings.rando_options, argv[2]));
        settings_save();
        return 0;
    }
    // the panel's pause, <later> <expected>: <later> 1 stands for a later version that turns it off by default (the
    // value set before settings_load is what it takes as the default), 0 leaves this version's own default
    if (argc == 4 && !strcmp(argv[1], "menu-pause")) {
        if (atoi(argv[2])) g_settings.menu_pause = false;
        settings_load();
        assert(g_settings.menu_pause == (atoi(argv[3]) != 0));
        settings_save();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "reset-video")) {  // the Video tab's "Reset": the pause on again, not a choice
        settings_load();
        settings_reset_video();
        assert(g_settings.menu_pause && !g_settings.menu_pause_chosen);
        settings_save();
        return 0;
    }
    assert(argc == 3);
    // "Confirm in the game's menus": as in the game without its line. The cases with an empty seed add the line
    // themselves (settings_load reads the file once per process).
    bool own_line = !argv[2][0];
    if (own_line) {
        FILE *ini = fopen(getenv("LARECOMP_SETTINGS"), "ab");
        assert(ini);
        fputs("game_menu_confirm = controller\n", ini);
        fclose(ini);
    }
    settings_load();
    assert(!g_settings.upscaler_auto);
    assert(!strcmp(settings_language(), argv[1]));
    assert(!strcmp(g_settings.rando_seed, argv[2]));
    assert(g_settings.aspect == ASPECT_ORIGINAL);
    assert(g_settings.upscaler == UPSCALE_BILINEAR);
    assert(g_settings.prompts == PROMPTS_XBOX);
    assert(g_settings.volume == 1.25f);
    assert(g_settings.game_menu_confirm == (own_line ? MENU_CONFIRM_CONTROLLER : MENU_CONFIRM_GAME));
    settings_save();
    char saved[16384] = {0};
    FILE *f = fopen(getenv("LARECOMP_SETTINGS"), "r");
    assert(f && fread(saved, 1, sizeof saved - 1, f) > 0);
    fclose(f);
    assert(strstr(saved, own_line ? "\ngame_menu_confirm = controller\n" : "\ngame_menu_confirm = game\n"));
    return 0;
}
