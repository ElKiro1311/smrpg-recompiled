# SMRPG Recomp: quick guide

**English** · [Español](GUIDE.es.md)

An unofficial static recompilation of Super Mario RPG (Switch, 1.0.0 and 1.0.1) for PC with Vulkan. It needs the files of your own
copy of the game, already extracted (the `exefs` and `romfs` folders), which are not in this repository. A fan project,
not affiliated with Nintendo or Square Enix; Super Mario RPG is a trademark of Nintendo.

## Installing (to play without the development environment)

`SMRPG-Recomp-Installer-<version>.exe` (from the GitHub release, or `make installer` → `build/dist/`): a window where you
choose **the folder of your extracted copy of the game** (the one with `exefs` and `romfs`, version 1.0.0 or 1.0.1; an
earlier installation works too; the folder just above it works as well) and the **installation folder**. When you press Install:

1. it checks your copy before touching anything (Super Mario RPG 1.0.0 or 1.0.1: the build ID of `exefs/main`, the title
   and the 1,934 RomFS files of that version by path and size) and puts it in the installation's `extracted/`: with hard links if it is on the
   same drive (no extra time or space) and, if not, copied;
2. it copies the program (the executable, its DLLs and `builder\`: **nothing from the game**);
3. it builds the game code **on your PC and inside the installer itself**, without opening other processes:
   `builder\builder.dll` carries the generator (in a bundled Python), clang and lld, translates the game's program to C
   and compiles it into `extracted/lasgame.dll` for that PC's processor (with AVX2 if it has it; without it, it works
   too); about 13 minutes with 16 threads before 0.71.4-beta, whose game code takes about a fifth longer to compile
   (an update that does not change the game code, seconds). Nothing else is needed besides 64-bit Windows 10 or 11 on
   an Intel or AMD processor: on a PC with an ARM processor (a Snapdragon, for example) the installer says that the game
   can't be set up there yet, and does nothing else (set it up on an Intel or AMD PC and copy the whole folder over);
4. it creates the shortcuts (desktop and Start menu) to `smrpg-recomp.exe --play`.

It asks for about 11 GB free (4 if the copy is on the same drive) and a path of at most 110 characters (the game does
not use long Windows paths). If it is interrupted, it resumes; installing over an earlier installation (with the game
closed; the installation itself works as the copy of the game) updates it without touching the saves (`save/`) or the
settings (`larecomp.ini`). To switch an installation to the other version of the game (1.0.1 where you had 1.0.0, or
back), install over it choosing your copy of that version: the installation's copy is replaced (the two versions are
never mixed) and the game code is built again for it; your saves stay (a 1.0.0 save loads in 1.0.1). Logs:
`install.log` and `build.log` in the folder.

The installer is in Spanish when Windows is, and in English otherwise (`--lang en|es` forces one).

To build the installer (from MSYS2 UCRT64, after `tools/setup_windows.ps1`):
- the `mingw-w64-ucrt-x86_64-clang`, `-lld` and `-llvm` packages of MSYS2 (tested with LLVM 23) and `make deps-windows`
  (the LGPL FFmpeg);
- the three AMD FSR DLLs (`amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll` and
  `amd_fidelityfx_framegeneration_vk.dll`) in `build/`, from `Kits/FidelityFX/signedbin/` in AMD's FidelityFX SDK
  (`third_party/amd-fsr/README.txt`);
- optionally, NVIDIA's Streamline SDK 2.14 unpacked in `../sdk-nvidia/sl`: `make installer WITH_STREAMLINE=1` (with
  `STREAMLINE=<its folder>` if the SDK is elsewhere) puts its signed DLLs from `bin/x64` in the installer, named
  `-with-NVIDIA-DLLs`, for whoever accepts NVIDIA's licenses (`third_party/nvidia-streamline/README.txt`); by default
  they stay out, as in the public releases;
- `build/lsfg/windows/lsfg.dll`: the code of [lsfg-vk-android](https://github.com/GameNative/lsfg-vk-android) (release
  branch, commit 437208a, with its submodules) in `../deps/src/lsfg-vk-android`, and `sh tools/lsfg/build.sh windows`;
- and `make installer`, which makes `build/gen-venv` with `py -3.12` (python.org's Python 3.12, for the build's own
  tools) and downloads and checks the MSYS2 packages of the Python that goes in the installer (3.14, with Capstone,
  Unicorn and lz4: `tools/installer/python_packages.txt`).

RecompLauncher's download is a portable zip instead (`SMRPG-Recomp-<version>-Windows-x64.zip`): `recomplauncher.json`
and the program as the installer leaves it, in `game\`, with `builder\prepare.exe` (the installer without the program
inside it). Its setup step is the program itself: `game\smrpg-recomp.exe --prepare --game=<your extracted copy>` runs
steps 1 and 3 in its own folder, without a window, writing its progress as `progress <0..1> <text>` lines (without
`--game`, from the copy already in `extracted\`; when this version already built it for that PC's processor, it just
says so). Opened by hand,
`builder\prepare.exe` shows the installer's window for that folder.

Testing the builder on its own: `tools/installer/test_builder.c`. Tests without a window:
`installer.exe --game G --dest D [--no-shortcuts] --auto --hidden` (exit code 0 = fine), `--copy-only`,
`--screenshot window.bmp`; `SMRPG_INSTALLER_SHORTCUTS=<folder>` leaves the shortcuts there.

## Playing

- Installed: the "SMRPG Recomp" shortcut. From the repository: `play.cmd` (with the controls explained inside the file).
- Menu: **Esc** or **F1** (also Home or Back + Start on a controller). Tabs: Controls, Video, Audio, Cheats, Quit. It is in
  Spanish when the game's language is Spanish (Spain or Latin America: Video > Game language) and in English otherwise.
- With the menu open the game waits, as the console does on HOME: picture, music, effects and the save's play time. It goes
  on where it was when you close it, and the key or button you close it with is not passed to the game. What you change
  still shows behind the menu (for some settings the game draws a few more frames). It does not wait while you are typing
  a name or while something is loading. To have the game go on behind the menu, as before, turn off Video > **Pause the
  game while this panel is open**. Turn it off to watch what a setting costs while the game moves.
- Menu > **Video**, the box on the right: at the top, what the game is using (CPU, GPU, RAM, SSD, VRAM; while it waits,
  the figures of the last second played, except RAM and VRAM, which go on being read); above the buttons, the impact of
  the selected setting on each of them (green, yellow, red, with figures); at the bottom, Save, Undo, Reset and Restart
  (with a controller: Down from the last row).
- Keys and buttons: Menu > **Controls** says what each one does (on the keyboard: W A S D move, K talk / confirm, J jump /
  cancel, L items, I specials, Enter game menu); "Configure controls" changes them. "Jump with the talk button"
  makes the talk button also jump when there is nothing to talk to or use - but not in a minigame, where the talk
  button belongs to the minigame. "Confirm in the game's menus", on "As on the controller", makes the bottom button the
  game's A (confirm) and the right one its B (back) in the game's menus, on the world map and in text boxes waiting for
  a press, with nothing changed on the field or in battle (nor with a Nintendo controller, which confirms on the right).
  B does not close every question with a choice (the inn's, for one): pick an answer there.

## If something looks wrong

The developer may ask you to add a line such as `LARECOMP_SOMETHING=1` to a file called `diagnostics.txt` in the
folder that has `lasrecomp.log`, normally the one with `smrpg-recomp.exe` (create the file with Notepad if it is not
there). Save it and start the game again. `lasrecomp.log` is the log to attach to your report.

## Cheats

Menu > **Cheats**. Every option is off by default, takes effect at once (the difficulty, from the next battle) and is
saved with the other settings. Turning an option off gives the game's own behaviour back. Some of them need the game
code built for this version (the first start after an update builds it again).

- **Difficulty: Enemy HP / Enemy attack / Enemy magic attack**: 50% to 300% in steps of 25 (100% is the game's own), from
  the next battle. The magic attack also counts for the enemies' healing spells. Some bosses with scripted phases never
  go below their own HP, and one of them stops at 3999.
- **Battle EXP / coins / Frog Coins**: x2, x3 or x4 on what a won battle gives (capped at 99,999 EXP and coins and 9,999
  Frog Coins; a battle that gives no Frog Coins still gives none).
- **Timing indicator always shown**, **Action commands always perfect** (while on, they are not counted in the save's
  action-command statistics), **Perfect hits only hit the target**.
- **An elite enemy in every battle** and **Always Lucky**: ordinary battles only.
- **Thought Peek panel**: in battle, the HP and weaknesses of the enemies you have already Thought Peeked.
- **Field speed x1.5**: normal walking only, in towns and dungeons.
- **No battles from touching enemies**: ordinary enemies only; story and boss fights, and fights that cannot be escaped,
  still start.
- **Signal Ring always on**: on maps with hidden chests, from the next time a map loads.

## Recommended settings (Video)

For a high refresh rate ultrawide monitor with HDR and a powerful GPU (tested: 3440x1440, RX 9070 XT):

| Setting | Value | Why |
| --- | --- | --- |
| Display mode | Borderless | Fills the monitor at its resolution without being exclusive full screen (instant Alt+Tab) |
| Widescreen | On (fill the screen) | On 21:9, more of the scene at the sides (nothing is stretched); it follows the window while running too |
| Widescreen movies | Fill the screen | Movies cover the 21:9 without stretching (they lose a little at the top and bottom); the title background stays in 16:9 with blurred sides |
| FPS limit | 240 (or the highest your monitor reaches: 150 on a 144 Hz one, 180 on a 165 Hz one); with frame generation, half of it (120) | Outside battles the game goes by time; battles, minigames and the world map run at 60, as on the console (parts of them count frames), and frame generation still works on them |
| Battles above 60 FPS | Off | Experimental: battles above 60 too, at the "Battle FPS limit", drawn smoothly between the console's 60 logic steps a second (the menus, the events, the flows between actions and what follows another object go by step as well). If anything in a battle looks too fast or too slow, turn it off |
| Battle FPS limit | 120 (180 on a 165 Hz monitor, 240 on a 240 Hz one) | Only with "Battles above 60 FPS": a multiple of 60, so that every logic step lasts the same number of frames |
| True black | On | Removes the greenish veil the game's color grading leaves on black (loading screens, the sides of movies, shadows) |
| Internal resolution | Match display | Measured at 3440x1440: 3.9 ms per frame; 4K, 7.6; 8K, 13.7 (without FSR) |
| Anti-aliasing | AMD FSR | FSR 4 on Radeon RX 9000 (FSR 3.1 on the rest). It works at the internal resolution: on an RX 9070 XT, FSR 4 costs 1.4 ms per frame at 3440x1440 and 3.1 ms at 2160p in 21:9 (from 240 to ~175 FPS); SMAA, next to nothing |
| FSR quality | Native (anti-aliasing) | The other modes draw with fewer pixels and upscale: for modest GPUs |
| Frame generation | Optional | A generated frame between every two: with the limit at 120, you see 240. A bit more latency |
| Supersampling | Off (or x2/x4 if the GPU has room to spare) | Can be combined with FSR |
| Sharpness | 2-4 | Final sharpening (AMD RCAS) |
| Anisotropic filtering | 16x | |
| Shadow resolution | 8192 | The game's 2048 leaves the shadows blurred (above all in battle); 8192 makes them sharp for 0.11 ms per frame on an RX 9070 XT (4096, the default: 0.03 ms) |
| HDR | On, if the monitor has it | |

AMD FSR needs, next to `build/smrpg-recomp.exe`, the DLLs of AMD's FSR SDK 2.4 (`amd_fidelityfx_loader_vk.dll`,
`amd_fidelityfx_upscaler_vk.dll`; for frame generation, also `amd_fidelityfx_framegeneration_vk.dll`): see
`third_party/amd-fsr/README.txt`.

**Frame generation** (Video > Image, with Anti-aliasing set to "AMD FSR"): between every two frames of the game AMD
presents one generated with the game's motion vectors (FG 4, a neural network, on Radeon RX 9000; FG 3.1 on the rest).
Smoother, in exchange for some latency. Best with the FPS limit at half the monitor's refresh rate (120 on a 240 Hz one)
and at least 60 game frames. It pauses while the menu is open; the FPS counter says what you see ("120 fps (240 with
generation)").

**Lossless Scaling frame generation** (Video > "Lossless Scaling frame generation"): uses the `Lossless.dll` of **your**
copy of Lossless Scaling from Steam (a paid program; it is looked for in the registry and in your Steam libraries). Neither
the repository nor the installer includes or downloads it; without it, the option stays off.

## Stereoscopic 3D

Video > Display > **3D** draws the game twice, from two cameras a little apart, one for each eye:

- **Side by side** and **Over-under**: both pictures in one frame, each squeezed to half, for a 3D television or
  projector set to that mode, which stretches them back.
- **Side by side (full width)**: for glasses and headsets that show each half of the screen as it is, without stretching
  it (in their 3D mode, a screen twice as wide: 3840×1200, say). Each half is a whole screen: the game takes its shape
  and resolution from it, and the menu, the FPS counter and the on-screen keyboard appear whole in both. The mouse
  works in either half. On an ordinary screen it shows two narrow pictures side by side.
- **LeiaSR display**: for glasses-free 3D displays that come with the LeiaSR software (Acer SpatialLabs, Samsung
  Odyssey 3D). It needs that software installed (LeiaSR, Acer SpatialLabs or Samsung Odyssey 3D Hub: its own files are
  used, none come with this program), the game in full screen on that display at its own resolution, and HDR off.
  If it was not the mode already when the program started, restart the game after choosing it. Without that software
  or such a display, the picture is side by side and the option's description says why. Its contributor tested it on a
  Samsung Odyssey 3D; we have not tested it on such a display. If the scene looks inside out, turn on "Swap eyes".

**3D depth** is how deep the picture is. **Auto-convergence** (on by default) keeps the nearest part of the scene at the
screen and the rest behind it, also when the camera moves or a cutscene changes shot, and spreads the cameras to fit small
scenes; off, the cameras are fixed and **Convergence** sets the distance that lands at the screen. **Swap eyes** is for a
display that shows the scene inside out. The game's own interface and this menu are at the screen's depth; the game's
movies are flat pictures.

In 3D everything is drawn twice: about twice the GPU time and twice the work of the thread that draws (measured on an
RTX 5090: 2.1 to 2.2 times and 1.9 times), and the render targets take twice the video memory. AMD FSR and NVIDIA DLSS
(SMAA is used instead) and frame generation do not work together with it.

## HD textures

For now, only from the repository (the installer does not include `hd-textures.cmd`). Dumped textures belong to the game:
don't share them.

1. Menu > Video > Image > **Dump textures**: On. Play for a while: each new texture is saved in `textures-dump/`.
2. Double-click **`hd-textures.cmd`**: it enlarges the dumped color textures with AI (Real-ESRGAN ncnn Vulkan,
   `realesrgan-ncnn-vulkan-*-windows.zip` from https://github.com/xinntao/Real-ESRGAN/releases, unzipped in the
   `realesrgan/` folder) and leaves them in `textures/` (x2; `hd-textures.cmd --scale 4` for x4, which takes more video
   memory).
3. **HD textures**: On (it is by default). The game uses the ones in `textures/` the next time it loads each texture.

You can also put them there by hand: any PNG in `textures/` whose name starts with the 16-digit hash of its dump, with the
same proportions and at least the same size.

## Mods

Mods that change the game's files (its RomFS: models, textures, text, sounds) work as they do on emulators. Put each
one in a folder of its own inside `mods/`:

- **Windows:** in the game's folder, next to `smrpg-recomp.exe` (if you moved the data folder on the start screen, the
  data folder's `mods\` is checked first, then the one next to `smrpg-recomp.exe`).
- **Linux (AppImage):** next to the `.AppImage` file (for example, `~/Games/mods/` next to
  `~/Games/SMRPG-Recomp.AppImage`). The data folder's `mods/` (`$RECOMPLAUNCHER_DATA/mods` under RecompLauncher,
  otherwise `$XDG_DATA_HOME/smrpg-recomp/mods`, `~/.local/share/smrpg-recomp/mods` by default) is checked first, then
  the one next to the `.AppImage`.
- **Linux (tar.xz):** next to the binary (`usr/bin/mods`), or in the data folder (checked first, then `usr/bin/mods`).

```
mods/
  My Mod/romfs/...                                       the mod's romfs folder
  Another Mod/0100BC0018138000/romfs/...                 as it comes for emulators: that works too
  _Off For Now/romfs/...                                 a name that starts with _ : off
```

- The game reads them when it starts: a file of the game with the same path is replaced by the mod's, and one the game
  doesn't have is added. Nothing is copied and your copy of the game is never changed: deleting the mod's folder undoes
  it.
- They go in alphabetical order: when two mods change the same file, the first one's is used. `lasrecomp.log` lists
  the folders checked (`[mods] checked: ...`) and what each mod did (its `[mods]` lines).
- A translation replaces the text of one of the game's languages (its tables in `Data\StreamingAssets\data_tbl\lang\`),
  and the game shows only the language it is set to: pick that one in **Video > Game language**. The port has the
  game's languages as the console has them, English (UK), Spanish (Latin America) and French (Canada) among them. When
  a mod's text is for another language than the one the game shows, its `[mods]` line says which one to pick.
- The mod's `romfs` folder is looked for up to three folders down (`<mod>\romfs`, `<mod>\0100BC0018138000\romfs`,
  `<mod>\atmosphere\contents\0100BC0018138000\romfs`); a folder named for another game's title ID is skipped.
- Only mods of the game's files: mods that patch the game's program (`exefs`, cheats) don't apply to the recompiled
  code. The port plays versions 1.0.0 and 1.0.1 of the game: a mod made for a later update may not match.
- Mods for the game: [GameBanana](https://gamebanana.com/games/18647). RecompLauncher can't install this kind of mod by
  itself yet: put them in `mods\` by hand.

## What is done

The game plays from start to finish in everything tested (movies, title screen, menus, exploring, battles, saving and
loading, areas from all over the map). The details of each version are in `CHANGELOG.txt`; the technical status, in
`STATUS.md`.
