// (SMRPG) Battles: logic at 60 steps per second, and since 0.56.2 the vsync at 60 Hz while a battle lasts (as on the
// console; rt_battle_vsync_hz says why). What follows about drawing at the "FPS limit" in battle is what the menu's
// "Battles above 60 FPS" (experimental, since 0.57.0) or LARECOMP_BATTLE_60=0 does, with the gates at the end of this
// file; the pacing below still runs at 60 Hz, where it takes one step per frame.
//
// Battle logic (BattleManager.update_common, main 0x7001cd9360: turns, hits, the timed-hit windows, sounds, camera
// moves) advances in steps of 1/60 s: BattleManager.update (main 0x7001cd9250, replaced in tools/game_overrides.c)
// calls it once per frame (and twice if _frame_rate, +0x1c8, is 30, the debug mode). When a battle starts the game
// calls set_frame_rate (main 0x7001cd0500, also replaced) with 60. The character animators run on time
// (BattleCharacterAnimator.internal_set_animator_speed, main 0x7001e32420, only slows them down if a frame takes longer
// than normal), and so do the sound and the UI.
// Before: while the battle had its rate set, the vsync (hle/vi.c) ticked at 60 Hz - 60 frames and 60 steps per second,
// as on the console - because at 240 frames the battle took 240 steps, four times faster than its animations and its
// sound. Now the vsync ticks at the "FPS limit" in battle too and update paces the steps by real time: an accumulator
// owes 1/60 s per step, and each frame runs 0, 1, 2 or 3 depending on what has accumulated (at 240, one every four
// frames), with the debt capped at 4 steps so that a very slow frame doesn't start a spiral: the logic still takes
// exactly 60 steps per second.
// Button presses aren't lost between steps: the controller snapshot (ControllerObserver._npadState: buttons and
// preButtons; edges are computed on the fly, GetButtonDown = buttons & ~preButtons) is checked once per frame, and
// whatever was pressed or released since the previous step is latched and handed to the next step due, as if the button
// had been down for that whole console frame. The extra steps of a single frame get the real snapshot (two steps per
// frame already existed in 30 mode and the game copes well with it).
// What the battle does once per drawn frame instead of once per logic step keeps its pace at any rate: the late update
// (the Animator, effects that follow another object by its change in position), the flows (BattleManager.PcFlow and
// pc_action: coroutines that wait on the logic) and the menus. All but the turns of the characters' bones
// (BattleCharacterMotion.ComponentObject.late_update, replaced in tools/game_overrides.c), which count calls: they take
// the steps of each frame from here (rt_battle_frame_steps). The battle's end line says how many logic steps the turns
// took per count (1.00: the console's pace; it was 0.35 at 180 FPS).
// Above 60 FPS what the logic moves (the characters along their paths, the effects, the camera) changes only on the
// drawn frames with a step: tools/game_overrides.c draws it between the last two steps on the frames in between, by how
// far each frame is towards the next step (rt_battle_interp_alpha), and gives the logic its own state back before it
// runs. Then the pacing's clock is the time of the vsync each frame started on (pace_now), not the time Update ran at.
// With frame generation (vk_lsfg.c battle_slow): the battle needs 60 real frames to take its 60 steps in; if they don't
// fit with the multiplier and the display, generation is turned off while it lasts, as before.
// Tests: LARECOMP_BATTLE_FPS=30 (the debug mode: vsync at 60 Hz and two steps per frame, as before);
// LARECOMP_BATTLE_FIX=0 (as the game does it: the rate it asks for and one step per frame at the "FPS limit", the
// battle sped up, for comparison); LARECOMP_BATTLE_TURNS=0 (the logic paced, but the bones' turns once per drawn frame
// as the game calls them, for comparison); LARECOMP_LOG_TURNS=1 (a line per finished turn: its counts, logic steps and
// ms); LARECOMP_BATTLE_INTERP=0 (what the logic moves drawn only on the frames with a step, as before).
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../game_addresses.h"
#include "../hle.h"
#include "../pause.h"
#include "../platform.h"

extern uint64_t renderer_present_count(void);  // (runtime/nvn: the frame being presented)

static volatile uint64_t bm_statics;  // BattleManager's static fields (_instance at +0x10)
static volatile int battle_on;        // (what the vsync thread reads: that thread doesn't touch game memory)

// ---- step pacing and press latching (tools/game_overrides.c, once per frame) ----
static int want;                       // 60, or 30 with LARECOMP_BATTLE_FPS=30
static uint64_t acc_ns, last_ns;       // what the logic owes, and when the previous frame was
static int last_vs;                    //   (on the vsync's clock: see pace_now)
static uint64_t pend_down, pend_up;    // edges seen since the previous step, latched until the next step due
static uint64_t last_buttons;          // the snapshot's buttons on the previous frame (our own edges)
static uint64_t npad_addr;             // ControllerObserver._npadState (class statics + 8)
static int pace_started;               // the battle's first frame: one step right away, like the original
static uint64_t battle_t0_ns;          // when the battle started, for the call rate at the end
static uint64_t steps_run;             // steps planned by the pacing (counted by whoever asks for them)
static uint64_t paced_frames, frames_no_step, frames_more_steps;  // frames paced, and those with 0 or 2+ steps
static uint64_t update_calls;          // ACTUAL calls to update_common (counted by whoever makes them: must match
                                       // steps_run - if not, someone is taking extra steps)
static int frame_steps = -1;           // what the plan gave (-1: not paced) on Unity frame frame_of_steps
static int frame_of_steps = -1;        //   (Time.frameCount: the bones' turns read it later in the same frame)
static struct { uint64_t bone, step0, ns0; } turns[64];  // turns under way: bone, logic step and time they started at
static uint64_t turn_steps, turn_counts, turn_done, turn_holds;  // finished turns: logic steps they took, and counts;
                                                                 // re-applications on frames without a step
static uint64_t gate_ran[4], gate_skipped[4];  // the gates (rt_battle_gate_note): menus, events, late update, flows
static uint64_t mpend_down, mpend_up, mlast_b;  // the menus' own press latch (rt_battle_menu_input)
static int mlast_ok;
static void pace_clear(void) {
    acc_ns = last_ns = 0, last_vs = 0, pend_down = pend_up = last_buttons = 0, npad_addr = 0, pace_started = 0;
    memset(gate_ran, 0, sizeof gate_ran), memset(gate_skipped, 0, sizeof gate_skipped);
    mpend_down = mpend_up = mlast_b = 0, mlast_ok = 0;
    steps_run = update_calls = 0, frame_steps = frame_of_steps = -1;
    paced_frames = frames_no_step = frames_more_steps = 0;
    memset(turns, 0, sizeof turns), turn_steps = turn_counts = turn_done = turn_holds = 0;
}

RT_ON_RESET(battle_rate_reset) { bm_statics = 0, battle_on = 0; pace_clear(); }  // (a restart rebuilds game memory)

static int fix_on(void) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_BATTLE_FIX") || atoi(getenv("LARECOMP_BATTLE_FIX")) != 0;
    return on;
}

// Battles at 60 Hz (rt_battle_vsync_hz), unless the menu's "Battles above 60 FPS" (experimental, since 0.57.0) asks for
// the FPS limit: read on every vsync, so it applies at once, even in the middle of a battle (the pacing takes the change
// of clock). LARECOMP_BATTLE_60=0 / 1 overrides the setting.
static int battle60_on(void) {
    static int env = -2;
    if (env == -2) env = getenv("LARECOMP_BATTLE_60") ? atoi(getenv("LARECOMP_BATTLE_60")) != 0 : -1;
    if (env >= 0) return env;
    extern int settings_battles_above_60(void);
    return !settings_battles_above_60();
}

// the controller snapshot: ControllerObserver's class comes from its metadata slot (the value points to the class), the
// class statics are at +0xb8, and _npadState is its static field +0x8 (buttons +8, preButtons +0x28)
static uint64_t npad_state_addr(void) {
    if (npad_addr) return npad_addr;
    uint64_t slot = LD64(smrpg_addr(0x7003a594e8ull));  // (0x7003a59000 + 0x4e8 in 1.0.0)
    uint64_t klass = slot ? LD64(slot) : 0;
    uint64_t statics = klass ? LD64(klass + 0xb8) : 0;
    npad_addr = statics ? statics + 0x8 : 0;
    return npad_addr;
}

// (tools/game_overrides.c, set_frame_rate; Unity's main thread) the rate of the battle that is starting
int rt_battle_frame_rate(uint64_t statics, int requested) {
    if (!fix_on()) {  // (LARECOMP_BATTLE_FIX=0: the rate the game asks for; the log still sees the battle)
        bm_statics = statics, want = 60, pace_clear();
        LOG("[battle] the game asks for %d FPS: %d (LARECOMP_BATTLE_FIX=0: one step per frame, as the game does)\n", requested, requested);
        return requested;
    }
    bm_statics = statics;  // (the battle is seen on the next frame, rt_battle_poll: _frame_rate is set on return)
    want = getenv("LARECOMP_BATTLE_FPS") && atoi(getenv("LARECOMP_BATTLE_FPS")) == 30 ? 30 : 60;
    pace_clear();  // (the first frame that sees the battle starts the pacing; no phantom edges from before)
    LOG("[battle] the game asks for %d FPS: %d (%s), %s (frame %llu)\n", requested, want,
        want == 60 ? "60 logic steps per second spread over real time" : "debug mode: two steps per frame",
        want == 30 || battle60_on() ? "the vsync at 60 Hz while it lasts (if the FPS limit is higher)"
                                    : "drawing at the Battle FPS limit while it lasts (Battles above 60 FPS)",
        (unsigned long long)renderer_present_count());
    return want;
}

// (nvn/vulkan/device.c backend_present: a game thread, every frame) is the battle still going, with its rate set?
// BattleManager._instance with _frame_rate != 0 (_instance is a static reference: as long as it points to the object,
// the object is still alive). Read by a game thread, which is stopped before the game's memory is rebuilt.
void rt_battle_poll(void) {
    uint64_t s = bm_statics;
    if (!s) return;
    uint64_t inst = LD64(s + 0x10);
    int on = inst && LD32(inst + 0x1c8) != 0;
    if (on && !battle_on) {
        battle_t0_ns = plat_now_ns();
        LOG("[battle] starts (frame %llu, %lld ms)\n", (unsigned long long)renderer_present_count(),
            (long long)(battle_t0_ns / 1000000));
    }
    if (!on && battle_on)
        LOG("[battle] ends (frame %llu, %lld ms, %llu logic steps, %llu calls to update_common, %.1f per second; %llu "
            "bone turns, %.2f logic steps per count, %llu re-applied without a step; %llu frames paced, %llu without a "
            "step and %llu with two or more; gates run/skipped: menus %llu/%llu, events %llu/%llu, late update "
            "%llu/%llu, flows %llu/%llu)\n",
            (unsigned long long)renderer_present_count(), (long long)(plat_now_ns() / 1000000),
            (unsigned long long)steps_run, (unsigned long long)update_calls,
            update_calls * 1000.0 / (double)((plat_now_ns() - battle_t0_ns) / 1000000 + 1),
            (unsigned long long)turn_done, turn_counts ? (double)turn_steps / (double)turn_counts : 0.0,
            (unsigned long long)turn_holds, (unsigned long long)paced_frames, (unsigned long long)frames_no_step,
            (unsigned long long)frames_more_steps, (unsigned long long)gate_ran[0],
            (unsigned long long)gate_skipped[0], (unsigned long long)gate_ran[1], (unsigned long long)gate_skipped[1],
            (unsigned long long)gate_ran[2], (unsigned long long)gate_skipped[2], (unsigned long long)gate_ran[3],
            (unsigned long long)gate_skipped[3]);
    battle_on = on;
}

// (hle/vi.c, the vsync thread) in battle the vsync ticks at 60 Hz, as on the console, when the "FPS limit" is higher
// (since 0.56.2), and in 30 mode (its two steps per frame). From 0.55.0 to 0.56.1 it ticked at the FPS limit, with the
// steps paced by real time and what the logic moves drawn between them: the logic took its 60 steps a second (the
// end-of-battle lines of issue #5's log: 33 of its 35 battles at 120 FPS, the longer ones at 59.6 to 60.0 steps a
// second), and still the player saw the battles at 120 FPS run fast, the animations and the button prompts too.
// Whatever of the battle still counts drawn frames, at 60 Hz each frame has its step, as the game was made for; frame
// generation still multiplies what is drawn.
// LARECOMP_BATTLE_60=0: at the FPS limit, as in 0.55.0 to 0.56.1 (for comparison and tests).
// With "Battles above 60 FPS", the menu's "Battle FPS limit" (120, 180 or 240), whatever the FPS limit is; `fixed`: the
// rate LARECOMP_VSYNC_HZ gives (tests), kept.
int rt_battle_vsync_hz(int hz, int fixed) {
    if (!battle_on) return hz;
    if (want == 30) return 60;
    if (!fix_on()) return hz;
    if (battle60_on()) return hz > 60 ? 60 : hz;
    extern int settings_battle_fps_limit(void);
    return fixed ? hz : settings_battle_fps_limit();
}

// (vk_lsfg.c battle_slow) true while a battle lasts: its logic takes 60 steps per second and needs 60 real frames to
// take them in; if they don't fit, generation is turned off while it lasts
bool rt_battle_vsync_60(void) { return battle_on != 0; }

// (nvn/vulkan/device.c, LARECOMP_SHOT_STEPS) the logic steps this battle has taken so far, -1 outside a battle
long rt_battle_steps_total(void) { return battle_on ? (long)steps_run : -1; }

// (tools/game_overrides.c, BattleManager.update: once per frame) the plan for this frame: -1 = the pacing doesn't apply
// (no battle, rate != 60, 30 mode, LARECOMP_BATTLE_FIX=0: the original path, one step per frame); 0..3 = logic steps
// from this pacing for the accumulated time (0: no step is due this frame, and update_common is NOT called). The
// address of the controller snapshot goes in *npad (0 only with -1). Along the way it latches the snapshot's edges
// since the previous step.
static const uint64_t PERIOD = 1000000000ull / 60;  // (one logic step)
static int interp_on(void) {  // (LARECOMP_BATTLE_INTERP=0: what the logic moves drawn only on the frames with a step)
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_BATTLE_INTERP") || atoi(getenv("LARECOMP_BATTLE_INTERP")) != 0;
    return on;
}
static int drawn_between(void) {  // (the vsync faster than the logic: some drawn frames have no step of their own)
    extern volatile uint64_t g_vsync_period_ns;  // (hle/vi.c)
    uint64_t vp = g_vsync_period_ns;
    return interp_on() && vp && vp * 10 <= PERIOD * 9;
}
// The clock the pacing reads, once per frame. While what the logic moves is drawn between its steps
// (rt_battle_interp_alpha), the time of the vsync the frame started on: the frames are shown at the vsync's pace,
// while BattleManager.update runs 0.1 to 5 ms after it depending on the frame (measured at 180 FPS, RX 9070 XT: from
// one Update to the next 5.55 ms with a 1.12 ms standard deviation, from one vsync to the next 0.15 ms, one vsync per
// frame): on Update's time the drawn objects moved in uneven strides (a fifth more or less from frame to frame at 180).
// On the vsync's clock the frames are a whole number of vsyncs apart, and at 120, 180 and 240 FPS two, three or four
// vsyncs make a step: the steps are kept half a vsync off the frames (pace_phase), or else the vsync timer's jitter
// (~0.15 ms) put a step on one frame or the next and they came 2 and 4 frames apart instead of 3. At 60 Hz or slower
// (or with LARECOMP_BATTLE_INTERP=0), the time now, as before.
static uint64_t pace_now(int vs) {
    extern volatile uint64_t g_vsync_game_ns;  // (hle/vi.c: the latest vsync's time, on the game's clock)
    return vs ? g_vsync_game_ns : pause_game_ns();  // (that clock: no catching up after the settings panel)
}
// The vsync's clock (with its half-vsync phase) also at 60 Hz, where each drawn frame has its own step (the battles
// since 0.56.2, or a 60 FPS limit): on Update's time the step started out right on the boundary between two frames
// (acc_ns 0 after the first frame's step, with no phase), so Update's jitter after its vsync could give a frame no
// step and the next one two (a review of 0.56.2; the "[battle] ends" line counts those frames). On the vsync's clock the
// frames are one period apart and the steps half a vsync off them: one each. Measured on the same battle at 60 Hz
// (hidden, RX 9070 XT): on Update's time 1 frame without a step and 2 with two of 1295, on the vsync's 0 and 3 of 1056
// (frames with two: stalls caught up) - rare either way, but this one can't drift onto the boundary.
// LARECOMP_BATTLE_CLOCK60=0: at 60 Hz, Update's time, as before (for comparison).
static int pace_on_vsync(void) {
    extern volatile uint64_t g_vsync_period_ns;
    static int at60 = -1;
    if (at60 < 0) at60 = !getenv("LARECOMP_BATTLE_CLOCK60") || atoi(getenv("LARECOMP_BATTLE_CLOCK60")) != 0;
    uint64_t vp = g_vsync_period_ns;
    return drawn_between() || (at60 && vp && vp * 10 >= PERIOD * 9 && vp * 10 <= PERIOD * 11);
}
static uint64_t pace_phase(int vs) {
    extern volatile uint64_t g_vsync_period_ns;
    return vs ? g_vsync_period_ns / 2 : 0;
}
static int plan_steps(int rate, uint64_t *npad) {
    *npad = 0;
    if (!fix_on() || want != 60 || !battle_on || rate != 60) return -1;
    uint64_t n = npad_state_addr();
    if (!n) return -1;
    *npad = n;
    uint64_t b = LD64(n + 8);
    {  // (the menus' press latch sees every frame: they're called from a flow, which runs only on frames with a step)
        void rt_battle_menu_input(int run, uint64_t *npad, uint64_t *b, uint64_t *p);
        uint64_t mn, mb, mp;
        rt_battle_menu_input(0, &mn, &mb, &mp);
    }
    int vs = pace_on_vsync();
    uint64_t since = 0;  // (the pacing's clock since the frame before)
    if (!pace_started) {  // (the battle's first frame: one step right away, like the original)
        pace_started = 1;
        last_buttons = b, acc_ns = PERIOD + pace_phase(vs), last_ns = pace_now(vs), last_vs = vs;
    } else {
        pend_down |= b & ~last_buttons;   // (pressed since the previous step: the next step due gets it)
        pend_up |= ~b & last_buttons;      // (released: the same)
        last_buttons = b;
        uint64_t now = pace_now(vs);
        if (vs == last_vs && now > last_ns) acc_ns += now - last_ns;  // (another clock: the FPS limit changed)
        since = now - last_ns, last_ns = now, last_vs = vs;
    }
    uint64_t cap = 4 * PERIOD + pace_phase(vs);
    if (acc_ns > cap) acc_ns = cap;  // (a very slow frame: lost logic, not a spiral)
    int steps = (int)(acc_ns / PERIOD);
    if (steps > 3) steps = 3;
    acc_ns -= (uint64_t)steps * PERIOD;
    steps_run += (uint64_t)steps;
    paced_frames++, frames_no_step += steps == 0, frames_more_steps += steps >= 2;
    {  // (SMRPG: the first frames after the settings panel held the game, for tools/test_pause.py: one step each, as
        // without it, with the vsync's phase kept, hle/vi.c)
        static uint32_t holds;
        static int left;
        if (pause_holds() != holds) holds = pause_holds(), left = 4;
        if (left) left--, LOG("[battle] after the panel: %d logic step(s), %.1f ms after the frame before\n", steps,
                              (double)since / 1e6);
    }
    return steps;
}
// (frame: Unity's Time.frameCount, so that what runs later in the same frame can ask for its steps)
int rt_battle_plan(int rate, uint64_t *npad, int frame) {
    frame_steps = plan_steps(rate, npad), frame_of_steps = frame;
    return frame_steps;
}

// (tools/game_overrides.c, the bones' turns, in BattleManager.late_update: once per drawn frame and bone) the logic
// steps BattleManager.update took on this Unity frame: -1 if they weren't paced, or if there was no plan on this frame
// (the original path: one turn count per drawn frame)
int rt_battle_frame_steps(int frame) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_BATTLE_TURNS") || atoi(getenv("LARECOMP_BATTLE_TURNS")) != 0;
    return on && frame == frame_of_steps ? frame_steps : -1;
}

// (tools/game_overrides.c, BattleManager.late_update: once per drawn frame) how far this Unity frame is from the last
// logic step towards the next one, for drawing what the logic moves in between: alpha = the time the pacing still
// owes / one step, in [0, 1) (more only after a frame whose steps were capped); *steps = the steps this frame took.
// -1: no interpolation on this frame - not paced (see rt_battle_plan), the vsync at 60 Hz or slower (each drawn frame
// has its own step: drawn as before), or turned off with LARECOMP_BATTLE_INTERP=0.
float rt_battle_interp_alpha(int frame, int *steps) {
    if (frame != frame_of_steps || frame_steps < 0 || !last_vs || !drawn_between()) return -1.0f;
    *steps = frame_steps;
    return (float)((double)acc_ns / (double)PERIOD);
}

// (tools/game_overrides.c, after a bone's turn on a drawn frame) its count before and after (_rotate_current_frame),
// its end (_rotate_end_frame) and whether it was re-applied with the count held. A turn starts when its count leaves 0
// (where set_angles puts it) and is done at end + 1: at the console's pace, one count per logic step.
void rt_battle_turn_note(uint64_t bone, int before, int after, int end, int held) {
    static int log_on = -1;
    if (log_on < 0) log_on = getenv("LARECOMP_LOG_TURNS") && atoi(getenv("LARECOMP_LOG_TURNS")) != 0;
    turn_holds += (uint64_t)held;
    if (after == before) return;
    int i = 0;
    while (i < 64 && turns[i].bone != bone) i++;
    if (before == 0) {  // (started: in a free place, or over the oldest)
        if (i == 64) {
            i = 0;
            for (int j = 0; j < 64; j++) {
                if (!turns[j].bone) { i = j; break; }
                if (turns[j].step0 < turns[i].step0) i = j;
            }
        }
        turns[i].bone = bone, turns[i].step0 = update_calls, turns[i].ns0 = plat_now_ns();
    }
    if (i == 64 || after != end + 1 || end <= 0) return;
    uint64_t steps = update_calls - turns[i].step0;
    turn_steps += steps, turn_counts += (uint64_t)end, turn_done++;
    if (log_on)
        LOG("[turn] bone %llx: %d counts in %llu logic steps, %.0f ms (step %llu, %.2f s into the battle)\n",
            (unsigned long long)bone, end, (unsigned long long)steps, (double)(plat_now_ns() - turns[i].ns0) / 1e6,
            (unsigned long long)update_calls, (double)(plat_now_ns() - battle_t0_ns) / 1e9);
    turns[i].bone = 0;
}

// (tools/game_overrides.c, before each step) the snapshot this step sees: the first one, the real snapshot with the
// edges latched since the previous step; the rest, the real one as is
void rt_battle_step_view(int k, uint64_t npad, uint64_t *b_set, uint64_t *p_set) {
    uint64_t b = LD64(npad + 8), p = LD64(npad + 0x28);
    if (k == 0 && (pend_down || pend_up)) {
        *b_set = (b & ~pend_up) | pend_down;   // (pressed even if already released: as on that console frame)
        *p_set = (p & ~pend_down) | pend_up;
        pend_down = pend_up = 0;               // (entregados)
    } else { *b_set = b, *p_set = p; }
}

// (tools/game_overrides.c, on every call to update_common, on the original path too) counts the actual calls: they must
// match the planned steps, and be ~60 per second of battle
void rt_battle_step_note(void) { update_calls++; }

// (tools/game_overrides.c) BattleManager's statics, saved when the battle starts
uint64_t rt_battle_statics(void) { return bm_statics; }

// ---- (since 0.57.0) the gates: what of a battle still runs once per drawn frame, made to go by logic step ----
// Above 60 Hz (LARECOMP_BATTLE_60=0) the logic took its 60 steps a second, but three things the game runs once per drawn
// frame, from coroutines and from the late update, kept the drawing's pace and ran fast (issue #5):
//  - the command menus: BattleMenuManager.update (main 0x7001ecfc70), called by the turn, escape, result and level-up
//    flows; BattleMenuCommand / Attack / Etc and the menu lists count calls (the cursor's blink, the L/R repeat, the
//    panel's animator triggers), while Item / Special / Result / LevelUp go by Time.deltaTime;
//  - the events' check: BattleEvent.is_exec_event (main 0x7001d153c0), from the turn flows (the bosses' turn events);
//  - what follows another object by its change in position: BattleMotion.late_update (main 0x7001bfd2f0, characters'
//    and effects');
//  - (since 0.57.0's tests) the battle's flows, the coroutines Unity resumes once per drawn frame that move the battle
//    on a "yield return null" at a time (the turns' start and end, the enemies' turn, the results: tools/patches.py
//    SMRPG_GATE_FLOWS): at 180 FPS the waits between actions went by a third faster - a round of the Paratroopa battle
//    took 3.0 s against 4.0 s at 60, with the same presses. Their MoveNext returns at its entry on a frame without a
//    step (true, Current null: Unity resumes it on the next frame).
// The generator wraps those calls (tools/patches.py, SMRPG_PATCHES) in tools/game_overrides.c ov_battle_gate: on a frame
// without a step the call is skipped (the events' check answers what it answered on the last frame with one), on a
// frame with steps it runs once. The menus get the presses seen since their last update (rt_battle_menu_input), and
// while they run Time.deltaTime and unscaledDeltaTime cover that time, not just the frame's. Only while the vsync is
// faster than the logic: at the battles' 60 Hz (the default) every frame has its step and nothing changes.
// LARECOMP_BATTLE_GATES=0: none (as 0.55.0 to 0.56.2); or the letters of those to keep: m (menus), e (events), l (late),
// f (flows).
static int gates_mask(void) {
    static int m = -1;
    if (m < 0) {
        const char *e = getenv("LARECOMP_BATTLE_GATES");
        if (!e) m = 15;
        else {
            m = 0;
            for (; *e; e++) m |= *e == 'm' ? 1 : *e == 'e' ? 2 : *e == 'l' ? 4 : *e == 'f' ? 8 : 0;
        }
    }
    return m;
}

// (tools/game_overrides.c) the steps of this Unity frame for gate `kind` (0 menus, 1 events, 2 late update, 3 flows): -1 = run as
// the game does (not paced, the vsync at the logic's pace or slower, or that gate off), 0 = no step on this frame, 1-3
int rt_battle_steps_now(int kind, int frame) {
    extern volatile uint64_t g_vsync_period_ns;
    uint64_t vp = g_vsync_period_ns;
    if (!(gates_mask() >> kind & 1) || !battle_on || !vp || vp * 10 > PERIOD * 9) return -1;
    return frame == frame_of_steps ? frame_steps : -1;
}

// (tools/game_overrides.c) each gated call: run or skipped, for the "[battle] ends" line
void rt_battle_gate_note(int kind, int ran) {
    if (kind < 0 || kind > 3) return;
    if (ran) gate_ran[kind]++;
    else gate_skipped[kind]++;
}

// (tools/game_overrides.c, the menus' gate, on every frame it is asked) the press edges of the controller snapshot since
// the menus' last update, latched like the logic's (rt_battle_step_view) but their own: run = 0 only collects them;
// run = 1 also gives, in *b / *p, the buttons and preButtons the menus should see now (edges included) and clears them.
// *npad: the snapshot's address (0 if there is none yet: nothing to do).
void rt_battle_menu_input(int run, uint64_t *npad, uint64_t *b, uint64_t *p) {
    uint64_t n = npad_state_addr();
    *npad = n;
    if (!n) return;
    uint64_t cur = LD64(n + 8), pre = LD64(n + 0x28);
    if (mlast_ok) mpend_down |= cur & ~mlast_b, mpend_up |= ~cur & mlast_b;
    mlast_b = cur, mlast_ok = 1;
    if (!run) return;
    *b = (cur & ~mpend_up) | mpend_down;   // (pressed even if released since: as on that console frame)
    *p = (pre & ~mpend_down) | mpend_up;
    mpend_down = mpend_up = 0;
}
