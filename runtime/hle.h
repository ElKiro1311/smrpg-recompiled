// Registration of host implementations for guest symbols.
#pragma once
#include <stdlib.h>
// Environment lookups that run every frame / per call: looked up once per call site (the variables don't change
// while the game runs). ENV("LARECOMP_X") -> const char * or NULL.
#define ENV(name) ({ static const char *env_v_; static int env_i_; if (!env_i_) { env_v_ = getenv(name); env_i_ = 1; } env_v_; })

#include "rt.h"

typedef struct { const char *name; HostFn fn; } HleImplEntry;

// HLE_FUNC("mangled_symbol", c_function) binds a guest import to a host function.
#define HLE_CAT2(a, b) a##b
#define HLE_CAT(a, b) HLE_CAT2(a, b)
#ifdef __APPLE__
#define HLE_SECTION "__DATA,__hle_impls"
#elif defined(__linux__)
#define HLE_SECTION "hle_impls"  // ELF: the linker defines __start_ / __stop_ for C-identifier section names
#else
#define HLE_SECTION ".hle$m"  // between the .hle$a / .hle$z markers in runtime/dispatch.c
#endif
#define HLE_FUNC(sym, fn)                                                                   \
    static void fn(Cpu *c);                                                                 \
    __attribute__((used, section(HLE_SECTION))) static const HleImplEntry                   \
        HLE_CAT(hle_entry_, __LINE__) = {sym, fn};                                          \
    static void fn(Cpu *c)

// Per-boot host state. RT_ON_RESET(fn) { ... } runs when the game is torn down for an in-place reboot (switching
// seeds / vanilla, back to the start screen: runtime/main.c), after every guest thread has stopped and before
// guest memory is wiped: drop guest pointers, kernel handles, seed data and lazily-initialised state, so the next
// boot starts as from a fresh process. (Settings, the window, the GPU device and ENV() lookups stay.)
typedef void (*ResetFn)(void);
#ifdef __APPLE__
#define RESET_SECTION "__DATA,__rt_reset"
#elif defined(__linux__)
#define RESET_SECTION "resets"
#else
#define RESET_SECTION ".rst$m"  // between the .rst$a / .rst$z markers in runtime/main.c
#endif
#define RT_ON_RESET(fn)                                                                     \
    static void fn(void);                                                                   \
    __attribute__((used, section(RESET_SECTION))) static const ResetFn                      \
        HLE_CAT(reset_entry_, __LINE__) = fn;                                               \
    static void fn(void)

// (SMRPG, issue #28) Which menu the game is in now (runtime/hle/game_menu.c): read once per presented
// frame by rt_game_menu_poll (called from fill_state, runtime/hle/input.c), cached for rt_game_menu_current.
enum {
    GAME_MENU_NONE = 0, GAME_MENU_PAUSE, GAME_MENU_SHOP, GAME_MENU_SAVE, GAME_MENU_LOAD,
    GAME_MENU_DIALOG, GAME_MENU_TITLE, GAME_MENU_WORLD_MAP
};
void rt_game_menu_poll(void);
int rt_game_menu_current(void);
const char *rt_game_menu_name(int menu);

// (SMRPG, issue #28) "Confirm in the game's menus" (runtime/hle/menu_confirm.c): the controller's bottom and right
// buttons travel as these two bits until the game reads them, which is when it is decided what they mean.
#define MENU_CONFIRM_BOTTOM (1ull << 32)
#define MENU_CONFIRM_RIGHT (1ull << 33)
// Kept between reads: held, the two that were down at the last one; menu, those of them that mean the menus' A / B.
typedef struct { uint64_t held, menu; } MenuConfirm;
bool rt_menu_confirm_here(int option, int family, int menu);
uint64_t rt_menu_confirm_buttons(MenuConfirm *m, uint64_t down, uint64_t fresh, uint64_t bottom, uint64_t right,
                                 bool here);

#define RES_OK 0u
#define MAKE_RESULT(module, desc) ((uint32_t)(module) | ((uint32_t)(desc) << 9))
