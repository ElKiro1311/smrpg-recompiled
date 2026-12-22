// (SMRPG) Cheats (the Cheats tab, runtime/ui/cheats_smrpg.mm; settings g_settings.cheat_*, all off by default).
//
// Difficulty (enemy HP, attack and magic attack, 100% by default): see rt_difficulty_enemy.
//
// The game's code only carries tiny hooks (tools/patches.py, "cheats"): each one calls a function here, which decides
// and changes the registers / memory of the call, so tuning a cheat later means changing this file, not the game code
// built on the player's PC. A function that returns 1 has handled the call: the hook returns to the caller at once
// (the result, if any, is in x0); 0: the game's own code runs as it is. Every cheat that changes a value logs one
// line per event, never one per frame ("[cheat] ...").
//
// Battle rewards: BattleMenuManager.startResultMenu(exp, coin, item, chance, frog_coin, ...) is the one place a won
// battle's rewards pass through (what the result screen shows and what execResult then grants); only ResultFlow (a
// win) and EscapeFlow (zeros) call it. The products are capped so that the game's own 32-bit adds (EXP, the purse
// before its 9999, the Frog Coins before their 999) can't wrap around. Star EXP goes the other way:
// GlobalWork.add_exp_to_all_player_in_star(value) adds to _star_exp (+0x118) per enemy beaten with an invincibility
// Star, and end_field_star() grants the total when the Star ends (never scale that one too: it would double-count).
// Action commands: BattleActionCommand.is_force_sweetspot_by_hitori_renkei is the game's own "forced perfect" switch
// (every command type reads it; the game's own forced misses still win).
// No touch battles: see rt_cheat_touch_blocked.
// Yoshi race: see rt_cheat_yoshi_note / rt_cheat_yoshi_act.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <stdatomic.h>

#include "../hle.h"
#include "../peek.h"
#include "../settings.h"
#include "../cpu.h"
#include "../difficulty.h"

extern uint64_t renderer_present_count(void);  // (runtime/nvn: the frame being presented)

// One log line per run of calls: after 90 frames without any, the next call logs again.
static void note(uint64_t *last, const char *what) {
    uint64_t now = renderer_present_count();
    if (!*last || now - *last > 90) LOG("[cheat] %s\n", what);
    *last = now;
}

// startResultMenu's arguments (x1 exp, x2 coin, x5 frog_coin) times the settings' multipliers
static void scale_arg(Cpu *c, int reg, int mult, int64_t cap, const char *what) {
    int32_t v = (int32_t)c->x[reg];
    if (mult <= 1 || v <= 0) return;
    int64_t n = (int64_t)v * mult;
    if (n > cap) n = cap;
    if (n == v) return;
    c->x[reg] = (uint32_t)n;
    LOG("[cheat] %s x%d: %d -> %d\n", what, mult, v, (int)n);
}

int rt_cheat_battle_rewards(Cpu *c) {
    scale_arg(c, 1, g_settings.cheat_battle_exp, 99999, "battle EXP");
    scale_arg(c, 2, g_settings.cheat_battle_coins, 99999, "battle coins");
    scale_arg(c, 5, g_settings.cheat_battle_frog, 9999, "battle Frog Coins");
    return 0;  // (the game's own code goes on with the new arguments)
}

// GlobalWork.add_exp_to_all_player_in_star(value): the same Battle EXP multiplier on Star EXP (x1 here, the argument).
int rt_cheat_star_exp(Cpu *c) {
    scale_arg(c, 1, g_settings.cheat_battle_exp, 99999, "Star EXP");
    return 0;  // (the game's own code adds the scaled value to _star_exp)
}

// BattleManager.can_disp_action_guide(): true while the setting is on
int rt_cheat_action_guide(Cpu *c) {
    if (!g_settings.cheat_action_guide) return 0;
    static uint64_t last;
    note(&last, "timing indicator always shown");
    c->x[0] = 1;
    return 1;
}

// BattleActionCommand.is_force_sweetspot_by_hitori_renkei(): the game's forced perfect
int rt_cheat_force_perfect(Cpu *c) {
    if (!g_settings.cheat_action_perfect) return 0;
    static uint64_t last;
    note(&last, "action commands: always perfect");
    c->x[0] = 1;
    return 1;
}

// GlobalWork.register_action_command_result(chara, skill, success): the save's action-command statistics (a counter at
// +0x19c, then ActionCommandStatistics.Manager.resister, which counts the successes that switch the game's own timing
// guide off for a skill, and saves them). A forced perfect is not the player's: while that cheat is on, nothing is
// registered. (void; nothing else hangs on it.)
int rt_cheat_skip_stats(Cpu *c) {
    (void)c;
    return g_settings.cheat_action_perfect;
}

// BattleAnim.is_very_just_hit(): false, so the perfect hit's spread to the other enemies never runs
int rt_cheat_one_target(Cpu *c) {
    if (!g_settings.cheat_one_target) return 0;
    static uint64_t last;
    note(&last, "perfect hits: only the target");
    c->x[0] = 0;
    return 1;
}

// FieldCharacter.UpdatePlayerDirectionMove has six callers (walking, the bonus coins, collision off, the bed, the tree jump,
// the ride); only FieldCharacter.UpdatePlayerMove's call is the player walking and running. rt_cheat_speed_enter is
// called at the function's entry with whether its caller was that one (the return address in x30 there: it may be
// clobbered by the time the speed is used), and rt_cheat_field_speed at the multiplication (s11, the speed before it
// is turned into the velocity) applies the x1.5 only then.
static int speed_walk;
void rt_cheat_speed_enter(int walk) { speed_walk = walk; }

float rt_cheat_field_speed(float s) {
    static int was = -1;
    int on = g_settings.cheat_field_speed;
    if (on != was) {
        was = on;
        if (on) LOG("[cheat] field speed x1.5 (walking and running)\n");
    }
    return on && speed_walk ? s * 1.5f : s;
}

// FieldSystem.StartBattle(GameObject): the touch of an enemy on the field. The game names the enemy's object after its
// encounter and starts it with StartBattle(int encounterId) at the end of the function. The hooks sit at the store of
// the touched object (rt_cheat_touch_note, which keeps what the slot held) and at that last jump (rt_cheat_touch_blocked,
// with the encounter id). Encounter ids from 2000 on are the ones the game never lets FieldSystem.IsDisableEncounter
// stop (StartBattle(int, int) compares with 1999): the story and boss fights; those always start. The game's own
// "ordinary battle" test (BattleManager.enhanced_normal_monster) takes ids 23..2000, so ids below 23 start as well. In
// between (ordinary enemies) the battle is skipped: the slot gets its old value back and the function returns, as when the game has
// encounters switched off.
static uint64_t touch_slot, touch_prev;
RT_ON_RESET(cheats_reset) { touch_slot = touch_prev = 0; }  // (guest memory is wiped)

void rt_cheat_touch_note(uint64_t slot) {
    touch_slot = slot;
    touch_prev = LD64(slot);
}

// Is this touch one the setting may skip (an ordinary encounter id)? Asked first so the guest call below is only made then.
int rt_cheat_touch_wants(int id) { return g_settings.cheat_no_touch && id >= 23 && id < 2000; }

// The jump into StartBattle(int): 1 = skip the battle. can_escape (tools/game_overrides.c ov_touch_can_escape, the
// game's own EncounterData._can_escape): 1 yes, 0 no, -1 no such row. A fight is NEVER skipped when the game forces
// it: the encounter cannot be escaped (88 of the ids 23..1999 are like that, e.g. the Terrapins of the Mushroom
// Castle), or FieldSystem.IsForceEncounter (statics +0x7a) or IsPlayerLocked (+0x8) is set (the game's own StartBattle
// only gets here with the player locked when IsForceEncounter is set: a script's battle). The statics are the touched
// slot minus 0xa8 (FieldSystem.StartBattle(GameObject) stores the object at statics +0xa8).
int rt_cheat_touch_blocked(int id, int can_escape) {
    if (!rt_cheat_touch_wants(id)) return 0;
    const char *why = NULL;
    if (can_escape <= 0) why = can_escape < 0 ? "no encounter row" : "it cannot be escaped";
    else if (!touch_slot) why = "the touch was not noted";
    else if (LD8(touch_slot - 0xa8 + 0x7a)) why = "a forced encounter";
    else if (LD8(touch_slot - 0xa8 + 0x8)) why = "the player is locked";
    static uint64_t last_skip, last_pass;  // Mario keeps touching the enemy: a line every frame. One per id, and again after a pause
    static int last_id = -1;
    if (id != last_id) last_skip = last_pass = 0;
    last_id = id;
    char msg[96];
    if (why) {
        snprintf(msg, sizeof msg, "no touch battles: encounter %d starts (%s)", id, why);
        note(&last_pass, msg);
        return 0;
    }
    if (touch_slot) ST64(touch_slot, touch_prev);
    snprintf(msg, sizeof msg, "no touch battles: encounter %d skipped", id);
    note(&last_skip, msg);
    return 1;
}

// FieldSystem.SetRingAccessoryType: the ring's level (0 none, 1, 2) about to be stored; hidden_boxes: this map's count.
// On, with hidden chests on the map: the full effect (2).
int rt_cheat_signal_ring(int level, int hidden_boxes) {
    if (!g_settings.cheat_signal_ring || hidden_boxes < 1 || level >= 2) return level;
    LOG("[cheat] Signal Ring: level %d -> 2 (%d hidden boxes)\n", level, hidden_boxes);
    return 2;
}

// CommandPush.is_button_down (0x7001ce8b40): the timed press of every PUSH action command: a normal attack's hit and
// each landing of Super Jump (set_up_push re-arms one per jump; not CommandRepeatHits). Its fields: _start_frame +0x10,
// the success window _succeed_start_frame +0x14 .. _succeed_end_frame +0x18, and inside it the perfect one,
// _sweetspot_start_frame +0x1c .. _sweetspot_end_frame +0x20 (is_sweetspot_frame: start <= frame <= end).
// On: count as pressed when the frame is in the perfect window, so the press is graded perfect and the chain continues
// with no button at all. Pressing on the success window's first frame (0.65.0 to 0.69.0) made a normal attack a good
// hit, not a perfect one: no sweetspot counted (BattleActionCommand.get_sweetspot_num), so the game's spread of a
// perfect hit to the other enemies (BattleAnimExcel.is_very_just_hit) never ran (issue #26). A command without a
// perfect window inside its success one: the success window, as before.
int rt_cheat_push_button(Cpu *c) {
    if (!g_settings.cheat_action_perfect) return 0;
    uint64_t obj = c->x[0];
    int frame = (int)(uint32_t)c->x[1];
    int start = (int)LD32(obj + 0x14), end = (int)LD32(obj + 0x18);
    int sweet_start = (int)LD32(obj + 0x1c), sweet_end = (int)LD32(obj + 0x20);
    if (sweet_start <= sweet_end && sweet_start >= start && sweet_end <= end) {
        start = sweet_start;
        end = sweet_end + 1;
    }
    if (frame >= start && frame < end) {
        static uint64_t last;
        note(&last, "timed press: forced perfect press");
        c->x[0] = 1;
        return 1;
    }
    return 0;
}

// BattleManager.enhanced_normal_monster: once per ordinary battle (encounter id 23..2000, the encounter can be escaped,
// an enemy not on the game's excluded list) the game rolls percent_judge(20) for one "enhanced" enemy, the elite with
// the orange name (HP x3, stronger, double EXP and coins, +1 Frog Coin: all the game's own). On: the roll is 100.
int rt_cheat_elite_percent(void) {
    if (!g_settings.cheat_elite) return 20;
    static uint64_t last;
    note(&last, "an elite in every battle: the 20% roll is 100%");
    return 100;
}

// BattleManager.<ResultFlow>d__67.MoveNext, first state: gw is GlobalWork's instance, about to have _is_lucky_chance
// (+0x9d) read to preload the egg game (the last state passes it to startResultMenu as "chance"); bm is the
// BattleManager (the iterator's <>4__this, x24 there). On, and an ordinary battle - the encounter can be escaped
// (GlobalWork._can_escape +0x9c) and BattleManager._encounter_id (+0x168) is 23..2000, the elite's own test - that allows
// bonuses (_cannot_get_bonus_flower +0x62 and _cannot_get_exp_and_coin +0x60 clear): the flag is set, as if a flower had
// been rolled. The Lucky flower animation during the battle (the per-kill path) is not shown.
void rt_cheat_lucky(uint64_t gw, uint64_t bm) {
    if (!g_settings.cheat_lucky || !gw || !bm || LD8(gw + 0x62) || LD8(gw + 0x60) || !LD8(gw + 0x9c)) return;
    int id = (int)LD32(bm + 0x168);
    if (id < 23 || id > 2000) return;
    if (!LD8(gw + 0x9d)) {
        ST8(gw + 0x9d, 1);
        LOG("[cheat] always Lucky: the egg game is on for this battle\n");
    }
}

// Difficulty: BattleCharacterParam.setup_params_enemy has just filled the enemy p from MonsterData (the elite's x3 and
// the game's own easy mode already in): its HP (+0x28, a BattlePointParam: _max +0x10, _current +0x18), _attack (+0x3c)
// and _magic_attack (+0x44) times the settings' percents (runtime/difficulty.h). The game reads those stats from
// there only, and both places that call it (an enemy's setup, and change_enemy when one turns into another) are hooked,
// each time on fresh values: nothing is scaled twice. _character_id is at +0x20.
// The percents are the battle's: taken while it is being set up (it is not going yet), and kept for an enemy that comes
// in or turns into another once it is going, so a change in the menu waits for the next battle.
void rt_difficulty_enemy(uint64_t p) {
    extern bool rt_battle_vsync_60(void);  // (hle/battle_rate.c: true while a battle lasts)
    static int hp_pct = 100, at_pct = 100, mg_pct = 100;
    if (!rt_battle_vsync_60())
        hp_pct = g_settings.cheat_enemy_hp, at_pct = g_settings.cheat_enemy_attack, mg_pct = g_settings.cheat_enemy_magic;
    if (!p || (hp_pct == 100 && at_pct == 100 && mg_pct == 100)) return;
    uint64_t bar = LD64(p + 0x28);
    if (!bar) return;
    int id = (int)LD32(p + 0x20);
    int hp = (int)LD32(bar + 0x10), cur = (int)LD32(bar + 0x18), at = (int)LD32(p + 0x3c), mg = (int)LD32(p + 0x44);
    int hp2 = diff_enemy_hp(id, hp, hp_pct), at2 = diff_scale(at, at_pct), mg2 = diff_scale(mg, mg_pct);
    ST32(bar + 0x10, hp2);
    // (the game has just set current = maximum; change_enemy puts the HP left before it back after this hook)
    ST32(bar + 0x18, diff_current(cur, hp, hp2));
    ST32(p + 0x3c, at2);
    ST32(p + 0x44, mg2);
    LOG("[cheat] difficulty: enemy %d: HP %d -> %d%s, attack %d -> %d, magic attack %d -> %d\n", id, hp, hp2,
        hp2 != diff_scale(hp, hp_pct) ? " (its fight reads fixed HP numbers)" : "", at, at2, mg, mg2);
}

// ---- the Thought Peek panel (cheat_peek_panel) ----
// The game thread (tools/game_overrides.c peek_tick, once per frame in battle) copies what it needs out of the guest's
// memory: rt_peek_begin, one rt_peek_add per enemy already Thought Peeked and alive, rt_peek_end. The drawing code
// (runtime/ui/cheats_smrpg.mm) only calls rt_peek_get, a copy of the last snapshot taken under a spin lock; it never
// reads guest memory. rt_peek_clear (the battle is over, the setting is off, or a reset) empties it.
static atomic_flag peek_lock = ATOMIC_FLAG_INIT;
static PeekRow peek_shown[PEEK_MAX_ROWS], peek_build[PEEK_MAX_ROWS];
static int peek_shown_n, peek_build_n;

static void peek_acquire(void) { while (atomic_flag_test_and_set_explicit(&peek_lock, memory_order_acquire)) {} }
static void peek_release(void) { atomic_flag_clear_explicit(&peek_lock, memory_order_release); }

int rt_peek_wanted(void) { return g_settings.cheat_peek_panel; }

void rt_peek_begin(void) { peek_build_n = 0; }

// name: the game's UTF-16 (len units); hp / hp_max; el: the states of Jump, Fire, Thunder and Ice (4 ints)
void rt_peek_add(const uint16_t *name, int len, int hp, int hp_max, const int32_t *el) {
    if (peek_build_n >= PEEK_MAX_ROWS) return;
    PeekRow *r = &peek_build[peek_build_n++];
    int o = 0, cut = len > PEEK_NAME_UNITS;  // (30 units of at most 3 bytes, "..." and the NUL fit in PEEK_NAME_BYTES)
    if (cut) len = PEEK_NAME_UNITS;
    r->wide = 0;
    for (int i = 0; i < len; i++) {  // UTF-16 to UTF-8 (a surrogate pair is one code point)
        uint32_t u = name[i];
        if (u >= 0xD800 && u < 0xDC00 && i + 1 < len && name[i + 1] >= 0xDC00 && name[i + 1] < 0xE000)
            u = 0x10000 + ((u - 0xD800) << 10) + (name[++i] - 0xDC00);
        else if (u >= 0xD800 && u < 0xE000) u = '?';
        if (u > 0xFF) r->wide = 1;
        if (u < 0x80) r->name[o++] = (char)u;
        else if (u < 0x800) r->name[o++] = (char)(0xC0 | u >> 6), r->name[o++] = (char)(0x80 | (u & 63));
        else if (u < 0x10000)
            r->name[o++] = (char)(0xE0 | u >> 12), r->name[o++] = (char)(0x80 | (u >> 6 & 63)), r->name[o++] = (char)(0x80 | (u & 63));
        else
            r->name[o++] = (char)(0xF0 | u >> 18), r->name[o++] = (char)(0x80 | (u >> 12 & 63)),
            r->name[o++] = (char)(0x80 | (u >> 6 & 63)), r->name[o++] = (char)(0x80 | (u & 63));
    }
    if (cut) memcpy(r->name + o, "...", 3), o += 3;  // (the font has no U+2026)
    r->name[o] = 0;
    r->hp = hp, r->hp_max = hp_max;
    for (int k = 0; k < PEEK_ELEMENTS; k++) r->element[k] = (int8_t)(el[k] >= 0 && el[k] <= 4 ? el[k] : 0);
}

// enemies: the battle's enemy list; unpeeked: standing but not Thought Peeked yet; unreadable: an entry whose objects
// could not be read. Logged when the counts change (a test, or a player's log, shows why the panel is empty).
void rt_peek_end(int enemies, int unpeeked, int unreadable) {
    static int last[4] = {-1, -1, -1, -1};
    int now[4] = {peek_build_n, enemies, unpeeked, unreadable};
    if (memcmp(now, last, sizeof now)) {
        memcpy(last, now, sizeof now);
        LOG("[cheat] Thought Peek panel: %d shown; %d enemies, %d not Thought Peeked yet, %d unreadable\n", now[0],
            enemies, unpeeked, unreadable);
    }
    peek_acquire();
    memcpy(peek_shown, peek_build, sizeof(PeekRow) * (size_t)peek_build_n);
    peek_shown_n = peek_build_n;
    peek_release();
}

void rt_peek_clear(void) {
    peek_build_n = 0;
    peek_acquire();
    peek_shown_n = 0;
    peek_release();
}

// The battle is not ready to read (step 1: the monster book's flag a, the frame rate b; step 2: the list's size a,
// the array's length b), or an enemy is not Thought Peeked yet (step 3: its enemy id a, the times defeated b).
// Logged once per streak of calls (note).
void rt_peek_none(int step, int a, int b) {
    static uint64_t last[4];
    char msg[96];
    if (step == 3) snprintf(msg, sizeof msg, "Thought Peek panel: enemy %d (defeated %d times) not Thought Peeked yet", a, b);
    else snprintf(msg, sizeof msg, "Thought Peek panel: nothing to read (step %d: %d, %d)", step, a, b);
    note(&last[step & 3], msg);
}

int rt_peek_get(PeekRow *out, int max) {
    peek_acquire();
    int n = peek_shown_n < max ? peek_shown_n : max;
    memcpy(out, peek_shown, sizeof(PeekRow) * (size_t)n);
    peek_release();
    return n;
}

RT_ON_RESET(peek_reset) { rt_peek_clear(); }  // (a restart: no stale panel)

// The Yoshi race on Yo'ster Isle: YoshiController.set_manual_move (the Manager's setup, given the player's Yoshi and
// its field character) remembers which controller is yours. Your Yoshi runs one act at a time (WORK, JOG, RUN, DASH:
// its animation is the move): manual_move, every frame, first judges your press against the beat (act_judge reserves
// the act it earned in _reserved_act, +0x4c, or nothing: NUM, 10) and, once the current act's animation has ended,
// takes the reserved act - or, with nothing reserved, stops until you press again. With the cheat on, at that choice
// (rt_cheat_yoshi_next) the reserved act is a DASH at least, the act a perfectly timed press earns, so Yoshi dashes
// from beat to beat without a press; set_act(act), which starts an act at once, is forced to DASH the same way. Only
// the racing acts are raised: a Yoshi Cookie you eat (COOKIE, 5, then the faster COOKIE_DASH) and the win or loss at
// the end go through, and Boshi's controller (the automatic move, never set up for the manual one) is untouched.
// The setting is read at each choice, so turning it off mid-race hands the race back at once.
static uint64_t yoshi_mine;

void rt_cheat_yoshi_note(uint64_t who) {  // (set_manual_move's x0: the player's YoshiController)
    yoshi_mine = who;
    if (g_settings.cheat_yoshi_race) LOG("[cheat] Yoshi race: your Yoshi at %llx runs at its top speed\n", (unsigned long long)who);
}

void rt_cheat_yoshi_act(Cpu *c) {  // (set_act's entry: x0 = the controller, x1 = the act it was about to take)
    if (!g_settings.cheat_yoshi_race || c->x[0] != yoshi_mine) return;
    int act = (int)c->x[1];
    if (act < 0 || act > 3) return;  // (WORK, JOG, RUN, DASH only; JUMP/COOKIE/WIN/LOSE keep the player's aim)
    c->x[1] = 3;                     // (DASH: the top speed a perfect player gets)
}

void rt_cheat_yoshi_next(uint64_t who) {  // (manual_move, the next act's choice: x19 = the controller)
    if (!g_settings.cheat_yoshi_race || !who || who != yoshi_mine || (LD8(who + 0x10) & 1)) return;  // (+0x10: _is_goal)
    uint32_t act = LD32(who + 0x4c);  // (_reserved_act)
    if (act <= 2 || act == 10) ST32(who + 0x4c, 3);  // (WORK/JOG/RUN or nothing reserved: DASH)
}
