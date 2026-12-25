// SMRPG: with the settings panel open the game waits (runtime/pause.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint64_t pause_game_ns(void);   // plat_now_ns() without the time the game has waited: the game's clock
bool pause_held(void);          // the game is waiting now
bool pause_stops_me(void);      // ... and this thread is not the one showing the panel meanwhile
uint32_t pause_holds(void);     // how many times it has started to wait
bool pause_audio_held(void);    // the sound waits (also while a few frames are drawn for a changed setting)
void pause_frame_end(void);     // the game's presenting thread, after a frame (vulkan/device.c)
void pause_note_read(const char *path);  // a game file was read (services/fs.c): what a load looks like

#ifdef __cplusplus
}
#endif
