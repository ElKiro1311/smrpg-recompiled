// Test of "Confirm in the game's menus" (runtime/hle/menu_confirm.c) without the game: the real input.c and the real
// menu_confirm.c, an SDL virtual gamepad with real SDL events (never a physical one), and around them the settings, the
// bindings, the presented frame and which menu the game is in. Each read is the game's (fill_state), so held buttons,
// short presses and the thread hand-over go the way they do in play. Then the real game_menu.c over faked game memory:
// how it tells the world map (the cases above fake its answer).
//
// usage: tools/test_menu_confirm.sh builds and runs it.
#include <SDL3/SDL.h>
static void input_reset(void);
static void input_load_user_mappings(void);
static bool input_user_blocked(const SDL_Event *e);
static int input_pad_family(void);
static void input_handle_event(const SDL_Event *e);
static void input_frame(uint64_t frame);
static uint64_t input_buttons_now(void);
#include "../runtime/game_addresses.h"
#include "../runtime/hle.h"
#include "../runtime/ipc.h"
#undef HLE_FUNC
#define HLE_FUNC(sym, fn) static void fn(Cpu *c)
#undef RT_ON_RESET
#define RT_ON_RESET(fn) static void fn(void)
#include "../runtime/hle/input.c"
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

// ---- what input.c needs from the rest of the runtime
Settings g_settings;
int16_t g_bind_pad[BIND_PAD_COUNT], g_bind_key[BIND_KEY_COUNT];
bool g_game_las;  // (SMRPG: false, so none of Link's Awakening's below is ever called)
uint64_t g_watch_lo, g_watch_hi, g_stick_freeze_until;
int32_t g_stick_lx, g_stick_ly;
static uint64_t frame_now = 100;
static int game_menu = GAME_MENU_NONE;
static bool overlay;  // the program's own menu is up
uint64_t renderer_present_count(void) { return frame_now; }
int rt_game_menu_current(void) { return game_menu; }
void rt_game_menu_poll(void) {}
bool menu_input_captured(void) { return overlay; }
bool menu_is_open(void) { return overlay; }
bool mirror_input(void) { return false; }
int bind_label_family(void) { return 1; }  // (no pad connected: not asked for by the cases)
int game_in_play(void) { return 0; }
int cheats_link_health(int *max) { *max = 0; return 0; }
void warp_game_tick(Cpu *c) { (void)c; }
void give_item_tick(Cpu *c, uint64_t f) { (void)c, (void)f; }
void qol_tick(void) {}
void chamber_game_tick(Cpu *c, uint64_t f) { (void)c, (void)f; }
void digs_game_tick(Cpu *c, uint64_t f) { (void)c, (void)f; }
void pot_bush_game_tick(Cpu *c, uint64_t f) { (void)c, (void)f; }
void shell_spots_tick(Cpu *c, uint64_t f) { (void)c, (void)f; }
void run_timer_tick(void) {}
void pets_game_tick(Cpu *c) { (void)c; }
uint64_t pets_menu_input(uint64_t b, int32_t st[4]) { (void)st; return b; }
uint64_t tracker_map_input(uint64_t b, int32_t st[4]) { (void)st; return b; }
void input_note_rstick(int32_t ry) { (void)ry; }

// ---- the cases
enum { A = 1 << BTN_A, B = 1 << BTN_B, X = 1 << BTN_X, Y = 1 << BTN_Y, ZL = 1 << BTN_ZL };
enum { SOUTH = SDL_GAMEPAD_BUTTON_SOUTH, EAST = SDL_GAMEPAD_BUTTON_EAST, WEST = SDL_GAMEPAD_BUTTON_WEST,
       LT = PADB_LTRIGGER };

static int checks, failures;
static void check(uint64_t got, uint64_t want, const char *what) {
    checks++;
    if (got == want) return;
    failures++;
    fprintf(stderr, "FAIL %s: got %#llx, want %#llx\n", what, (unsigned long long)got, (unsigned long long)want);
}

static SDL_JoystickID pad_id;
static void pump(void) {  // the event loop: every event to input.c, as ui_run does
    SDL_UpdateJoysticks();
    SDL_Event e;
    while (SDL_PollEvent(&e)) input_handle_event(&e);
}
static SDL_JoystickID attach(uint16_t vendor, uint16_t product) {
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD, d.naxes = 6, d.nbuttons = 15, d.axis_mask = 0x3f, d.button_mask = 0x7fff;
    d.vendor_id = vendor, d.product_id = product;
    d.name = "virtual";
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
    SDL_Joystick *j = id ? SDL_OpenJoystick(id) : NULL;
    if (!j) { fprintf(stderr, "no virtual pad: %s\n", SDL_GetError()); exit(2); }
    // (a new pad's trigger axes read half way: at rest)
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);
    return id;
}
static void set(int host, bool down) {  // a button or the left trigger goes down / up, as a player's
    SDL_Joystick *j = SDL_GetJoystickFromID(pad_id);
    if (host == LT) SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, down ? 32767 : -32768);
    else SDL_SetJoystickVirtualButton(j, host, down);
    pump();
}
static void press(int host) { set(host, true); }
static void release(int host) { set(host, false); }
static void tap_it(int host) { press(host), release(host); }  // shorter than the game's polls

static uint64_t game_read(void) {  // one GetNpadState of the game
    static uint64_t state[5];
    static uint32_t id;
    static Cpu cpu;
    cpu.x[0] = (uint64_t)(uintptr_t)state, cpu.x[1] = (uint64_t)(uintptr_t)&id;
    fill_state(&cpu);
    return state[1];
}
static uint64_t next_frame(void) { frame_now++; return game_read(); }

// the player's bindings: A, B, X, Y and ZL where each case puts them (-1: nowhere)
static void bindings(int a, int b, int x, int y, int zl) {
    for (int i = 0; i < BIND_PAD_COUNT; i++) g_bind_pad[i] = -1;
    g_bind_pad[BIND_A] = a, g_bind_pad[BIND_B] = b, g_bind_pad[BIND_X] = x, g_bind_pad[BIND_Y] = y,
    g_bind_pad[BIND_ZL] = zl;
    recompute_pad();
}
static void defaults(void) { bindings(EAST, SOUTH, SDL_GAMEPAD_BUTTON_NORTH, WEST, LT); }
static void option(int on, int prompts) {
    g_settings.game_menu_confirm = on ? MENU_CONFIRM_CONTROLLER : MENU_CONFIRM_GAME;
    g_settings.prompts = prompts;  // (PROMPTS_AUTO: the connected pad's family)
    recompute_pad();
}
static void xbox_on(void) { option(1, PROMPTS_AUTO), defaults(), game_menu = GAME_MENU_NONE; }
// nothing held, and the game has seen it
static void rest(const char *what) { check(next_frame(), 0, what); }

static const char *const names[] = {"none", "pause", "shop", "save", "load", "dialog", "title", "worldmap"};
static bool in_menu(int m) { return m >= GAME_MENU_PAUSE && m <= GAME_MENU_WORLD_MAP; }

// Option off, a Nintendo pad, or no menu: exactly what the bindings say, held and as a short press
static void as_before(const char *who, int on, int prompts, bool menus_too) {
    static const int hosts[] = {SOUTH, EAST, WEST, LT};
    static const int sets[][5] = {
        {EAST, SOUTH, SDL_GAMEPAD_BUTTON_NORTH, WEST, LT},  // the defaults
        {SOUTH, EAST, SDL_GAMEPAD_BUTTON_NORTH, WEST, LT},  // A and B swapped
        {LT, SOUTH, EAST, WEST, -1},                        // A on a trigger, X on the right button
        {WEST, -1, -1, -1, SOUTH},                          // ZL on the bottom one, nothing on the right
    };
    option(on, prompts);
    for (int s = 0; s < 4; s++) {
        bindings(sets[s][0], sets[s][1], sets[s][2], sets[s][3], sets[s][4]);
        for (int m = 0; m <= GAME_MENU_WORLD_MAP; m++) {
            if (!menus_too && in_menu(m)) continue;
            game_menu = m;
            for (int mask = 1; mask < 16; mask++) {
                uint64_t want = 0;
                char what[96];
                for (int k = 0; k < 4; k++)
                    if (mask >> k & 1) want |= pad_bits(hosts[k]);
                snprintf(what, sizeof what, "%s: bindings %d, %s, buttons %#x", who, s, names[m], mask);
                for (int k = 0; k < 4; k++)
                    if (mask >> k & 1) press(hosts[k]);
                check(next_frame(), want, what);
                for (int k = 0; k < 4; k++)
                    if (mask >> k & 1) release(hosts[k]);
                rest(what);
                for (int k = 0; k < 4; k++)
                    if (mask >> k & 1) tap_it(hosts[k]);
                check(next_frame(), want, what);
                rest(what);
            }
        }
    }
}

static void decision_cases(void) {  // menu_confirm.c alone
    for (int on = 0; on < 2; on++)
        for (int fam = 0; fam < 3; fam++)
            for (int m = 0; m <= GAME_MENU_WORLD_MAP; m++) {
                char what[64];
                snprintf(what, sizeof what, "here(option %d, family %d, %s)", on, fam, names[m]);
                check(rt_menu_confirm_here(on, fam, m), on && fam && in_menu(m), what);
            }
    MenuConfirm s = {0};
    const uint64_t S = MENU_CONFIRM_BOTTOM, E = MENU_CONFIRM_RIGHT;
    check(rt_menu_confirm_buttons(&s, S | X, 0, B, A, true), A | X, "pure: bottom in a menu");
    check(rt_menu_confirm_buttons(&s, S, 0, B, A, false), A, "pure: kept when the menu closes");
    check(rt_menu_confirm_buttons(&s, S | E, 0, B, A, false), A, "pure: the right one joins outside (A bound)");
    check(rt_menu_confirm_buttons(&s, E, 0, B, A, true), A, "pure: the right one keeps its own meaning");
    check(rt_menu_confirm_buttons(&s, E, E, B, A, true), B, "pure: pressed again: decided again");
    check(rt_menu_confirm_buttons(&s, 0, 0, B, A, true), 0, "pure: all up");
    check(rt_menu_confirm_buttons(&s, E | S, 0, B, A, true), A | B, "pure: both in a menu");
}

static void menu_cases(void) {
    xbox_on();
    for (int m = 0; m <= GAME_MENU_WORLD_MAP; m++) {
        char what[64];
        game_menu = m;
        snprintf(what, sizeof what, "bottom, %s", names[m]);
        press(SOUTH);
        check(next_frame(), in_menu(m) ? A : B, what);
        check(game_read(), in_menu(m) ? A : B, what);  // (the game reads several times a frame)
        release(SOUTH);
        rest(what);
        snprintf(what, sizeof what, "right, %s", names[m]);
        press(EAST);
        check(next_frame(), in_menu(m) ? B : A, what);
        release(EAST);
        rest(what);
    }

    // pressed on the field, the menu opens: the meaning stays until the button is up
    xbox_on();
    press(EAST);
    check(next_frame(), A, "right pressed on the field");
    game_menu = GAME_MENU_DIALOG;
    check(next_frame(), A, "... a choice appears: still A");
    check(next_frame(), A, "... and still");
    release(EAST);
    rest("... up");
    press(EAST);
    check(next_frame(), B, "pressed again in the choice: B");
    release(EAST);
    rest("... up");

    // pressed in a menu, the menu closes (leaving a shop with the right button)
    xbox_on();
    game_menu = GAME_MENU_SHOP;
    press(EAST);
    check(next_frame(), B, "right pressed in the shop");
    game_menu = GAME_MENU_NONE;
    check(next_frame(), B, "... the shop closes: still B, no talking again");
    check(next_frame(), B, "... and still");
    release(EAST);
    rest("... up");
    press(EAST);
    check(next_frame(), A, "pressed again on the field: A");
    release(EAST);
    rest("... up");

    // both at once, each with its own meaning (X and Y on them, to tell the meanings apart)
    xbox_on();
    bindings(LT, -1, SOUTH, EAST, -1);  // X at the bottom, Y on the right
    press(SOUTH);
    check(next_frame(), X, "bottom on the field: X");
    game_menu = GAME_MENU_PAUSE;
    press(EAST);
    check(next_frame(), X | B, "the pause opens, right pressed: X and B");
    game_menu = GAME_MENU_NONE;
    release(SOUTH);
    check(next_frame(), B, "bottom up: the right one still B");
    press(SOUTH);
    check(next_frame(), X | B, "bottom again on the field: X");
    release(SOUTH), release(EAST);
    rest("both up");
    game_menu = GAME_MENU_PAUSE;
    press(SOUTH), press(EAST);
    check(next_frame(), A | B, "both in the pause");
    release(SOUTH), release(EAST);
    rest("both up");

    // a release and a press between two reads is a new press: decided again
    xbox_on();
    press(EAST);
    check(next_frame(), A, "right on the field");
    game_menu = GAME_MENU_SHOP;
    release(EAST), press(EAST);
    check(next_frame(), B, "up and down again before the next read: the shop's");
    release(EAST);
    rest("up");
}

// the world map counts as a menu; going into a place and coming out of one with a button down
static void world_map_cases(void) {
    xbox_on();
    game_menu = GAME_MENU_WORLD_MAP;
    press(SOUTH);
    check(next_frame(), A, "bottom on the world map: into the place");
    game_menu = GAME_MENU_NONE;
    check(next_frame(), A, "... the field appears: still A, no jump");
    check(next_frame(), A, "... and still");
    release(SOUTH);
    rest("... up");
    press(SOUTH);
    check(next_frame(), B, "pressed again on the field: B");
    game_menu = GAME_MENU_WORLD_MAP;
    check(next_frame(), B, "... out to the world map with it down: still B, nothing entered");
    check(next_frame(), B, "... and still");
    release(SOUTH);
    rest("... up");
    press(SOUTH);
    check(next_frame(), A, "pressed again on the world map: A");
    release(SOUTH);
    rest("... up");

    press(EAST);
    check(next_frame(), B, "right on the world map: the game's B");
    game_menu = GAME_MENU_NONE;
    check(next_frame(), B, "... the field appears: still B, no talking");
    release(EAST);
    rest("... up");
    press(EAST);
    check(next_frame(), A, "right pressed on the field: A");
    game_menu = GAME_MENU_WORLD_MAP;
    check(next_frame(), A, "... out to the world map with it down: the same A, no new press");
    release(EAST);
    rest("... up");

    tap_it(SOUTH);
    check(next_frame(), A, "short press, bottom, world map");
    rest("... one frame only");
}

static void short_cases(void) {
    xbox_on();
    tap_it(SOUTH);
    check(next_frame(), B, "short press, bottom, field");
    rest("... one frame only");
    tap_it(EAST);
    check(next_frame(), A, "short press, right, field");
    rest("... one frame only");
    game_menu = GAME_MENU_PAUSE;
    tap_it(SOUTH);
    check(next_frame(), A, "short press, bottom, menu");
    game_menu = GAME_MENU_NONE;
    check(game_read(), A, "... the menu closes within its frame: still A");
    rest("... one frame only");
    game_menu = GAME_MENU_PAUSE;
    tap_it(EAST);
    check(next_frame(), B, "short press, right, menu");
    rest("... one frame only");
    tap_it(SOUTH), tap_it(EAST);
    check(next_frame(), A | B, "short presses, both, menu");
    rest("... one frame only");

    // where it is when the game first reads it counts, not where it was when the finger went down
    game_menu = GAME_MENU_NONE;
    press(EAST);
    game_menu = GAME_MENU_LOAD;
    release(EAST);
    check(next_frame(), B, "short press read in a menu");
    rest("up");

    // a short press after a held one the game saw: a new press
    game_menu = GAME_MENU_NONE;
    press(EAST);
    check(next_frame(), A, "held on the field");
    release(EAST);
    game_menu = GAME_MENU_SAVE;
    tap_it(EAST);
    check(next_frame(), B, "pressed again briefly, in the save menu");
    rest("up");

    // the trigger's short press in a menu stays what it is bound to
    xbox_on();
    game_menu = GAME_MENU_PAUSE;
    tap_it(LT);
    check(next_frame(), ZL, "short press of a trigger, menu");
    rest("up");
}

static void bindings_cases(void) {
    xbox_on();
    bindings(SOUTH, EAST, -1, -1, -1);  // the player put A at the bottom already
    game_menu = GAME_MENU_PAUSE;
    press(SOUTH);
    check(next_frame(), A, "A at the bottom: the bottom one is still A in menus");
    release(SOUTH);
    press(EAST);
    check(next_frame(), B, "... and the right one B");
    release(EAST);
    rest("up");
    bindings(SOUTH, WEST, EAST, -1, -1);  // A at the bottom, B on the left, X on the right
    press(EAST);
    check(next_frame(), B, "right in a menu: B, not what it is bound to");
    release(EAST);
    press(WEST);
    check(next_frame(), B, "B's own button keeps working in menus");
    release(WEST);
    rest("up");

    bindings(LT, SOUTH, EAST, WEST, -1);  // A on a trigger
    press(LT);
    check(next_frame(), A, "A on a trigger, in a menu");
    release(LT);
    press(SOUTH);
    check(next_frame(), A, "... the bottom one confirms too");
    release(SOUTH);
    press(EAST);
    check(next_frame(), B, "... the right one goes back");
    release(EAST);
    game_menu = GAME_MENU_NONE;
    press(EAST);
    check(next_frame(), X, "... and on the field it is X again");
    release(EAST);
    rest("up");
}

static void other_cases(void) {
    // the keyboard and the test scripts' buttons are never changed
    xbox_on();
    game_menu = GAME_MENU_PAUSE;
    for (int i = 0; i < BIND_KEY_COUNT; i++) g_bind_key[i] = 0;
    g_bind_key[BIND_A] = SDL_SCANCODE_K, g_bind_key[BIND_B] = SDL_SCANCODE_J;
    SDL_Event e = {0};
    e.type = SDL_EVENT_KEY_DOWN, e.key.scancode = SDL_SCANCODE_K, e.key.down = true;
    input_handle_event(&e);
    check(next_frame(), A, "keyboard A in a menu");
    e.type = SDL_EVENT_KEY_UP, e.key.down = false;
    input_handle_event(&e);
    rest("key up");
    script_buttons = B;
    check(next_frame(), B, "script's B in a menu");
    script_buttons = 0;
    rest("script done");

    // the program's own menu: the game gets nothing, and reads a button still down afterwards as a new one
    press(EAST);
    check(next_frame(), B, "right in the pause");
    overlay = true;
    check(next_frame(), 0, "the program's menu: nothing for the game");
    overlay = false;
    game_menu = GAME_MENU_NONE;
    check(next_frame(), A, "... closed, still down: read anew");
    release(EAST);
    rest("up");

    // LARECOMP_HOST_INPUT's buttons (no events): the same way
    game_menu = GAME_MENU_SHOP;
    test_pad = 1u << SOUTH;
    recompute_pad();
    check(next_frame(), A, "host test pad: bottom in the shop");
    test_pad = 0;
    recompute_pad();
    rest("up");

    // a reboot forgets what a held button meant
    game_menu = GAME_MENU_PAUSE;
    press(EAST);
    check(next_frame(), B, "right in the pause");
    input_reboot_reset();
    game_menu = GAME_MENU_NONE;
    check(next_frame(), A, "after a reboot: decided again");
    release(EAST);
    rest("up");
}

// ---- the real game_menu.c (tools/test_menu_confirm.sh compiles it with these names): which menu it reads from the
// game's memory. Faked here: the pages at the addresses it looks at, the objects behind them, the game's version and
// whether a minigame is running.
void real_menu_poll(void);
int real_menu_current(void);
static bool minigame_running;
bool rt_minigame_running(void) { return minigame_running; }
const GameVersion *game_version(void) {
    static const GameVersion v = {.key = "v1_0_0"};
    return &v;
}

#define FAKE_BASE 0x7003a00000ull
static void put64(uint64_t at, uint64_t v) { *(uint64_t *)(uintptr_t)at = v; }
static void put32(uint64_t at, uint32_t v) { *(uint32_t *)(uintptr_t)at = v; }
static void put8(uint64_t at, uint8_t v) { *(uint8_t *)(uintptr_t)at = v; }
static void put_name(uint64_t at, const char *s) { memcpy((void *)(uintptr_t)at, s, strlen(s) + 1); }
// (a class reached through its metadata slot: slot -> variable -> Il2CppClass, statics at +0xb8)
static uint64_t fake_class(uint64_t slot, uint64_t at) {
    put64(slot, at), put64(at, at + 0x100), put64(at + 0x100 + 0xb8, at + 0x300);
    return at + 0x300;  // (the statics)
}
static int read_menu(void) {
    frame_now++;
    real_menu_poll();
    return real_menu_current();
}

static void world_map_read_cases(void) {
    void *want = (void *)(uintptr_t)FAKE_BASE;
#ifdef _WIN32
    void *mem = VirtualAlloc(want, 0x100000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void *mem = mmap(want, 0x100000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
#endif
    if (mem != want) {
        fprintf(stderr, "FAIL no memory at %#llx for the fake game\n", (unsigned long long)FAKE_BASE);
        failures++;
        return;
    }
    const uint64_t menu_slot = 0x7003a57e78ull, title_slot = 0x7003a69590ull, battle_slot = 0x7003a57e48ull,
                   mw_slot = 0x7003a595d0ull, mini_slot = 0x7003a648a8ull, heap = FAKE_BASE + 0x80000;
    const uint64_t menu = heap + 0x8000, mini = heap + 0x9000, klass = heap + 0xa000, name = heap + 0xb001,
                   mw = heap + 0xc000, panel = heap + 0xd000;

    check(read_menu(), GAME_MENU_NONE, "read: nothing there yet");
    minigame_running = true;
    check(read_menu(), GAME_MENU_NONE, "read: a minigame, its class not set up");
    put64(mini_slot, heap), put64(heap, 0x20000123ull);  // (the variable still holds a metadata token)
    check(read_menu(), GAME_MENU_NONE, "read: ... a token in the variable");

    uint64_t battle_st = fake_class(battle_slot, heap + 0x1000), menu_st = fake_class(menu_slot, heap + 0x2000),
             title_st = fake_class(title_slot, heap + 0x3000), mini_st = fake_class(mini_slot, heap + 0x4000);
    check(read_menu(), GAME_MENU_NONE, "read: no minigame instance");
    put64(mini_st, mini), put64(mini, klass), put64(klass + 0x10, name);  // (the name: not aligned)
    put_name(name, "MiniGameMap");
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: the world map's minigame");
    minigame_running = false;
    check(read_menu(), GAME_MENU_NONE, "read: ... left there, not updated");
    minigame_running = true;
    static const char *const others[] = {"MiniGameQuiz", "WorldMapScene", "MiniGameMapX", "MiniGame", ""};
    for (size_t i = 0; i < sizeof others / sizeof *others; i++) {
        put_name(name, others[i]);
        check(read_menu(), GAME_MENU_NONE, "read: another class");
    }
    put_name(name, "MiniGameMap");
    put64(klass + 0x10, 0);
    check(read_menu(), GAME_MENU_NONE, "read: no class name");
    put64(klass + 0x10, name);

    put64(menu_st, menu), put64(menu + 0x10, 1);  // Menu._instance, alive
    static const int pages[][2] = {{0, GAME_MENU_PAUSE}, {12, GAME_MENU_SHOP}, {10, GAME_MENU_SAVE},
                                   {11, GAME_MENU_LOAD}, {4, GAME_MENU_WORLD_MAP}, {24, GAME_MENU_NONE},
                                   {25, GAME_MENU_WORLD_MAP}};  // (NONE: the map under it again)
    for (size_t i = 0; i < sizeof pages / sizeof *pages; i++) {
        put32(menu + 0x68, pages[i][0]);
        check(read_menu(), pages[i][1], "read: a menu over the world map");
    }
    put8(battle_st + 8, 1);
    check(read_menu(), GAME_MENU_NONE, "read: a battle");
    put8(battle_st + 8, 0);

    // SingletonMonoBehaviour<MessageWindow>: slot -> MethodInfo, +0x20 class, +0xc0 data, +0x10 class, its statics
    const uint64_t a = heap + 0x5000;
    put64(mw_slot, a), put64(a, a + 0x100), put64(a + 0x100 + 0x20, a + 0x200), put64(a + 0x200 + 0xc0, a + 0x300),
        put64(a + 0x300 + 0x10, a + 0x400), put64(a + 0x400 + 0xb8, a + 0x500), put64(a + 0x500, mw);
    put64(mw + 0x10, 1), put64(mw + 0x18, panel), put64(panel + 0x10, 1), put8(panel + 0x179, 1);
    check(read_menu(), GAME_MENU_DIALOG, "read: a choice over the world map");
    put8(panel + 0x179, 0);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: ... answered");

    // no choice, waiting for a press (issue #28): _pausing (+0x170) at the end of a line,
    // _pausingInText (+0x172) at a pause inside the text; while the text is still being
    // written both are 0 (checked in the 1.0.0 and 1.0.1 binaries: feeder clears _pausing
    // at the start, lineFeeder sets it only to wait, Update/Unpause clear it on confirm)
    put8(panel + 0x170, 1);
    check(read_menu(), GAME_MENU_DIALOG, "read: a text box waiting for a press");
    put8(panel + 0x170, 0);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: ... the press was given");
    put8(panel + 0x172, 1);
    check(read_menu(), GAME_MENU_DIALOG, "read: a pause inside the text, also waiting");
    put8(panel + 0x172, 0);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: text still being written: no menu");

    // MessageWindow setForceCloseFrame -> MessagePanel.Update -> Hide() -> SetActive(false)
    // (used by the matching minigame) hides MessagePanel's GameObject without clearing _pausing (+0x170):
    // a hidden panel must count as no menu even when _pausing / _pausingInText / _selecting stay 1.
    const uint64_t comp = heap + 0xe000, go = heap + 0xf000;
    put64(panel + 0x10, comp), put64(comp + 0x30, 0);
    put8(panel + 0x170, 1);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: panel component without GameObject: no menu");
    put64(comp + 0x30, go), put8(go + 0x56, 0), put8(go + 0x57, 0);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: hidden panel with stale _pausing=1: no menu");
    put8(panel + 0x170, 0), put8(panel + 0x172, 1);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: hidden panel with stale _pausingInText=1: no menu");
    put8(panel + 0x172, 0), put8(panel + 0x179, 1);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: hidden panel with stale _selecting=1: no menu");
    put8(panel + 0x179, 0), put8(panel + 0x170, 1);
    put8(go + 0x56, 0), put8(go + 0x57, 0xff);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: hidden panel (dirty cache) with stale _pausing=1: no menu");
    put8(go + 0x56, 1), put8(go + 0x57, 0);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: parent-hidden panel with stale _pausing=1: no menu");
    put8(go + 0x57, 1);
    check(read_menu(), GAME_MENU_DIALOG, "read: active panel waiting for a press");
    put8(go + 0x57, 0xff);
    check(read_menu(), GAME_MENU_DIALOG, "read: active panel (dirty cache) waiting for a press");
    put8(panel + 0x170, 0);
    check(read_menu(), GAME_MENU_WORLD_MAP, "read: active panel still writing text: no menu");
    put64(panel + 0x10, 1);

    put8(title_st, 1);
    check(read_menu(), GAME_MENU_TITLE, "read: the title, with an instance left over");
    put8(title_st, 0);
    put64(mini_st, 0);  // (the script's end: into a place)
    check(read_menu(), GAME_MENU_NONE, "read: the field");
}

int main(void) {
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    const char *off[] = {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_JOYSTICK_IOKIT, SDL_HINT_JOYSTICK_MFI, SDL_HINT_JOYSTICK_RAWINPUT,
                         SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_GAMEINPUT, SDL_HINT_JOYSTICK_DIRECTINPUT,
                         SDL_HINT_XINPUT_ENABLED};
    for (size_t i = 0; i < sizeof off / sizeof *off; i++) SDL_SetHint(off[i], "0");  // (physical controllers: left alone)
    if (!SDL_Init(SDL_INIT_GAMEPAD)) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 2; }
    defaults();
    pad_id = attach(0x045e, 0x028e);  // an Xbox 360 pad
    SDL_Event none = {0};
    input_handle_event(&none);  // (the first event: connected pads opened)
    pump();
    check(input_active_pad(), pad_id, "the virtual pad is the game's");
    check(input_menu_family(pad_id), 1, "it is an Xbox pad");

    decision_cases();
    as_before("option off", 0, PROMPTS_AUTO, true);
    as_before("option off, Nintendo icons", 0, PROMPTS_NINTENDO, true);
    as_before("option on, Nintendo icons", 1, PROMPTS_NINTENDO, true);
    as_before("option on, outside menus", 1, PROMPTS_AUTO, false);
    menu_cases();
    world_map_cases();
    short_cases();
    bindings_cases();
    other_cases();

    // a Nintendo pad (Switch Pro), Auto: it confirms on the right already, nothing changes
    if (!SDL_DetachVirtualJoystick(pad_id)) return 2;
    pump();
    pad_id = attach(0x057e, 0x2009);
    pump();
    check(input_active_pad(), pad_id, "the Nintendo pad is the game's");
    check(input_menu_family(pad_id), 0, "it is a Nintendo pad");
    as_before("option on, Nintendo pad", 1, PROMPTS_AUTO, true);
    world_map_read_cases();

    SDL_Quit();
    fprintf(stderr, "%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
