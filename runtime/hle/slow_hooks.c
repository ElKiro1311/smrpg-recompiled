// (SMRPG) What the slow-frame log (nvn/slowframe.h) needs from the game (issue #29): the scene, the battle and the
// garbage collections with who asked for them. It only reads; the game runs as before.
//
// Called directly by the game's code, so entry hooks in it (tools/patches.py SMRPG_LOG_ENTRIES): rt_log_scene,
// rt_log_battle, rt_log_unload. Only called through a pointer, so hle_override catches every call, with no change to
// the game's code:
//  - IL2CPP's handler of the collector's events (Boehm's GC_EventType), every collection: asked for or automatic;
//  - the main thread's part of Resources.UnloadUnusedAssets (UnloadUnusedAssetsOperation's IntegrateMainThread),
//    which looks for unused objects without the collector.
// Who asked: a collection the game asked for passes through GC_gcollect; the guest frame chain (x29 / x30 pairs on the
// guest stack) then holds a return address in one of the functions below. UnloadUnusedAssets returns at once and does
// its work later: its caller is kept from the call (x30).
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../game_addresses.h"
#include "../hle.h"
#include "../nvn/slowframe.h"
#include "../platform.h"
#include "scene_walk.h"

// the game's functions, by their address in main 1.0.0 (smrpg_addr: the same one in the version being played)
#define GC_EVENT smrpg_addr(0x70000c04f0ull)    // IL2CPP's on_gc_event(event)
#define GC_GCOLLECT smrpg_addr(0x70000a1f00ull)  // GC_gcollect: a collection that was asked for
#define GC_GCOLLECT_RET 0x10                     // (in it, the return address of its call to the collector)
#define UNLOAD_OP smrpg_addr(0x700049252cull)    // the unload operation's main-thread part

// Who asks: the first of these (in this order) with a return address in the chain; sizes are those in 1.0.0
static const struct {
    uint64_t at, size;
    const char *who;
} CALLERS[] = {
    {0x7001b32c70ull, 0x4e0, "leaving battle"},     // FieldSystem.EndBattle
    {0x7001b30270ull, 0x1d0, "leaving the map"},    // FieldSystem.ReleaseField
    {0x7001a08390ull, 0x3c0, "changing language"},  // GameData.ChangeLangData
    {0x7001e858d0ull, 0x0c0, "building textures"},  // the game's GC.Collect() (the other callers: MeshBaker's atlases)
    {0x7001cdcac0ull, 0x8f0, "battle end"},         // <BattleEnd>d__2
    {0x7002093170ull, 0x770, "battle setup"},       // <BattleSetup>d__38
    {0x7001cd7570ull, 0x150, "battle background"},  // BattleManager.load_second_background
    {0x7001cd76c0ull, 0x060, "battle cache"},       // BattleManager.clear_cache
    {0x7001d11d70ull, 0x260, "minigame"},           // MinigameSceneCall.Open
    {0x7001d12040ull, 0x800, "minigame"},           // MinigameSceneCall.End
};

static const char *caller_name(const uint64_t *ra, int n) {
    for (size_t i = 0; i < sizeof CALLERS / sizeof *CALLERS; i++) {
        uint64_t at = smrpg_addr(CALLERS[i].at);
        for (int k = 0; at && k < n; k++)
            if (ra[k] > at && ra[k] <= at + CALLERS[i].size) return CALLERS[i].who;
    }
    return NULL;
}

// The collection under way (one at a time: the collector's lock), and the unloads asked for and not yet done, oldest
// first (each call of the game's is one operation; the game's main thread asks and does them)
#define ASKED 8
static enum { GC_NONE, GC_FULL, GC_STEP } gc_now;
static bool gc_stopped;  // (a whole collection has stopped the world)
static uint64_t gc_t0;
static const char *gc_who;
static struct {
    const char *who;
    uint64_t at;
} asked[ASKED];
static unsigned asked_in, asked_out;
static bool unloading;
static GuestFn gc_event_orig, unload_orig;
static uint64_t gcollect_at;

static const char *gc_asker(uint64_t fp) {
    uint64_t ra[32];
    int n = 0;
    bool asked = false;
    while (n < 32 && fp >= GUEST_LO && fp < GUEST_HI && !(fp & 7)) {
        ra[n] = LD64(fp + 8);
        if (ra[n] == gcollect_at + GC_GCOLLECT_RET) asked = true;
        n++;
        uint64_t next = LD64(fp);
        if (next <= fp) break;
        fp = next;
    }
    if (unloading) return "UnloadUnusedAssets";
    if (!asked) return "automatic";
    const char *who = caller_name(ra, n);
    return who ? who : "asked for by the game";
}

// A whole collection: START (0) to END (5). An incremental one has no START: from the world's stop (PRE_STOP_WORLD, 6;
// the last one, if marking was given up and tried again) to the end of the reclaim (RECLAIM_END, 4). A whole one that
// gave up has no END: a second stop of the world means so.
static void gc_event(Cpu *c) {
    int event = (int)c->x[0];
    uint64_t fp = c->x[29];
    gc_event_orig(c);
    if (event == 0 || (event == 6 && (gc_now != GC_FULL || gc_stopped))) {
        gc_now = event ? GC_STEP : GC_FULL;
        gc_stopped = false;
        gc_who = gc_asker(fp);
        gc_t0 = plat_now_ns();
    } else if (event == 6) {
        gc_stopped = true;
    } else if ((event == 5 && gc_now == GC_FULL) || (event == 4 && gc_now == GC_STEP)) {
        gc_now = GC_NONE;
        slow_note_gc(plat_now_ns() - gc_t0, gc_who);
    }
}

// (the unload operation's main-thread part)
static void unload_op(Cpu *c) {
    uint64_t t0 = plat_now_ns();
    unloading = true;
    smrpg_walk_forget();  // (scene_walk.c asks every class again)
    unload_orig(c);
    unloading = false;
    uint64_t t1 = plat_now_ns();
    char who[96];
    if (asked_out != asked_in) {
        unsigned i = asked_out++ % ASKED;
        snprintf(who, sizeof who, "UnloadUnusedAssets, %s; done %llu ms after the call", asked[i].who,
                 (unsigned long long)((t1 - asked[i].at) / 1000000));
    } else snprintf(who, sizeof who, "UnloadUnusedAssets, the engine's own");  // (no call from the game)
    slow_note_gc(t1 - t0, who);
}

// ---- the entry hooks (tools/patches.py): the game's own code runs right after

// SceneManager.LoadSceneAsync(string name, ...): x0 = the name (Il2CppString: length at +0x10, UTF-16 at +0x14)
void rt_log_scene(Cpu *c) {
    uint64_t s = c->x[0];
    if (s < GUEST_LO || s >= GUEST_HI) return;
    int len = (int)LD32(s + 0x10);
    char name[128];
    int n = 0;
    for (; n < len && n < (int)sizeof name - 1; n++) {
        uint32_t u = LD32(s + 0x14 + 2 * n) & 0xffff;
        name[n] = u >= 32 && u < 127 ? (char)u : '_';
    }
    name[n] = 0;
    slow_note_scene(name, plat_now_ns());
}

// BattleManager.setup_encounter(this, int encounter, int): every battle (a touched enemy, a script, the chained ones,
// the monster book's, whose numbers are 10001 and up)
void rt_log_battle(Cpu *c) { slow_note_battle((int)(uint32_t)c->x[1]); }

// Resources.UnloadUnusedAssets()
void rt_log_unload(Cpu *c) {
    uint64_t ra = c->x[30];
    const char *who = caller_name(&ra, 1);
    if (asked_in - asked_out == ASKED) asked_out++;
    unsigned i = asked_in++ % ASKED;
    asked[i].who = who ? who : "asked for by the game";
    asked[i].at = plat_now_ns();
}

// LARECOMP_GC_PLAIN=1 (test): the game's code as it was, without the functions written for speed (tools/patches.py
// SMRPG_FAST and SMRPG_NATIVE). It is read on every call of one.
int g_gc_plain;

// (main.c, after dispatch_init: before the game runs)
void smrpg_slow_hooks_init(void) {
    g_gc_plain = getenv("LARECOMP_GC_PLAIN") != NULL;
    smrpg_walk_init();
    uint64_t gc = GC_EVENT, unload = UNLOAD_OP;
    gcollect_at = GC_GCOLLECT;
    gc_event_orig = gc ? dispatch_lookup(gc) : NULL;
    unload_orig = unload ? dispatch_lookup(unload) : NULL;
    static bool registered;  // (boot() runs again on an in-process restart; hle_override only adds)
    if (registered) return;
    registered = true;
    if (gc_event_orig) hle_override(gc, gc_event, "il2cpp on_gc_event");
    if (unload_orig) hle_override(unload, unload_op, "UnloadUnusedAssetsOperation.IntegrateMainThread");
    if (!gc_event_orig || !unload_orig) LOG("[gc] game functions missing: some collections are not logged\n");
}
