// (SMRPG, issue #28 part 1) Which menu the game is in right now, read from the game's own memory.
// With LARECOMP_LOG_GAME_MENU=1 it logs "[menu] <name> f=<frame>" whenever the answer changes.
//
// How it reads (same pattern as battle_rate.c's npad_state_addr): each class is reached through its
// metadata slot in main's data: *slot -> Il2CppClass*, statics = class + 0xb8. The slot addresses are
// main 1.0.0's; the 1.0.1 pair is the same place in 1.0.1, mapped by exact ADRP+ADD/LDR references
// from identical functions (herramientas/mapear_101.py's method) and checked against the 1.0.1 dump
// (salida-1.0.1): for these four slots every reference agrees the address did not move, so the pairs
// below are equal. They are spelled out per version on purpose: if a slot ever moves, only this file
// changes, and nothing here touches the game's code fingerprint (runtime/game_addresses/).
//
// What each branch means, in the order read_enum decides:
//  - battle (BattleManager statics + 8, _is_in_battle): none. The whole battle counts as no menu,
//    command menus and results included, so a button remap in menus never leaks into a battle.
//  - UI_Component.Menu._instance (statics + 0) alive and _CurrentMenu (+0x68, Menu.MenuID) set:
//    12 SHOP -> shop, 10 SAVE / 19 ENDING_SAVE -> save, 11 LOAD -> load, 4 MAP -> worldmap,
//    24 QUIT -> none (the menu is closing or the game is loading: the screen still shows the menu
//    for a few frames, see the test table in build/parte.md), 25 NONE -> no menu here,
//    anything else (0..23 pages: member, equip, special, item, diary, system, help, ...) -> pause.
//  - a dialog choice: MessageWindow's panel (_selecting +0x179) -> dialog. A dialog without a
//    choice counts too while it waits for a press: _pausing (+0x170, set by lineFeeder at the end
//    of a line, read by feeder, cleared by Update/Unpause on confirm) or _pausingInText (+0x172,
//    a pause inside the text). Checked in the game binary, 1.0.0 and 1.0.1 alike: while the text
//    is still being written both are 0. A battle returns none above, so battle messages never swap.
//    The panel must also be active in Unity (GameObject m_IsActive +0x56 and cached
//    activeInHierarchy +0x57, reached via m_CachedPtr -> m_GameObject +0x30): when the game closes
//    the box without a press (MessageWindow setForceCloseFrame -> MessagePanel.Update -> Hide()
//    -> SetActive(false); used by the matching minigame), _pausing (+0x170) stays 1 until another
//    text box opens (Hide() deactivates the GameObject, Update no longer runs, and nothing clears
//    +0x170), so checking only alive() would leave "dialog" active while the panel is already hidden.
//  - Title.InTitle (statics + 0): title, except while leaving the title through a load (QUIT above
//    sets a latch that the still-true InTitle must not undo; it clears when InTitle goes 0, when it
//    next goes 0 -> 1 arriving back at the title from somewhere else, or when the menu finished
//    closing (QUIT -> NONE) and InTitle then stays 1 for 120 presented frames: the player backed
//    out of the load list with B and is back at the title (InTitle never left 1 on that path, so
//    the first two clears could never fire). Confirming a load also passes QUIT -> NONE with
//    InTitle still 1, but InTitle goes 0 a few dozen frames later (measured 57, build/pruebas29/n1d),
//    inside the 120-frame wait, so the latch never reopens "title" during the load.
//  - the world map that is walked on is not a page of Menu but a minigame: MiniGameController.Instance
//    (statics + 0) is a MiniGameMap (hle/minigame_rate.c) -> worldmap. After all of the above, so a menu or a choice
//    over the map is still itself. Only while the minigame is being updated (rt_minigame_running): an Instance the
//    game never cleared must not turn the field's bottom button into A.
// Every pointer is checked against the guest range and Unity objects against m_CachedPtr (+0x10):
// the menu objects may not exist yet, or be already destroyed, and this must never crash.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../game_addresses.h"
#include "../hle.h"
#include "../rt.h"

extern uint64_t renderer_present_count(void);
extern const GameVersion *game_version(void);

// Metadata slots (*slot -> Il2CppClass*): statics = class + 0xb8 (battle_rate.c's pattern).
#define MENU_V100    0x7003a57e78ull
#define MENU_V101    0x7003a57e78ull  // UI_Component.Menu: statics + 0 = _instance (1127 exact 1.0.1 refs, build/map_slots.out)
#define TITLE_V100   0x7003a69590ull
#define TITLE_V101   0x7003a69590ull  // Title: statics + 0 = InTitle (4 exact refs; runtime-checked, see parte.md)
#define BATTLE_V100  0x7003a57e48ull
#define BATTLE_V101  0x7003a57e48ull  // Battle.BattleManager: statics + 8 = _is_in_battle (3647 exact refs)
#define MW_MI_V100   0x7003a595d0ull
#define MW_MI_V101   0x7003a595d0ull  // MethodInfo slot: SingletonMonoBehaviour<MessageWindow>.get_Instance (99 refs)
#define MINI_V100    0x7003a648a8ull
#define MINI_V101    0x7003a648a8ull  // MiniGameController: statics + 0 = Instance (game_addresses/smrpg_v1_0_1.h)

enum { K_MENU, K_TITLE, K_BATTLE, K_MW_MI, K_MINI, K_COUNT };

static uint64_t slots[K_COUNT];
static int slots_set;
static uint64_t cached_klass[K_COUNT];

static int poll_started;       // a poll has run (the per-frame cache below is valid)
static uint64_t frame_cached;  // the presented frame the cache belongs to
static int enum_cached = -1;
static int leaving;            // QUIT seen while InTitle: suppress "title" until InTitle actually clears
static int prev_title0 = -1;   // last InTitle read (0/1; -1: not read yet), to spot arriving at the title
static int prev_menu_id = -1;  // last _CurrentMenu read, to spot QUIT -> NONE (menu finished closing)
static int back_frames;        // polls since QUIT -> NONE with InTitle still 1 (0: not counting; see read_enum)
static int last_logged = -1;   // enum of the last [menu] line (the first poll always logs its answer)

RT_ON_RESET(game_menu_reset) {
    memset(slots, 0, sizeof slots);
    memset(cached_klass, 0, sizeof cached_klass);
    slots_set = 0;
    poll_started = 0;
    frame_cached = 0;
    enum_cached = -1;
    leaving = 0;
    prev_title0 = -1;
    prev_menu_id = -1;
    back_frames = 0;
    last_logged = -1;
}

// The version is picked once, when game_version_select has run (before any game code polls input);
// until then the slots stay 0 and every read below answers "nothing there" instead of dereferencing 0.
static void set_slots(void) {
    if (slots_set) return;
    const GameVersion *v = game_version();
    if (!v || !v->key) return;
    bool v101 = !strcmp(v->key, "v1_0_1");
    slots[K_MENU] = v101 ? MENU_V101 : MENU_V100;
    slots[K_TITLE] = v101 ? TITLE_V101 : TITLE_V100;
    slots[K_BATTLE] = v101 ? BATTLE_V101 : BATTLE_V100;
    slots[K_MW_MI] = v101 ? MW_MI_V101 : MW_MI_V100;
    slots[K_MINI] = v101 ? MINI_V101 : MINI_V100;
    slots_set = 1;
}

static bool gp(uint64_t p) { return p >= GUEST_LO && p < GUEST_HI - 0x200 && !(p & 7ull); }
static uint64_t klass_of(int idx) {
    if (cached_klass[idx]) return cached_klass[idx];
    if (!slots[idx]) return 0;
    uint64_t p = LD64(slots[idx]);
    uint64_t k = gp(p) ? LD64(p) : 0;
    if (gp(k)) cached_klass[idx] = k;
    return cached_klass[idx];
}
static uint64_t statics_of(uint64_t klass) { return gp(klass) ? LD64(klass + 0xb8) : 0; }
static bool alive(uint64_t o) { return gp(o) && LD64(o + 0x10) != 0; }  // UnityEngine.Object.m_CachedPtr

// MessagePanel's GameObject active state, read from the native object behind m_CachedPtr
// (checked in main 1.0.0: Component::get_gameObject reads +0x30, GameObject::get_activeSelf
// reads +0x56, GameObject::IsActive/activeInHierarchy reads +0x57 with 0xff meaning dirty).
// When m_CachedPtr is not a guest pointer (the unit test fakes it as 1), treat it as active.
static bool panel_active(uint64_t o) {
    if (!alive(o)) return false;
    uint64_t comp = LD64(o + 0x10);
    if (!gp(comp)) return true;
    uint64_t go = LD64(comp + 0x30);
    if (!gp(go)) return false;
    if (LD8(go + 0x56) == 0) return false;
    return LD8(go + 0x57) != 0;
}

// SingletonMonoBehaviour<MessageWindow>.Instance, through the get_Instance MethodInfo slot:
// slot -> MethodInfo*, its +0x20 is the constructed singleton class, whose generic runtime data
// (+0xc0, then +0x10) is the MessageWindow class; its statics + 0 is the instance.
static uint64_t mw_instance(void) {
    if (!slots[K_MW_MI]) return 0;
    uint64_t p = LD64(slots[K_MW_MI]);
    uint64_t mi = gp(p) ? LD64(p) : 0;
    if (!gp(mi)) return 0;
    uint64_t k = LD64(mi + 0x20);
    if (!gp(k)) return 0;
    uint64_t rg = LD64(k + 0xc0);
    if (!gp(rg)) return 0;
    uint64_t t = LD64(rg + 0x10);
    uint64_t st = gp(t) ? LD64(t + 0xb8) : 0;
    return gp(st) ? LD64(st + 0x0) : 0;
}

// The running minigame is the world map (exact class name: WorldMapScene is only the scene).
static bool on_world_map(void) {
    extern bool rt_minigame_running(void);  // (hle/minigame_rate.c: a minigame running, not abandoned)
    if (!rt_minigame_running()) return false;
    uint64_t st = statics_of(klass_of(K_MINI));
    uint64_t inst = gp(st) ? LD64(st + 0x0) : 0;
    uint64_t klass = gp(inst) ? LD64(inst) : 0;
    uint64_t name = gp(klass) ? LD64(klass + 0x10) : 0;  // Il2CppClass.name (a C string: not aligned)
    return name >= GUEST_LO && name < GUEST_HI - 0x200 && !strcmp((const char *)(uintptr_t)name, "MiniGameMap");
}

static int log_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("LARECOMP_LOG_GAME_MENU") && atoi(getenv("LARECOMP_LOG_GAME_MENU")) != 0;
    return on;
}

static int read_enum(void) {
    // GAME_MENU_* (runtime/hle.h): 0 none 1 pause 2 shop 3 save 4 load 5 dialog 6 title 7 worldmap
    uint64_t bst = statics_of(klass_of(K_BATTLE));
    uint64_t mst = statics_of(klass_of(K_MENU));
    uint64_t tst = statics_of(klass_of(K_TITLE));
    int battle = gp(bst) && LD8(bst + 0x8) != 0;
    int title0 = gp(tst) ? LD8(tst + 0x0) : -1;
    int menu_id = -1;
    uint64_t menu_i = gp(mst) ? LD64(mst + 0x0) : 0;
    if (alive(menu_i)) menu_id = (int)LD32(menu_i + 0x68);

    if (battle) return GAME_MENU_NONE;
    if (title0 == 0) leaving = 0;                    // the load reached the field: the title is over
    if (title0 == 1 && prev_title0 == 0) leaving = 0;  // arrived back at the title from elsewhere
    prev_title0 = title0;
    if (menu_id == 24) { leaving = 1; back_frames = 0; }  // QUIT: closing / loading
    else if (prev_menu_id == 24 && menu_id == 25 && title0 == 1) back_frames = 1;
    else if (back_frames > 0) {
        // The menu finished closing with InTitle still 1. Backing out with B stays at the title
        // (InTitle remains 1); confirming a load clears InTitle a few dozen frames later (57
        // measured). Only release the latch once InTitle has held 1 for 120 polls.
        if (title0 == 1 && menu_id == 25) {
            if (++back_frames >= 120) { leaving = 0; back_frames = 0; }
        } else back_frames = 0;
    }
    prev_menu_id = menu_id;
    if (menu_id == 24) return GAME_MENU_NONE;
    if (menu_id >= 0 && menu_id != 25) {             // Menu.MenuID.NONE
        if (menu_id == 12) return GAME_MENU_SHOP;
        if (menu_id == 10 || menu_id == 19) return GAME_MENU_SAVE;
        if (menu_id == 11) return GAME_MENU_LOAD;
        if (menu_id == 4) return GAME_MENU_WORLD_MAP;
        return GAME_MENU_PAUSE;
    }
    uint64_t mw = mw_instance();
    uint64_t panel = alive(mw) ? LD64(mw + 0x18) : 0;  // MessageWindow.messagePanel
    // MessagePanel._selecting (+0x179), or without a choice: _pausing (+0x170) /
    // _pausingInText (+0x172) while the box waits for a press (see the header).
    // Check panel_active() so a box closed without a press (MessageWindow setForceCloseFrame ->
    // MessagePanel.Update -> Hide() -> SetActive(false)) does not stay "dialog" while _pausing
    // (+0x170) stays 1 until another text box opens (Update no longer runs to clear it).
    if (panel_active(panel) && (LD8(panel + 0x179) == 1 || LD8(panel + 0x170) == 1 || LD8(panel + 0x172) == 1))
        return GAME_MENU_DIALOG;
    if (title0 == 1 && !leaving) return GAME_MENU_TITLE;
    if (on_world_map()) return GAME_MENU_WORLD_MAP;
    return GAME_MENU_NONE;
}

// Once per presented frame (fill_state polls several times a frame; the cache serves the rest).
void rt_game_menu_poll(void) {
    set_slots();
    uint64_t fr = renderer_present_count();
    if (poll_started && fr == frame_cached) return;
    poll_started = 1;
    frame_cached = fr;
    enum_cached = read_enum();
    if (log_on() && enum_cached != last_logged) {
        LOG("[menu] %s f=%llu\n", rt_game_menu_name(enum_cached), (unsigned long long)fr);
        last_logged = enum_cached;
    }
}

int rt_game_menu_current(void) {
    if (enum_cached < 0) rt_game_menu_poll();
    return enum_cached;
}
const char *rt_game_menu_name(int e) {
    static const char *names[] = {"none", "pause", "shop", "save", "load", "dialog", "title", "worldmap"};
    return (e >= 0 && e < (int)(sizeof names / sizeof names[0])) ? names[e] : "?";
}
