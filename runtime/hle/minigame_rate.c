// (SMRPG) The minigames at the console's 60 frames per second, whatever the "FPS limit".
// Outside battles the game goes by time (Time.deltaTime), but several minigames move things a fixed amount per frame,
// counting on the console's 60: no method of the Midas River ride (WineRiver*: WineRiverPlayerController.PlayerMove
// calls CharacterController.Move and Transform.Translate), of its waterfall (WaterFall*), of the Yoshi race's Yoshi
// (YoshiRace.YoshiController), of the barrel games (BarrelThrowMain, EventBarrelCounting / EventBarrelThrow) or of
// parts of Booster Hill (BuckySlopeBeetle*, its camera, its clouds) reads Unity's time - checked over all their methods
// in the generated code (Time.deltaTime, time, frameCount and the rest, and the field's own step, FieldSystem's) - and
// the world map, a minigame too (MiniGameMap, type 500), walks Mario between its points by counting frames
// (WorldMap.<Move>: a counter + 1 per frame against 15 and 20). At 180 FPS they would run three times as fast, as the
// battles did (issue #5). So while a minigame runs - MiniGameController.Instance is set: the field script's
// ProcessScriptCommand(type, 0) creates it (MiniGameInitializer.CreateInstance) and (type, 1) ends it and clears it;
// tools/game_overrides.c reads it once per frame - the vsync ticks at 60 Hz, as on the console (hle/vi.c); frame
// generation still multiplies what is drawn. LARECOMP_MINIGAME_60=0: as before (the minigames at the FPS limit).
// A safety net: the field script runs the minigame's Update every frame (ScriptCommandClass.cmd_update_mini_game,
// rt_minigame_update); an Instance that nothing has updated for 30 s (one the script never ended, if that can happen)
// no longer holds the vsync at 60 Hz, until its updates come back.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../hle.h"
#include "../pause.h"
#include "../platform.h"
#include "../settings.h"

static volatile int mg_on;  // (what the vsync thread reads: that thread doesn't touch game memory)
static uint64_t last_update_ns;
static uint64_t mg_inst, mg_start_ns;  // (the minigame rt_minigame_note last saw, and when it started: game's thread)
static const uint64_t MG_STALE_NS = 30000000000ull;  // (30 s without an update: abandoned, see below)

static int enabled(void) {
    static int on = -1;
    if (on < 0) on = !getenv("LARECOMP_MINIGAME_60") || atoi(getenv("LARECOMP_MINIGAME_60")) != 0;
    return on;
}

// (tools/game_overrides.c, ScriptCommandClass.cmd_update_mini_game) the minigame's Update runs this frame
void rt_minigame_update(void) { last_update_ns = pause_game_ns(); }

// (tools/game_overrides.c, once per frame on the game's thread) MiniGameController.Instance now, and its class's name
void rt_minigame_note(uint64_t inst, const char *cls) {
    static int stale;
    uint64_t now = pause_game_ns();
    // Exact IL2CPP class name: WorldMapScene is only the scene, not MiniGameMap.
    int world_map = cls && strcmp(cls, "MiniGameMap") == 0;
    int hold = enabled() && !(world_map && g_settings.world_map_above_60);
    if (inst != mg_inst) {
        if (inst)
            LOG("[minigame] %s starts%s\n", cls ? cls : "?",
                hold ? ": the vsync at 60 Hz while it lasts" : " (at the FPS limit)");
        else
            LOG("[minigame] ends\n");
        mg_inst = inst, mg_start_ns = now, stale = 0;
    }
    int on = inst != 0 && hold;
    if (inst) {
        uint64_t since = last_update_ns > mg_start_ns ? last_update_ns : mg_start_ns;
        int abandoned = now - since > MG_STALE_NS;
        if (on) {
            if (abandoned) {
                if (!stale) LOG("[minigame] not updated for 30 s: the vsync back at the FPS limit until it is\n");
                stale = 1, on = 0;
            } else if (stale) {
                LOG("[minigame] updated again: 60 Hz\n");
                stale = 0;
            }
        }
    }
    mg_on = on;
}

// (hle/field_jump.c) a minigame runs now, and is not abandoned: the same 30 s without an update as above, but
// counted whether or not the minigame commands the vsync (LARECOMP_MINIGAME_60, world_map_above_60)
bool rt_minigame_running(void) {
    if (!mg_inst) return false;
    uint64_t since = last_update_ns > mg_start_ns ? last_update_ns : mg_start_ns;
    return pause_game_ns() - since <= MG_STALE_NS;
}

// (hle/vi.c, the vsync's period) 60 Hz while a minigame runs, if the FPS limit is higher
int rt_minigame_vsync_hz(int hz) { return mg_on && hz > 60 ? 60 : hz; }

// (vulkan/vk_lsfg.c battle_slow) while a minigame holds the vsync at 60 Hz: like a battle, it needs 60 real frames a
// second, and Lossless Scaling's generation stops while it lasts if they don't fit
bool rt_minigame_60(void) { return mg_on != 0; }
