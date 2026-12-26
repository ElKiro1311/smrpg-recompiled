// (SMRPG, issue #28 part 2) "Confirm in the game's menus" on "As on the controller": in the game's own menus the
// controller's bottom button is the game's A and the right one its B, as on an Xbox or PlayStation.
//  - By place, not by swapping A and B: a player who already has A at the bottom keeps it there, and A or B bound to
//    any other button keep working.
//  - A button keeps the meaning it had when the game first read it pressed, until it is released: a menu closed with
//    the right button (B there) must not do what that button does on the field (talk again) while it is still down.
// No SDL and no game memory here: tools/test_menu_confirm.c. The buttons come from fill_state (input.c).
#include "../hle.h"
#include "../settings.h"

#define NPAD_A (1ull << 0)
#define NPAD_B (1ull << 1)

// Would a press read now take the menus' meaning? option: g_settings.game_menu_confirm; family: input_menu_family of
// the game's controller (0, Nintendo: it confirms on the right there too, as ui/pad_nav.mm's south_confirms has it);
// menu: rt_game_menu_current.
bool rt_menu_confirm_here(int option, int family, int menu) {
    if (option != MENU_CONFIRM_CONTROLLER || family == 0) return false;
    switch (menu) {
    case GAME_MENU_PAUSE: case GAME_MENU_SHOP: case GAME_MENU_SAVE: case GAME_MENU_LOAD:
    case GAME_MENU_DIALOG: case GAME_MENU_TITLE: case GAME_MENU_WORLD_MAP: return true;
    default: return false;  // the field, a battle, a dialog still writing its text
    }
}

// The game's buttons for one read. down: what is down, with the controller's bottom and right buttons as
// MENU_CONFIRM_BOTTOM / _RIGHT; fresh: those of the two pressed since the game last read them (a new press, decided
// again even if the game never saw the button up); bottom, right: the game buttons the bindings give those two.
uint64_t rt_menu_confirm_buttons(MenuConfirm *m, uint64_t down, uint64_t fresh, uint64_t bottom, uint64_t right,
                                 bool here) {
    uint64_t face = down & (MENU_CONFIRM_BOTTOM | MENU_CONFIRM_RIGHT);
    uint64_t pressed = face & (fresh | ~m->held);  // (decided now)
    m->menu = (m->menu & face & ~pressed) | (here ? pressed : 0);
    m->held = face;
    uint64_t b = down & ~face;
    if (face & MENU_CONFIRM_BOTTOM) b |= m->menu & MENU_CONFIRM_BOTTOM ? NPAD_A : bottom;
    if (face & MENU_CONFIRM_RIGHT) b |= m->menu & MENU_CONFIRM_RIGHT ? NPAD_B : right;
    return b;
}
