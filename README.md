# SMRPG Recomp

**English** · [Español](README.es.md)

An unofficial port of **Super Mario RPG** (Nintendo Switch, 2023, versions 1.0.0 and 1.0.1) to **Windows** and **Linux** (beta)
through static recompilation: the game's program is translated to C, compiled for your PC's processor and runs on top of the
[LASRecomp](https://github.com/peiikai/LASRecomp) runtime (system services, kernel and NVN → Vulkan).

The **Android** port has its own repository and releases:
[**smrpg-recompiled-android**](https://github.com/ElKiro1311/smrpg-recompiled-android).

> **Legal notice.** This is a non-profit fan project, **not affiliated with or endorsed by Nintendo or Square Enix**.
> *Super Mario RPG* and *Mario* are trademarks of Nintendo; the game is © Nintendo / SQUARE ENIX. Neither this
> repository nor its releases contain any of the game's files, code, graphics, music or text. To play you need the files
> of **your own copy** of the game, already extracted (the `exefs` and `romfs` folders of version 1.0.0 or 1.0.1); there are no
> instructions here on how to obtain them. Don't share your installation or any textures the game dumps: they belong to
> the game.

## Status

It plays from start to finish in everything tested: movies, title screen, menus, exploring, battles, saving and loading,
and areas from all over the map. Ultrawide (21:9 and wider), internal resolutions up to 8K, HDR, up to 240 FPS,
AMD FSR 4 / 3.1 / 2.3 with frame generation, stereoscopic 3D (side by side, also at full width, over-under, LeiaSR displays), HD textures,
and menus in English and Spanish.

The current version is a beta. What changed in each one: [`CHANGELOG.txt`](CHANGELOG.txt).

## Playing

Download `SMRPG-Recomp-Installer-<version>.exe` from the
[latest release](https://github.com/ElKiro1311/smrpg-recompiled/releases/latest). In its window you choose the folder
with your extracted copy of the game (the one with `exefs` and `romfs`; the folder just above it works too) and where to install. The installer checks that
it is a complete copy of version 1.0.0 or 1.0.1, puts it into the installation (with hard links if it is on the same drive, so it takes
no extra space) and builds the game's code there: about 15 minutes on a fast PC, longer on older ones (the largest files
go first, so the bar speeds up later). It needs 64-bit Windows 10 or 11 and a graphics card
with Vulkan 1.3. AMD Radeon R9 200/300 series cards and older ones don't work on Windows: their last driver stops at
Vulkan 1.2.

Guide, controls and recommended settings: [`GUIDE.md`](GUIDE.md).

Or install it with [RecompLauncher](https://recomplauncher.com): it downloads the release's portable zip (the program
itself, no installer), asks for the same extracted folder, runs the same setup without a window
(`smrpg-recomp.exe --prepare`) and keeps your saves backed up. It never asks for keys or packaged copies (`.xci`/`.nsp`).
If you downloaded the game manually from GitHub and add it to RecompLauncher, choose the top folder (not `game/`); if it does not offer the update, install the latest release from the launcher.

On **Linux** (beta; glibc 2.35 or newer, Vulkan 1.3, x86-64 with AVX2): download `SMRPG-Recomp-<version>-Linux-x64.AppImage`
(or the `.tar.xz` of the same folder and its `AppRun`) and double-click it. The first time, a window asks for your
extracted copy of the game (the folder with `exefs` and `romfs`), checks it and builds the game's code on your PC (from
about 15 minutes on a fast PC to 80-90 minutes on a Steam Deck; the largest files go first, so the bar moves slowly at
first and speeds up later), and the game starts. If the double click doesn't start it, allow the file to run as a
program in its Properties. Steam Deck, updating and removing it: [`README-linux.txt`](tools/linux/README-linux.txt).
RecompLauncher sets it up for you. Your files go to `~/.local/share/smrpg-recomp` (`$RECOMPLAUNCHER_DATA` under
RecompLauncher). AMD FSR, AMD frame generation and NVIDIA DLSS are Windows-only.

Mods of the game's files (RomFS) work as they come for emulators: each in a folder of its own inside `mods/`, next to
`smrpg-recomp.exe` (or the `.AppImage` on Linux). See [Mods](GUIDE.md#mods) in the guide.

<a href="https://recomplauncher.com/game/smrpg-recompiled"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

Lossless Scaling frame generation (Menu > Video) uses the `Lossless.dll` of **your** copy of Lossless Scaling (a paid
program on Steam): neither the repository nor the installer includes or downloads it.

## Building

On Windows, with MSYS2 UCRT64: [`GUIDE.md`](GUIDE.md) and [`docs/BUILD-windows.md`](docs/BUILD-windows.md). The extracted
game goes in `extracted/` (or a link to that folder); `make gen` translates its code to C and `make -j8` builds
`build/smrpg-recomp.exe` and `build/lasgame.dll`. The paths of tools outside the repository go in your own `local.env`,
which git ignores: see [`local.env.example`](local.env.example). Technical status and how it is tested:
[`STATUS.md`](STATUS.md).

On Linux: `tools/linux/appimage.sh x86_64` builds the AppImage and the tarball in Ubuntu 22.04 containers (Docker or
Podman; `tools/linux/`). The macOS parts, `make app`/`dmg`, LASRecomp's own `docs/linux.md`, the Link's Awakening
randomizer (`tools/rando`, `third_party/LAS-Randomizer`) and `tools/shot.sh`, `frames.sh` and `run.sh` come from LASRecomp
and are not used. The port starts from LASRecomp 579fdad: compare with that commit to see what it adds.

## Bugs and suggestions

Open an [issue here](https://github.com/ElKiro1311/smrpg-recompiled/issues) and attach `lasrecomp.log` from the game's
folder. Please don't report them to LASRecomp: this port isn't theirs.

## Credits and licenses

- [LASRecomp](https://github.com/peiikai/LASRecomp), by Peiikai and contributors (MIT): the recompiler, the runtime and
  the renderer. Its original README is in [`docs/README-LASRecomp.md`](docs/README-LASRecomp.md).
- [nxnative](https://github.com/seedds/nxnative), a reference for how this game behaves.
- NVIDIA Streamline SDK (MIT) for NVIDIA DLSS, DLSS Frame Generation and Reflex on GeForce RTX cards: the support is
  built in, but the releases don't include NVIDIA's DLLs, which are under NVIDIA's own licenses: it works in an
  installer built with NVIDIA's SDK by whoever accepts those licenses
  ([`third_party/nvidia-streamline`](third_party/nvidia-streamline)).
- AMD FidelityFX SDK (FSR and frame generation; its DLLs go apart: [`third_party/amd-fsr`](third_party/amd-fsr)), Vulkan
  Memory Allocator, Dear ImGui, SMAA, [lsfg-vk-android](https://github.com/GameNative/lsfg-vk-android) (Lossless Scaling
  frame generation) and what the installer distributes (SDL3, FFmpeg LGPL, Opus, shaderc, LLVM/clang/lld, Python,
  Capstone, Unicorn…): each with its own license, in `third_party/` and in the installation's `licenses\` folder. The
  installer is a GPL 2 program, as Unicorn runs inside it: the source code of all its parts is in it or attached to each
  release (`licenses\SOURCES.txt` says where).
- The code of LASRecomp and of this port is under the MIT license in [`LICENSE`](LICENSE). That license does not cover
  Super Mario RPG or anything else of Nintendo's, nor what is in `third_party/`, which keeps its own license.
