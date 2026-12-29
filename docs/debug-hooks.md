# Debug and test hooks

LAS Recomp reads a set of `LARECOMP_*` environment variables. They are for development and testing, not for players:
scripted test runs, screenshots, warps, logging, and A/B switches for renderer and timing code. Most are read once, at
startup or at first use, so set them before launching. Hooks that take a frame number act at that presented frame
(the count starts at 0 when the app starts and goes on across in-game reboots).

This page follows the current development branch (`beta_<n>`), so a few hooks may be missing from older releases. It lists the hooks a contributor is likely to need. It is not complete: the full list is in the code
(`grep -rn 'getenv("LARECOMP_\|ENV("LARECOMP_' runtime/`), and the comment next to each read explains it.

Unless a row says otherwise, "1" means any value turns the hook on, and "0 / 1" means the value is read as a number
(0 off, anything else on). Paths are relative to the working directory. Test output goes to `build/`.

A typical test run, from a source checkout with the extracted game files in `extracted/`:

```sh
LARECOMP_NO_AUDIO=1 LARECOMP_NO_MOVIE_AUDIO=1 LARECOMP_SAVE_DIR=build/testsave \
LARECOMP_INPUT="400:A:6,520:A:6,900:ZL:8,900:ZR:8,1300:A:6,1600:A:6,1900:A:6,2200:A:6" \
LARECOMP_WARP_AT="2700:Field:Field_11C" tools/shot.sh 3200
```

Put a copy of a save in `build/testsave/save_0/` first (`savedata0.bin`), so the run never touches real saves.
`tools/shot.sh <frame> [max seconds]` runs `./build/lasrecomp extracted` with your `LARECOMP_*` variables, saves the
window at that frame to `build/window.png` and exits.

## Running and test runs

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_NO_LAUNCHER` | 1 / 0 | Skip the start screen and boot straight into the game. Where the start screen would come up later, the app exits instead. |
| `LARECOMP_FORCE_LAUNCHER` | 1 | Show the start screen even when `LARECOMP_INPUT` is set (which normally skips it). |
| `LARECOMP_LAUNCHER_AUTOPLAY` | 1, `once` | Press PLAY on the start screen at once. `once`: only the first time, so a "Title screen" reboot stays on the start screen. |
| `LARECOMP_LAUNCHER_PLAY_AT` | seconds | Press PLAY on the start screen that many seconds in. |
| `LARECOMP_SETUP_PICK` | folder | (Linux) The setup window (`runtime/ui/setup_linux.mm`) starts on that folder as if the player had chosen it, so a setup runs with no desktop to click in. |
| `LARECOMP_SETUP_SHOT` | frame | (Linux) Save the setup window at that frame to `build/setup.png` (`LARECOMP_SETUP_SHOT_PATH`), and exit. |
| `LARECOMP_SETUP_MENU` | 1 | (Linux) Press the setup window's "Add to applications menu" when the game is ready; the countdown goes on and the game starts on its own (it writes to `$XDG_DATA_HOME`, so point that at a scratch folder). With `LARECOMP_SETUP_PICK`, `LARECOMP_SETUP_SHOT`, `LARECOMP_DATA_ROOT` or `LARECOMP_DATA_HOME` set, or in dev mode, a start never moves an existing entry to itself. |
| `LARECOMP_NO_UPDATE_CHECK` | 1 | Skip the update check on the start screen. |
| `LARECOMP_INPUT` | script (see below) | Scripted controller input for player 1. Also skips the start screen and blocks your own input. |
| `LARECOMP_INPUT_REPEAT` | `<from>,<period>` | From frame `<from>` on, play the script's frames `<from>`..`<from>+<period>-1` again and again (hours-long loops). |
| `LARECOMP_NO_USER_INPUT` | 0 / 1 | Ignore keyboard, mouse and controllers. On by default when a scripted input hook is set; `0` lets your input through during a scripted run. |
| `LARECOMP_HOST_INPUT` | script (see below) | Scripted host input that goes through the bindings and menus like a player's: keys, controller buttons, typing, mouse, window resize, screenshots. |
| `LARECOMP_BIND_TEST` | `frame:pad\|key:<input>:<host>,...` | Start a rebind capture of `<input>` (a `bind_*` name such as `a`, `zl`) at that frame and press `<host>` 90 frames later (`esc` cancels, `wait` times out). `frame:reset:pad\|key` resets to defaults. |
| `LARECOMP_KBD_AUTO` | text | Answer the game's keyboard dialog (name entry) with this text at once. |
| `LARECOMP_PAD_TYPE` | `xbox`, `playstation` (or `ps`), other = Nintendo | Pretend the controller is of this family (button labels and confirm/back layout). |
| `LARECOMP_SAVE_DIR` | folder | Use this folder for save slots (`save_0/savedata0.bin` ...) instead of the normal save folder. Test runs should always set it to a scratch copy. |
| `LARECOMP_SETTINGS` | file path | Use this settings file instead of `larecomp.ini`, so test runs never change the player's settings. |
| `LARECOMP_DATA_ROOT` | folder | Use this folder as the data folder (game files copy, settings, saves, caches). |
| `LARECOMP_NO_AUDIO` | 1 / 0 | No audio output at all (game and menu sounds). `0` keeps sound. |
| `LARECOMP_NO_MOVIE_AUDIO` | 1 | Play movies without their audio track. |
| `LARECOMP_AUDIO_TAP` | file path | Append what each output really sends to its device to `file` (the game's mixer) and `file.out` (movies): records of u64 `plat_now_ns`, u32 frames, u32 channels, float samples. |
| `LARECOMP_AUDIO_STEREO` | 1 | With Audio output on Automatic: the port's stereo mix (front at full level) even on a 5.1 / 7.1 output device. |
| `LARECOMP_AUDIO_SDL_DOWNMIX` | 1 | The game's channels as they are, whatever Audio output says: SDL converts them, as before 0.62.0-beta (about 10.6 dB quieter on stereo devices). |
| `LARECOMP_WINDOW` | `WxH` | Window size in points (default: the remembered size, else 1280x720). Also stops fullscreen. |
| `LARECOMP_WINDOW_POS` | `x,y` | Window position. |
| `LARECOMP_HIDDEN` | 1 | Never show the window: renders off screen without taking focus. The game also keeps running when unfocused. |
| `LARECOMP_SCALE` | number | Force the render height in units of 1080 lines (`0.5` = 540 lines, `1` = 1080, `2` = 2160). Overrides the resolution setting. |
| `LARECOMP_WINDOW_SHOT` | frame | Save the final window image (game and menus) at that frame. |
| `LARECOMP_LSFG_DLL` | file path | Where the player's `Lossless.dll` (Steam's Lossless Scaling) is, instead of the registry / Steam libraries / exe-folder search. |
| `LARECOMP_LSFG_DUMP` | `from[,count[,stride]]` | Dump LSFG's generated frames (RGBA16F) as PNGs, in the recorder, after the GPU. |
| `LARECOMP_LSFG_ORIG_MIPMAPS` | `1` | Keep the original mipmap count in the images the generation copies (debug: size vs. quality). |
| `LARECOMP_LSFG_FAIL_AT` | real frame | Make the generation fail once at that real frame (tests the context rebuild path). |
| `LARECOMP_FG_LAYER_CHECK` | `0` | Use AMD frame generation even with Mirillis Action!'s Vulkan layer loaded (`MirillisActionVulkanLayer.dll`), which crashes while AMD's swapchain is made (issue #9); by default generation stays off with it and its status says why. |
| `LARECOMP_FG_BAD_LAYER` | `<dll>` | (Tests) take that DLL for a layer that crashes with AMD frame generation, if it is already loaded when the Vulkan device is made (e.g. `vulkan-1.dll`; it is checked once, then), to see the check above work. |
| `LARECOMP_SHOT_PATH` | file path | Where `LARECOMP_WINDOW_SHOT` (and the start screen shot) is saved. Default `build/window.png`. |
| `LARECOMP_EXIT_AFTER_SHOT` | 1 | Exit right after the `LARECOMP_WINDOW_SHOT` image is saved. |
| `LARECOMP_SHOT_AT` | `frame,frame,...` (ascending) | Save the game image at each frame to `build/frames/frame_N.png`. |
| `LARECOMP_SHOT_STEPS` | `from,to,every` | In battle, save the game image on the frame that reaches each logic step from `from` to `to`, every `every`, to `build/frames/step_N.png`: the same moment of a battle at any FPS limit (PNGs at a high resolution slow the game down: use a small window). |
| `LARECOMP_SHOTS` | `frame,frame,...` | Save the window at each frame to `build/shots_<SHOT_ID>_<frame>.png` (a filmstrip of one run). |
| `LARECOMP_SCREENSHOT_EVERY` | frames | Save the game image every N frames to `build/frame_N.png`. |
| `LARECOMP_REBOOT_AT` | `frame:<seed>\|vanilla\|title,...` | At that frame, reboot in place into that randomizer seed or vanilla, or go back to the start screen. |
| `LARECOMP_TEST_CRASH` | `frame:segv\|terminate\|fatal` | Crash on purpose at that frame, to test the crash dialog. |

### LARECOMP_INPUT format

A comma-separated list of `frame:BUTTON:length` entries. The button is held from `frame` for `length` frames (default
10 when the length is left out). Entries may overlap to hold several buttons at once.

- Buttons: `A B X Y L R ZL ZR PLUS MINUS LSTICK RSTICK` and the D-pad `LEFT UP RIGHT DOWN`.
- Left stick: `STICK_UP`, `STICK_DOWN`, `STICK_LEFT`, `STICK_RIGHT`, or `STICK_<degrees>` for any angle (`STICK_0` is
  right, `STICK_90` up, `STICK_45` up-right).
- Right stick: `RSTICK_UP`, `RSTICK_DOWN`, `RSTICK_LEFT`, `RSTICK_RIGHT`.

The sequence the test scripts use to get from boot into the first save slot:

```
LARECOMP_INPUT="400:A:6,520:A:6,900:ZL:8,900:ZR:8,1300:A:6,1600:A:6,1900:A:6,2200:A:6"
```

Then walk left for a second and swing the sword:

```
LARECOMP_INPUT="400:A:6,520:A:6,900:ZL:8,900:ZR:8,1300:A:6,1600:A:6,1900:A:6,2200:A:6,3000:STICK_LEFT:60,3070:B:6"
```

### LARECOMP_HOST_INPUT format

Comma-separated entries, each starting with a frame:

- `frame:key:<SDL key name>:frames`, `frame:pad:<button>:frames`: hold a key or controller button (names as in the
  `bind_*` lines of `larecomp.ini`, e.g. `Z`, `Keypad 0`, `south`, `ltrigger`).
- `frame:lstick:<x>/<y>:frames`: hold the left stick at raw SDL units.
- `frame:sdlkey:<key>:frames`, `frame:sdlpad:<button>:frames`, `frame:sdlaxis:<axis>=<value>:frames`: send real SDL
  events, which reach menus and the on-screen keyboard first.
- `frame:type:<text>`: type text as key events (`{Escape}` presses that key). No `,` or `:` in the text.
- `frame:mouse:<dx>/<dy>`, `frame:mouse:click`: move or click the mouse.
- `frame:shot:<name>`: save the window to `build/<name>.png`.
- `frame:resize:<W>x<H>`: resize the window.

## Warps, saves and seeds

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_WARP_AT` | `frame:level:locator,...` (see below) | Warp to that level and spawn point at each frame. |
| `LARECOMP_WARP_ON_LOAD` | `level:locator` | Warp once, about a second after a save is loaded. |
| `LARECOMP_WARP_MENU_PICK` | text | Warp through the menu's warp tab to the first place whose name matches the text. |
| `LARECOMP_PLACE` | `frame:x:z[:script]`, several joined with `;` | Put Link at world x, z once the level has been loaded for 60 frames, then run an optional action script (steps `delay:L\|R\|U\|D\|A\|B\|X\|Y:frames` joined with `/`). |
| `LARECOMP_PLACE_Y` | number | With `LARECOMP_PLACE`: also set the height. |
| `LARECOMP_DOORJUMP_TEST` | `frame:cell:side[:centre[:floor]]` | Put Link inside a dungeon doorway to test a door jump; 300 frames later log which cell he is in. See `tools/doorjump_test.sh`. |
| `LARECOMP_GIVE_ITEM` | `frame:id:count:index[:equip],...` | Give items through the game's own add-item function at that frame. |
| `LARECOMP_SET_FLAGS` | `i,j,...` or `i@frame` | Force those event flags (0-2047) on in the loaded save, optionally from a frame on. |
| `LARECOMP_CHEATS` | any of `hearts,ammo,rupees` | Turn those cheats on for this run (not saved). |
| `LARECOMP_RANDO_SEED` | seed folder name | Play this randomizer seed (`rando/<name>/`) instead of the one in the settings. Saves go to the seed's own folder unless `LARECOMP_SAVE_DIR` is set. |
| `LARECOMP_RANDO_ID` | seed ID | Open the randomizer tab with that seed ID's options. |
| `LARECOMP_RANDO_GEN_TEST` | `1` or `name[:seed ID]` | Generate a seed as soon as the randomizer tab is shown. |
| `LARECOMP_RANDO_GEN` | file path | Use this seed generator program instead of the bundled one. |

### LARECOMP_WARP_AT format

A comma-separated list of `frame:level:locator` entries in frame order. The level is the game's level name and the
locator is a spawn point in it, as listed in `runtime/ui/warp_data.h`. The warp happens on the first frame at or after
the given one, once a save is in play.

```
LARECOMP_WARP_AT="2700:Lv01TailCave:Lv01TailCave_08D"
LARECOMP_WARP_AT="2400:Field:Field_11C,4200:Field:Field_03E,6000:Field:Field_07M"
```

Use it with `LARECOMP_INPUT` (to get into a save) and `LARECOMP_SAVE_DIR` (so the run does not touch real saves).

## Gameplay features and menus

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_SETTING_AT` | `frame:key=value,...` | Change an in-game menu setting at that frame. Keys: `move_360`, `blur_removal` (0 / 1), `dpad_mode` (0-2), `enemy_colours` (0-2), `screen_filter` (0-3), and the colour rows `tunic`, `hearts`, `hair`, `shield`, `skin`, `leaves`, `grass`, `sand` (palette name or `#RRGGBB`). |
| `LARECOMP_COSMETICS` | `frame:tunic:hearts,...` | Set the tunic and heart colours (palette name or `#RRGGBB`) at that frame. |
| `LARECOMP_DAMAGE` | multiplier, or `ohko` | Override the damage taken setting. |
| `LARECOMP_WALK_SPEED` | multiplier | Override the walk speed setting. |
| `LARECOMP_MOVE_360` | 0 / 1 | Override the 360-degree movement setting. |
| `LARECOMP_BLUR_REMOVAL` | 0 / 1 | Override the blur removal setting. |
| `LARECOMP_PROMPTS` | `xbox`, `playstation`, `nintendo`, other = auto | Force the button icon style. |
| `LARECOMP_NO_BUFF` | 0 / 1 | Force the "no buff drops" option on or off. |
| `LARECOMP_ESCAPE` | 0 / 1 | Force the Escape Bottle on or off (also in vanilla). |
| `LARECOMP_HINT_SHEET` | 0 / 1 | Force the Hint Sheet on or off. |
| `LARECOMP_ENEMY_RANDOM` | 0 | Turn a seed's enemy randomizer off. |
| `LARECOMP_WEATHER` | `off`, `rain`, `snow`, `storm`, `blizzard`, `random` | Override the weather setting. |
| `LARECOMP_WEATHER_CYCLE` | 0 / 1 | Turn the weather cycle on. |
| `LARECOMP_WEATHER_HARM` | 1 | Lightning shocks Link, as the randomizer option will. |
| `LARECOMP_WEATHER_PUSH` | 1 | Blizzard wind pushes Link, as the randomizer option will. |
| `LARECOMP_MENU_AT` | frame | Open the overlay menu at that frame. |
| `LARECOMP_MENU_TAB` | tab number | The tab the overlay menu opens on. |
| `LARECOMP_PAUSE_TEST` | `frame:ms[:key[:shot]];...` | Open the panel once that frame was presented and, `ms` of real time later (no frames pass while the game waits), press `key` (an SDL key name, `F1` by default; `backstart`; `quit`: the window's close button; `away`: the window minimized 3 s and back, then `F1`). `key` `keyboard`: no panel; the game's name entry opens at that frame, typed and accepted 3 s later. `shot`: the window with the panel, halfway, to `build/<shot>.png`. |
| `LARECOMP_FONT` | font file | Use this file for the system fonts the game asks for (.ttf, .otf, .ttc, .bfttf). |

## Logging and diagnostics

All of these write to the log (`lasrecomp.log` in the data folder, or the run's redirected output).

### diagnostics.txt

Players cannot easily set environment variables, so the data folder (the one with `lasrecomp.log`, normally the folder
with `smrpg-recomp.exe`) can hold a `diagnostics.txt` that sets `LARECOMP_*` switches for them. It is read right after the data folder is
chosen, before anything reads the switches.

- One `NAME=VALUE` per line. Blank lines and lines starting with `#` are skipped; spaces, tabs, a CR and a UTF-8 BOM
  are trimmed.
- Only names that start with `LARECOMP_` count. A variable that is already set in the environment wins.
- At most 64 lines of up to 1024 bytes; anything past that is ignored.
- Each line applied is logged as `[diag] NAME=VALUE (diagnostics.txt)`; each skipped line says why.
- Switches that `main()` reads before the data folder is known (`LARECOMP_NO_LAUNCHER`, `LARECOMP_INPUT`,
  `LARECOMP_FORCE_LAUNCHER`, `LARECOMP_REEXEC`) cannot be set this way.

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_FPS_INTERVAL` | seconds | How often the fps line is logged (default 2). |
| `LARECOMP_LOG_HITCH_MS` | ms | Log every gap between presents longer than this. |
| `LARECOMP_SLOW_FRAME_MS` | ms | Frames slower than this get a `[slow]` line (0: no `[slow]` lines). Unset, the limit is 1.5 times the frame time aimed at (25 ms at 60 FPS), and 50 ms in the 2 s after a scene load. See "Stutters in the log" below. |
| `LARECOMP_HANG_DUMP` | seconds | Write a `[hang]` dump when the game or renderer is stuck this long (default 30, 0 off). |
| `LARECOMP_LOG_FILES` | 1 | Log each game file read: every file a read covers (the game reads in aligned blocks, so the file before or after the one it wants can show up too). |
| `LARECOMP_LOG_LEVELREQ` | 1 | Log each level change request (level and spawn point). |
| `LARECOMP_LOG_LINK` | frames | Log Link's position every N frames. |
| `LARECOMP_LOG_FLAGS` | 1 | Log event flag changes in the loaded save. |
| `LARECOMP_LOG_INTERVAL` | 1 | Log each change of the game's present interval (its 60 / 30 fps mode). |
| `LARECOMP_LOG_GAME_MENU` | 1 | Log `[menu] <name> f=<frame>` whenever the game enters or leaves a menu: `none`, `pause`, `shop`, `save`, `load`, `dialog`, `title` or `worldmap` (`worldmap`: the world map's minigame, `MiniGameMap`, or `Menu.MenuID.MAP`). |
| `LARECOMP_LOG_DYNRES` | 1 | Log every dynamic resolution decision, not only the steps. |
| `LARECOMP_FNPROF` | `from:to` (frames) | Sample which game functions run between those frames, to `build/fnprof.txt`. `0:<to>` starts at process start. |
| `LARECOMP_DEBUG_FRAME` | frame | Dump that frame's render passes to `build/pass_NNN.png` and log its draws (F9 does the same for the next frame). |
| `LARECOMP_DEBUG_FRAMES` | count | With `LARECOMP_DEBUG_FRAME` (Vulkan): dump that many frames in a row. |
| `LARECOMP_LOG_FSHASH` | 1 | In the debug frame: log each fragment shader's hash (for `LARECOMP_SKIP_FSHASH`). |
| `LARECOMP_SKIP_FSHASH` | `hash,hash,...` (hex) | Drop draws that use these fragment shaders, to find which draw makes what. |
| `LARECOMP_DUMP_SHADERS` | 1 | Write each program's game shader code to `build/shaders/` (Metal). |
| `LARECOMP_SAVE_MSL` | 1 | Write translated shaders to `build/msl/` (Metal) or `build/glsl/` (Vulkan), with the source pc as comments. |
| `LARECOMP_HLE_SKIP` | text | Turn off the host replacement of game functions whose name contains this text. |
| `LARECOMP_GC_PLAIN` | any value | (Tests) Go back to how the game code was in the two walks over the game's memory that stop it at the end of a battle and on leaving a map: the plain translation of the garbage collector's mark loop (`tools/patches.py` `SMRPG_FAST`, translated for speed otherwise) and the game's own walk of each object's fields in `Resources.UnloadUnusedAssets`' search (`SMRPG_NATIVE`, `runtime/hle/scene_walk.c` otherwise). Both ways are in the build; `tools/test_scene_gc.py` covers them without the game. |

### Stutters in the log

Always on (`runtime/nvn/slowframe.c`, `runtime/hle/slow_hooks.c`); they only write.

- `[scene] d01f1b`: the map's scene changed (battle backgrounds and the menu scenes loaded over the map don't replace
  it). In a battle, `d01f1b/battle-12`: the encounter number (10001 and up: the monster book).
- `[slow] frame N T ms in <scene>:` a slow frame, `(load)` within 2 s of a scene load, at most 20 a minute. `gpu wait`:
  waits for the GPU's fence (any thread); `screen wait`: waiting for the window's image (`vk_frame_begin`, its fence
  wait left out); `present`: inside `vkQueuePresentKHR`; `threads`: the three game threads that used most CPU since the
  previous frame. Disk reads, image creation, texture uploads, save commits and sound / video decoder opens appear when
  they take 5 ms or more.
- The threads' CPU times are read, and the `[slow]` line written, on a thread of the log's own: reading them on the
  frame's thread cost too much at times. So a `[slow]` line can come after lines logged just after its frame. With every
  core busy that thread may get there late: `threads (over N frames)` then covers N frames, and a slow frame still
  waiting when the next one comes is written without its threads.
- `[gc] N ms (who)`: a garbage collection: `automatic`, or asked for by the game (`leaving battle`, `leaving the map`,
  `building textures`, `changing language`), or the main thread's part of `Resources.UnloadUnusedAssets` (with who
  called it and how long after the call it was done; `the engine's own`: no call from the game).
- `[vk] ... level <scene> (... wait Nms, ... screen wait Nms, present Nms, acquire blocked N ...)`: per window of the fps
  line; `wait` is the GPU's fence, `acquire blocked` the frames that waited more than 30 ms for the window's image.
- `[window]`: the screen's refresh rate has three decimals (59.940 is not 60).

The game hooks behind them: entry hooks in the generated code (`tools/patches.py` `SMRPG_LOG_ENTRIES`, so the game code
has to be built again when they change) on `SceneManager.LoadSceneAsync` (`rt_log_scene`),
`BattleManager.setup_encounter` (`rt_log_battle`) and `Resources.UnloadUnusedAssets` (`rt_log_unload`), and
`hle_override` wrappers on IL2CPP's collector event handler and on the unload operation's main-thread part.

## Rendering (shared)

These work on both Metal and Vulkan unless noted.

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_RENDER_THREAD` | 0 | Translate and submit the game's command lists on the game's GPU thread instead of a separate render thread. |
| `LARECOMP_GPU_OVERLAP` | 0 / 1 | Let the CPU run a frame ahead of the GPU (on by default where supported). |
| `LARECOMP_OVERLAP_WATCH` | 0 | Turn off the page-write tracking that GPU overlap uses to catch the game rewriting memory the GPU still reads. |
| `LARECOMP_CHUNK_PASSES` | number | Submit a command buffer every N render passes (default 8; 0 = one per frame). |
| `LARECOMP_SYNC_SHADERS` | 1 | Compile shaders on first use and wait for them, instead of in the background (repeatable tests). |
| `LARECOMP_SHADER_PREP` | 0 / 1 | Run the shader preparation at boot (1: before the game's first frame). SMRPG: unset, it runs in the background at every boot from the player's own list (`cache/shader_seen.txt`) and code copies (`cache/shader_code/`); 0 turns it off. |
| `LARECOMP_SHADER_SEEN` | 0 | Don't keep the player's own shader list and code copies (nothing recorded, nothing prepared from them). |
| `LARECOMP_PREP_CHECK` | 1 | Log, for each pipeline the game had to build itself, how the closest prepared one differs from it. |
| `LARECOMP_NO_EDGE_FIX` | 1 | Turn off the present shader's edge replication (the game's own final image comes with its first row and last column half-blended with black; the outer samples then land on the second texel's centre). |
| `LARECOMP_SHOT_RAW` | 1 / 2 | With the shots: 1 writes the texture's exact contents (a raw copy, no re-render) next to the PNG; 2 writes only that, fast — how a debug frame's passes get dumped (`pass_NNN.raw`, plus a `[dumpr]` log line with the destination). |
| `LARECOMP_DEBUG_PASS_STRIDE` / `_FROM` / `_TO` | n | Of a debug frame's pass dumps, write only every n-th one, and only those in a range. |
| `LARECOMP_LOG_IPC` | 1 | Log every IPC message (type, service, the 16 payload words) as one line: ~53,000 lines a minute, the bulk of any log, so only with this set. |
| `LARECOMP_LOG_LMEM` | 1 | When a shader with local memory (LDL/STL) is translated, log its size in words (now the shader's own SPH decides it, not a fixed 256). |
| `LARECOMP_LMEM_FULL` | 1 | Give shaders their local memory at the old fixed 256 words whatever their SPH says. |
| `LARECOMP_SHADER_TOUR` | frames per spot | Warp through every warp spot so its shaders get compiled, then exit. |
| `LARECOMP_INTEGRATED` | 0 / 1 | Treat the GPU as dedicated (0) or integrated (1) when picking default video settings. |
| `LARECOMP_VRAM_MB` | MB | Treat the GPU as having that much video memory (the largest device-local heap): the one-time "Settings for a modest PC" question is for 4 GB or less, or an integrated GPU. |
| `LARECOMP_MODEST_PROMPT` | 0 / 1 | 1: ask that question anyway, a few seconds into the game (also in test runs, which never ask it otherwise, when it was answered before and when the settings are that light already); 0: never. |
| `LARECOMP_DYN_TEST` | number | Pin Dynamic resolution at this render height (units of 1080 lines). |
| `LARECOMP_GAME_DYNRES` | 1 | Turn the game's own dynamic resolution back on (it is off by default). |
| `LARECOMP_NO_SCALE` | 1 | Keep all render targets at the game's own size (no resolution scaling). |
| `LARECOMP_NO_FRAME_CLEAR` | 1 (Vulkan: 0 / 1) | Don't clear scene render targets at their first use each frame. On Vulkan the default is no clears on integrated GPUs. |
| `LARECOMP_TEX_FULLHASH` | 1 | Hash every texture in full each time instead of the faster partial checks. |
| `LARECOMP_ASTC_THREADS` | threads (1..8) | Total threads (including the calling one) used to decode ASTC textures to RGBA8, split by block rows. Default: logical cores minus 2, clamped to 1..8. `1` decodes on the calling thread alone, as before threading; textures under 4096 blocks always do. |
| `LARECOMP_NO_WIDESCREEN` | 1 | Turn the widescreen view off (16:9 framing everywhere). |
| `LARECOMP_WINDOW_BURST` | `frame[,count[,step]]` | (SMRPG, Vulkan) Save the window image of `count` frames in a row (16; up to 32; with `step`, every `step`th) from that frame to `build/burst_NN.png`, without holding the frames up: each is copied to a buffer in the frame's own commands and they are all written out after the last. For what only shows at full speed (flicker between frames), which a shot's wait for the GPU hides. |
| `LARECOMP_STEREO` | 0-4 | (SMRPG, Vulkan) Stereoscopic 3D whatever the setting says: 0 off, 1 side by side, 2 over-under, 3 LeiaSR display, 4 side by side at full width (each half a screen of its own). `LARECOMP_SHOT_AT` then also saves the right eye's image (`frame_N_R.png`). |
| `LARECOMP_STEREO_DEPTH` | 0-100 | (SMRPG) The "3D depth" setting for this run. |
| `LARECOMP_STEREO_CONV` | world units | (SMRPG) A fixed convergence at that distance from the camera (auto-convergence off). |
| `LARECOMP_STEREO_LOG` | 1 | (SMRPG) `[stereo]` lines: the depth grid and what the auto-convergence makes of it (every 30th), each camera cut, the camera matrices replaced (every 600 frames) and, in a debug frame, each one with its buffer and offset. |
| `LARECOMP_STEREO_NO_INV` | 1 | (SMRPG) Leave the inverse camera matrices as the game gives them: what a shader rebuilds from the depth buffer (a character's shadow decal) then lands where the single camera saw it. For comparison. |
| `LARECOMP_STEREO_FAIL_ALLOC` | n (from 1) | (SMRPG, Vulkan, tests) Pretend the n-th reservation of 3D fails (`stereo_fail_alloc` in `../runtime/nvn/stereo.c`, counted in call order over the undo log and bytes of `exec.c` and, in `vk_stereo_fork` of `textures.c`, the pair table, the forked backend and its image (`create_image` in its soft fork mode: an injected failure there means no fork, never a fatal error)). The game goes on in 2D and 3D stays off until the player chooses it again: a `[stereo] off: no memory for ...` line says which reservation it was. With 3D off nothing is counted. |
| `LARECOMP_FLICKER` | 1, or the frame to start at | (SMRPG, Vulkan) The flicker recorder (`vk_flicker.c`; `play-flicker.cmd` starts the game with it). Keeps the last 720 frames small (both eyes and the window, about 2 GB of memory) and looks for what changes for 1-4 frames and then comes back: `[flicker]` lines, and `build/flicker/NNN_*.png` (a row per frame: left eye, right eye, window) with a `.txt` of what was drawn differently in the bad frame. `ONE SIDE`: in one eye alone, the 3D's doing; in both alike it is often the game's own (a wipe, a flash). F8 saves the strongest of the last 3 seconds, weaker ones too. |
| `LARECOMP_LEIA_DIR` | absolute folder | (SMRPG, Windows) Where the LeiaSR runtime's DLLs are, before the folders its installers use. Only an absolute path counts (a relative one is ignored), so tests cannot point the game at a folder next to the executable by accident. |
| `LARECOMP_LEIA_TEST` | 1 | (SMRPG, Windows) The LeiaSR mode without the display's runtime: the shared images, Direct3D and the way back, with the left half of the window from the left eye and the right half from the right eye in place of the weave. |
| `LARECOMP_LEIA_CPU_WAIT` | 1 | (SMRPG, Windows) The LeiaSR mode with the CPU waiting for Vulkan before the weave and for Direct3D after it, as before the shared fence, instead of the fence the two share on the GPU. A `[leia]` line says which way it went, and why the fence was not used. For comparison. |
| `LARECOMP_LEIA_FAIL_AT` | woven frame | (SMRPG, Windows) Fail the weave of that woven frame (counted from 0, the frames the LeiaSR mode weaves) once: that frame goes out side by side and the mode stays on. For the shared-fence tests (with `LARECOMP_VK_VALIDATION=1`): the frame after it must not signal a fence value twice. |
| `LARECOMP_STEREO_COPY_TWICE` | 1 | (SMRPG, Vulkan) The right eye's run copies the game's vertex, index and uniform data again, instead of using the left eye's copies of what did not change in between. With `LARECOMP_VK_PROF`, the stats line counts the copies shared (`3D copies shared by the eyes`). For comparison. |
| `LARECOMP_WIDE_TEST` | ratio | Pretend the window has this shape, relative to 16:9 (e.g. `1.3125` for 21:9). |

## Metal

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_METAL_ARCHIVE` | 0 / 1 | Use a Metal binary archive for pipelines (off by default; off removes the archive). |
| `LARECOMP_SHADER_SALT` | text | Tag shader sources so Metal's disk cache misses, to measure cold compiles. |
| `LARECOMP_DISPLAY_SYNC` | 0 | Turn the layer's display sync off. |
| `LARECOMP_PRESENT_DEADLINE` | 0 | Present without the one-frame deadline. |
| `LARECOMP_MTL_COUNTER` | `cpu` | Give the game's GPU timing counters the host clock only. |
| `LARECOMP_SYNC_SUBMIT` | 1 | Wait for the GPU after each command list submit (old behaviour). |
| `LARECOMP_ASYNC_SHOTS` | `from,every,count` | Save game frames without stalling, to `build/aframes/`. |

## Vulkan

The per-GPU default switches are explained, with the GPUs they were tested on, in
[vulkan-gpu-defaults.md](vulkan-gpu-defaults.md). The log names each choice near the start (`[vk] ...` lines).

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_GPU` | index | Use this GPU (the index from the `[vk] gpu N:` log lines) instead of the first discrete one. |
| `LARECOMP_VK_VALIDATION` | 1 | Turn the Khronos validation layer on (it must be installed) and log its warnings and errors (first 500). |
| `LARECOMP_VK_VALIDATION_STOP` | 1 | As `LARECOMP_VK_VALIDATION`, and exit at the first validation error. |
| `LARECOMP_VK_PRESENT` | `mailbox`, `fifo`, `immediate` | Present mode (default mailbox, fifo with frame generation). |
| `LARECOMP_VK_STRUCTURE` | 0 / 1 | Structured shaders (no jump loop). Default on for Mali and Adreno. |
| `LARECOMP_VK_STATIC_STACKS` | 0 / 1 | Static branch stacks in shaders. Default follows `LARECOMP_VK_STRUCTURE`'s GPU default. |
| `LARECOMP_VK_PUSH_CB` | 0 / 1 | Hot constant buffer words as push constants. Default on for Mali and Adreno. |
| `LARECOMP_VK_INLINE_C1` | 0 / 1 | Inline constant buffer 1 into shaders. Default on for Mali and Adreno. |
| `LARECOMP_VK_SPLIT_BARRIER` | 0 / 1 | Split pass barriers. Default on for Mali. |
| `LARECOMP_VK_STACK_ARRAYS` | 0 / 1 | Shader branch stacks as arrays (1) or variables (0). Default variables on Intel, arrays elsewhere. |
| `LARECOMP_VK_PLACEHOLDER_COLOR` | 0 / 1 | Add a placeholder colour attachment to depth-only passes. Default on for Intel. |
| `LARECOMP_VK_EDS` | 0 | Create the device without the extended dynamic state feature (on wherever the driver has it: RADV 26.3.0-26.3.1 crashes in the first draw without it). |
| `LARECOMP_VK_HEAP_DMABUF` | 0 / 1 | Guest heap as one block of driver memory (Linux). Default on with RADV when the cached system memory heap holds the guest heap and a 2048 MB margin for the upload ring (5376 MB in all); below that, lazy chunks (where chunks can't be used, the block as before). =1 forces the block on any driver that can map it, =0 turns it off. The log says which and why, with the sizes (`[vk] heap as driver memory: ...`). |
| `LARECOMP_VK_NO_GMEM` | 1 | Don't bind the guest heap to shaders as storage buffers. |
| `LARECOMP_VK_GMEM_LAZY` | 0 / 1 | Import the heap to the GPU in chunks on demand. Default on where one import can't hold it, and with RADV without the driver's block. =1 also keeps the block away (unless `LARECOMP_VK_HEAP_DMABUF=1`); =0 never uses chunks, so the block is tried even in a small heap. |
| `LARECOMP_VK_NO_HOST_IMPORT` | 1 | Act as if the driver can't import host memory (tests the copy path on any GPU). |
| `LARECOMP_VK_RECORDER` | 0 / 1 | Record Vulkan commands on a separate thread. Default on, except on Mali. |
| `LARECOMP_VK_PIPELINE_BINARY` | 0 / 1 | Our own pipeline binaries cache. Default on for AMD drivers only. |
| `LARECOMP_VK_DYN_VERTEX` | 0 | Keep the vertex layout in each pipeline instead of dynamic vertex input. |
| `LARECOMP_VK_OPT_FS` | 0 / 1 | Run spirv-opt on fragment and compute shaders. Default on for Mali. |
| `LARECOMP_VK_NO_SPIRV_CACHE` | 1 | Don't use the SPIR-V disk cache. |
| `LARECOMP_VK_SHADER_STATS` | 0 / 1 | Log each pipeline's driver statistics (registers, spills). |
| `LARECOMP_VK_D24` | 0 | Use D32S8 instead of D24S8 depth. |
| `LARECOMP_VK_LEAN_USAGE` | 0 / 1 | Fewer image usage flags. Default on for integrated GPUs. |
| `LARECOMP_VK_SMAA_STENCIL` | 0 / 1 | Stencil-masked SMAA. Default on for integrated GPUs. |
| `LARECOMP_VK_RING_SYSMEM` | 1 | Put the upload ring in system memory (tests a GPU without resizable BAR). |
| `LARECOMP_VK_GPU_TIMER` | 0 | No GPU timer. Dynamic resolution then goes by frame times. |
| `LARECOMP_VK_COUNTER` | `cpu`, `frozen`, `legacy` | How the game's GPU timing counters are filled. |
| `LARECOMP_VK_PROF` | 1 | Log time per present stage. |
| `LARECOMP_VK_CODE_CONST_COPY` | 1 | (SMRPG) Copy the compiler constants stored after each shader's code with every submission, instead of keeping one copy per program in GPU memory. With `LARECOMP_VK_PROF`, the stats line counts them (`code constants kept`). For comparison. |
| `LARECOMP_GPUPROF_AT` | `frame,frame,...` | Log a GPU pass profile of those frames. |
| `LARECOMP_LOG_SKIPS` | 0 / 1 | Log skipped draws and dispatches and why. |
| `LARECOMP_VK_DEVLOST_TRACE` | 0 / 1 / 2 | The last GPU operations are always kept and dumped on a device lost; `2` also flushes after each pass/copy. |
| `LARECOMP_VK_SIM_DEVICE_LOST` | 1 | Test hook: pretend the submission lost the card (the log and fatal dialog of a real loss, issue #40). |
| `LARECOMP_WRITE_TRACKING` | 0 | Linux: turn off write tracking of guest memory. |

## Frame pacing and performance

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_PACE` | 0 | Turn the frame pacer off (it holds the game's 30 fps mode when frames don't fit 60). |
| `LARECOMP_SIM_SLOW_FRAME_MS` | ms | Sleep this long every frame after frame 2600, to simulate a slow machine. |
| `LARECOMP_CRT_FMA3` | `0` | Windows: the C library's math without the FMA instruction, as on a CPU without FMA. With the game code built for x86-64-v2 and `-DSIMD_EXACT_FMA`, each of the game's multiply-adds costs a software `fmaf`, as on Sandy or Ivy Bridge up to 0.66.0; without that define, as since 0.67.0, they go in double precision (runtime/simd_fp.h). |
| `LARECOMP_SLOW_FRAME_UNTIL` | frame | With `LARECOMP_SIM_SLOW_FRAME_MS`: stop at that frame (recovery tests). |
| `LARECOMP_SPIKE_MS` | ms | Stall the presenting thread this long every N frames. |
| `LARECOMP_SPIKE_EVERY` | frames | How often `LARECOMP_SPIKE_MS` stalls (default 60). |
| `LARECOMP_SPIKE_FROM` | frame | First frame for spikes (default 2700). |
| `LARECOMP_TICK_SCALE` | number | Scale the game's clock (default 1). |
| `LARECOMP_TICK_SCALE_FROM` | frame | With `LARECOMP_TICK_SCALE`: scale from that frame on (a fast clock during the boot leaves the game on its title movies). |
| `LARECOMP_BATTLE_FIX` | `0` | Battles as the game asks: one logic step per image at the FPS limit (the battle runs fast above 60 — the old behaviour, for comparison). |
| `LARECOMP_BATTLE_FPS` | `30` | The debug battle mode: vsync forced to 60 Hz in battle and two logic steps per image (as the game's own 30 fps debug mode). |
| `LARECOMP_BATTLE_TURNS` | `0` | (With `LARECOMP_BATTLE_60=0`.) The battle logic paced, but the characters' bone turns (head, upper body) counted once per image as the game does (they run fast above 60 — the old behaviour, for comparison). |
| `LARECOMP_LOG_TURNS` | `1` | A `[turn]` line for each finished bone turn in battle: its counts, the logic steps and ms it took (one step per count at any FPS limit). |
| `LARECOMP_BATTLE_TEST` | `<frame>:<encounter>,...` | (Tests, up to 16) at each frame (`Time.frameCount`) start that battle from the field with `FieldSystem.StartBattle(encounter id)`, as the game's own battle debug menus do but without their checks: any encounter in `data_tbl/encounter.tbl`, bosses too (e.g. 7-12 Mushroom Way's, 2006 its boss, 2007 Bandit's Way's boss, 2010 Kero Sewers'). It does not change the chapter, and a boss with a script needs a save of its chapter (Bundt 5, Valentina and Shelly 7, Smithy 8). A `[battle] test` line says how many were read and what was ignored. Seen: 2006 goes back to the field as usual; 2007, once won, throws in its field script (the field characters of its event are missing) and 2010 throws in its own battle event, both with or without the interpolation: test limits, not port bugs. |
| `LARECOMP_BATTLE_60` | `0` / `1` | Overrides the menu's "Battles above 60 FPS" (0: on, 1: off). On: battles at the FPS limit, as from 0.55.0 to 0.56.1 (the logic paced at 60 steps per second and drawn between its steps; parts of the battle still ran fast, issue #5). By default the vsync is at 60 Hz while a battle lasts, as on the console; `LARECOMP_BATTLE_TURNS`, `LARECOMP_BATTLE_INTERP` and `LARECOMP_LOG_INTERP` apply with it. The `[battle] ends` line counts the frames paced, and those without a step and with two or more (at 60 Hz, almost none: those with two are stalls caught up). |
| `LARECOMP_BATTLE_GATES` | `0` or letters | Battles above 60 FPS: which of the gates (since 0.57.0, `runtime/hle/battle_rate.c`) make what the game runs once per drawn frame go by logic step: `m` the command menus, `e` the events' check, `l` what follows another object, `f` the battle's flows (the coroutines that move it on between actions) (by default all four, `melf`; `0` none, as in 0.56.2). The `[battle] ends` line counts the calls each gate let through and skipped. |
| `LARECOMP_BATTLE_CLOCK60` | `0` | At the battle's 60 Hz vsync, pace the logic steps on the time Update runs at, as before 0.56.2 (a frame could get no step and the next two), instead of on the vsync's clock (one step per frame). |
| `LARECOMP_BATTLE_INTERP` | `0` | (With `LARECOMP_BATTLE_60=0`.) Above 60 FPS, what the battle logic moves (characters, effects, afterimages, camera) only moves on the images with a logic step, as before (no drawing between steps; the pacing back on the time Update runs at). |
| `LARECOMP_LOG_INTERP` | `1` | (With `LARECOMP_BATTLE_60=0`.) In battle above 60 FPS: an `[interp]` line per image (logic steps, how far towards the next one, the camera's and the characters' positions as the logic left them and as drawn) and a summary at the end of each battle. |
| `LARECOMP_MINIGAME_60` | `0` | Minigames and the world map at the FPS limit, as before 0.55.1 (they count frames: too fast above 60). By default the vsync is at 60 Hz while one runs; `[minigame]` lines log each start and end, and `[field]` the mode of the field's own time step. |
| `LARECOMP_MINIGAME_TEST` | `<frame>:<type>,<frame>` | (Tests) at the first frame (`Time.frameCount`) create that minigame through `MiniGameController.ProcessScriptCommand(type, 0)` (350: the quiz), and updates it every frame through `cmd_update_mini_game`, as the field event's minigame loop does, until at the second frame it clears `MiniGameController.Instance`, as its end does. While the test minigame runs it also takes player control away the field event's way (`cmd_player_lock`: `FieldSystem.IsPlayerLocked = 1`, released at the end frame), so the field player cannot move and overwrite the minigame walker's transform, as in real play. Nothing else runs a minigame created from a field save, so without this the instance is created but never updated. |
| `LARECOMP_DT_SITES` | `1` | In battle, every 10 s a `[dtsite]` line per place in the game's code that reads Unity's `deltaTime` or `unscaledDeltaTime` (its return address), inside a paced logic step or once per frame: how many reads and their average value. |
| `LARECOMP_ANIM_WAIT_HIDDEN` | `0` | A field script's wait for a character's motion (`cmd_set_motion` with "wait") keeps waiting while that character's animator is hidden or disabled, as the game does. By default it ends there (since 0.68.2-beta, runtime/hle/field_motion.c: issue #24, the soft lock above 60 FPS the first time you talk to the Chancellor); a `[field]` line logs the first 8 waits ended that way. |
| `LARECOMP_CAMERA_STEPS` | `0` | Field scripts' chains of camera moves as the game runs them, with a still frame at each joint (issue #29, the arrival at Bowser's castle). By default (runtime/hle/camera_steps.c) a move that another camera move follows is spread evenly over the frames the game takes for it, so the script's timing is the same (at most one frame behind over a chain when frame lengths vary); `[camera]` lines log the first 8. |
| `LARECOMP_LOG_JUMP` | `1` | With "Jump with the talk button" on: a `[field]` line each time A changes between jumping and talking, with why (someone in reach, the prompt, the pipe); while a minigame runs A does not jump, and the line is `[field] A is the minigame's`. |
| `LARECOMP_STEP_DT` | `0` | The battle's logic steps read Unity's frame time as it is, not 1/60 s (as before 0.57.0's second test), for comparison. |
| `LARECOMP_LOG_DT` | `1` | Once a second, a `[dt]` line: Unity's `Time.deltaTime` and `unscaledDeltaTime` averaged over the frames since the previous one, against the real time per frame. |
| `LARECOMP_SAMPLE` | file | (Windows) A sampling profiler: every `LARECOMP_SAMPLE_US` microseconds (default 1000) it pauses each thread of the process and notes the instruction it was at; every 5 s the file is written again: each thread's sample count, then `<thread> <module> <offset> <count>` lines (waits included: a thread blocked in the system shows there). `llvm-symbolizer --obj=<module>` takes the offset added to the module file's image base. Stopping logs a `[sampler]` line: the thread handles it opened, those it closed as their thread ended, and those it closed at the stop (the first is the sum of the other two). |
| `LARECOMP_SAMPLE_US` | microseconds | With `LARECOMP_SAMPLE`: the time between samples. |
| `LARECOMP_SHADOW_RES` | pixels | The size of the sun's shadow map (256 to 8192), whatever the "Shadow resolution" setting says; a `[shadow]` line logs each change of the shadow settings URP reads (size, distance, cascades, soft shadows). |
| `LARECOMP_SKIP_SHADOWMAP` | `1` | Nothing drawn into the sun's shadow map (the depth-only pass 2048 wide or more): no real-time shadows. |
| `LARECOMP_INTERP` | `on`, `off` (or `0`), `measure` | Override the frame generation setting. `measure` logs and matches without extra images. |
| `LARECOMP_INTERP_HZ` | Hz | Use this display refresh rate for frame generation instead of the one reported. |
| `LARECOMP_PCORE` | 0 | Linux / Windows: no pinning to performance cores. |
| `LARECOMP_PCORE_GUEST` | 0 | Linux: let game threads run on all cores. |
| `LARECOMP_THREAD_QOS` | 0 | macOS: don't raise game threads' QoS class. |

## Game-code build

The game code library is built from the player's own extracted game files (`make gen` and `make` in a source checkout,
the start screen's setup otherwise).

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_GAME_LIB` | file path | Load the game code library from this path first. |
| `LARECOMP_GEN` | file path | Code generator to use instead of the bundled `lasgen`. |
| `LARECOMP_CC` | file path | Compiler to use instead of the bundled zig. |
| `SMRPG_SETUP_ON_ARM` | 1 | (Windows) On a PC with an ARM processor, run the setup anyway instead of saying it can't be done yet. |
| `SMRPG_TEST_NATIVE_MACHINE` | `arm64`, `x64` | (Windows, tests) Take this as the PC's real processor, in the setup and in the log (`tools/test_arm_notice.py`). |

## Tool scripts

Read by scripts in `tools/`, not by the app.

| Variable | Values | What it does |
|---|---|---|
| `LARECOMP_ROMFS` | folder | The extracted game's romfs folder, for the Python tests that read game files (`test_field_regions.py`, `test_room_crossing.py`, `test_room_ledges.py`). |
| `LARECOMP_MIN_FREE_GB` | GB | `tools/game_slot.sh`: free memory to wait for before a test copy starts (default 10). |

Narrow one-off probes (memory dumps and watches at fixed addresses, single-shader skips, per-feature tuning, menu
screenshot helpers and extra trace switches) are left out here. They are documented in the comment where each one is
read.
