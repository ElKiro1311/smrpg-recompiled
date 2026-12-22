// (SMRPG) Cheats tab: the options of runtime/hle/cheats_smrpg.c (settings g_settings.cheat_*, all off by default; they
// apply at once - the difficulty from the next battle - and are saved with the other settings when the menu closes).
// Link's Awakening's tab is cheats.mm.
// The Thought Peek panel (cheat_peek_panel) is drawn by peek_panel_draw, from menu.mm, over the game.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "imgui.h"
#include "option_rows.h"

extern "C" {
#include "../difficulty.h"
#include "../peek.h"
#include "../settings.h"
#include "tr.h"
}

// A multiplier setting (1 = off, 2..4) as a choice: Off, x2, x3, x4
static void multiplier_row(const char *label, int *mult, const char *desc) {
    static const char *const names[] = {"Off", "x2", "x3", "x4"};
    int i = *mult < 1 ? 0 : *mult > 4 ? 3 : *mult - 1;
    if (opt_choice(label, &i, names, 4, 0, desc)) *mult = i + 1;
}

extern "C" void cheats_smrpg_draw(float scale) {
    opt_begin("##cheats_smrpg", scale);
    opt_section("Difficulty");
    opt_int("Enemy HP", &g_settings.cheat_enemy_hp, DIFF_MIN, DIFF_MAX, DIFF_STEP, 100, "%d%%",
            "How much HP enemies have; 100% is the game's own. A few bosses with scripted phases never go below it. "
            "Applies from the next battle.");
    opt_int("Enemy attack", &g_settings.cheat_enemy_attack, DIFF_MIN, DIFF_MAX, DIFF_STEP, 100, "%d%%",
            "How strong the enemies' physical attacks are; 100% is the game's own. Applies from the next battle.");
    opt_int("Enemy magic attack", &g_settings.cheat_enemy_magic, DIFF_MIN, DIFF_MAX, DIFF_STEP, 100, "%d%%",
            "How strong the enemies' magic is, their healing spells too; 100% is the game's own. Fixed damage stays "
            "the same. Applies from the next battle.");

    opt_section("Battle rewards");
    multiplier_row("Battle EXP", &g_settings.cheat_battle_exp,
                   "Multiplies the EXP each party member gets from the battles you win and from enemies beaten "
                   "with a Star. A reward of 0 stays 0.");
    multiplier_row("Battle coins", &g_settings.cheat_battle_coins,
                   "Multiplies the coins you get from the battles you win. The purse still holds 9999 at most.");
    multiplier_row("Battle Frog Coins", &g_settings.cheat_battle_frog,
                   "Multiplies the Frog Coins you get from the battles you win. Only some enemies give Frog Coins, so "
                   "a battle that gives none still gives none.");

    opt_section("In battle");
    opt_toggle("Timing indicator always shown", &g_settings.cheat_action_guide, false,
               "Shows the button prompt of the action commands in every battle, not only until you have mastered "
               "them.");
    opt_toggle("Action commands always perfect", &g_settings.cheat_action_perfect, false,
               "Timed hits, blocks and specials happen by themselves, always perfect.");
    opt_toggle("Perfect hits only hit the target", &g_settings.cheat_one_target, false,
               "Turns off the rule of this version that a perfect normal attack also damages the other enemies.");

    opt_toggle("An elite enemy in every battle", &g_settings.cheat_elite, false,
               "One enemy in every ordinary battle is an elite (orange name): stronger, with double EXP and coins and a "
               "Frog Coin.");
    opt_toggle("Always Lucky", &g_settings.cheat_lucky, false,
               "After every ordinary battle you win, play the Lucky egg game (it can double the EXP or the coins). "
               "The Lucky flower animation during the battle is not shown.");

    opt_toggle("Thought Peek panel", &g_settings.cheat_peek_panel, false,
               "In battle, shows the HP, weaknesses and resistances of the enemies you have Thought Peeked (the game "
               "remembers them per enemy type).");

    opt_section("Field");
    opt_toggle("Field speed x1.5", &g_settings.cheat_field_speed, false,
               "Mario moves one and a half times as fast in towns and dungeons (normal walking only).");
    opt_toggle("No battles from touching enemies", &g_settings.cheat_no_touch, false,
               "Touching an ordinary enemy on the field no longer starts a battle. Story and boss battles still "
               "start.");
    opt_toggle("Signal Ring always on", &g_settings.cheat_signal_ring, false,
               "The Signal Ring's effect is always on, on the maps that have hidden chests, without wearing the ring. "
               "It starts the next time a map loads.");

    opt_section("Minigames");
    opt_toggle("Easy Yoshi race", &g_settings.cheat_yoshi_race, false,
               "In the Yoshi race on Yo'ster Isle, every beat of your Yoshi counts as a perfectly timed press, so it "
               "runs at the top speed without your having to press to the beat. Boshi and the other racers are "
               "unchanged.");
    opt_end();
}

// The Thought Peek panel (runtime/hle/cheats_smrpg.c has the data; this thread never reads the game's memory). Drawn
// like the FPS counter, from menu_render: the output's height / 1080 scales it. It sits in the top left corner: in a
// battle the command menu is around the active character in the middle of the arena, the party's HP and FP at the
// bottom right, and the FPS counter (if on) at the top right; the enemies' names and hits appear over the arena.
extern "C" int peek_panel_wanted(void) {
    PeekRow rows[PEEK_MAX_ROWS];
    return g_settings.cheat_peek_panel && rt_peek_get(rows, PEEK_MAX_ROWS) > 0;
}

extern "C" void peek_panel_draw(ImVec2 display, float scale) {
    PeekRow rows[PEEK_MAX_ROWS];
    int n = rt_peek_get(rows, PEEK_MAX_ROWS);
    if (!g_settings.cheat_peek_panel || n <= 0) return;
    ImGui::SetNextWindowPos(ImVec2(16 * scale, 16 * scale), 0, ImVec2(0, 0));
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##peek", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetWindowFontScale(0.62f);
    static const char *const el_names[PEEK_ELEMENTS] = {"Jump", "Fire", "Thunder", "Ice"};
    for (int i = 0; i < n; i++) {
        const PeekRow &r = rows[i];
        if (r.wide) ImGui::TextColored(ImVec4(0.93f, 0.76f, 0.33f, 1), tr("Enemy %d"), i + 1);  // (no glyphs for its name)
        else ImGui::TextColored(ImVec4(0.93f, 0.76f, 0.33f, 1), "%s", r.name);
        ImGui::SameLine();
        ImGui::Text(tr("HP %d/%d"), r.hp, r.hp_max);
        // weak (2), resists (reduce 3, high reduce 4), immune (no effect 1): the elements of each kind in one line
        static const struct { const char *label; int lo, hi; } kinds[] = {{"Weak:", 2, 2}, {"Resists:", 3, 4}, {"Immune:", 1, 1}};
        char line[160] = "";
        for (const auto &k : kinds) {
            char part[80] = "";
            for (int e = 0; e < PEEK_ELEMENTS; e++)
                if (r.element[e] >= k.lo && r.element[e] <= k.hi)
                    snprintf(part + strlen(part), sizeof part - strlen(part), "%s%s", part[0] ? ", " : "", tr(el_names[e]));
            if (part[0]) snprintf(line + strlen(line), sizeof line - strlen(line), "%s%s %s", line[0] ? "   " : "", tr(k.label), part);
        }
        if (line[0]) ImGui::TextUnformatted(line);
    }
    ImGui::End();
}
