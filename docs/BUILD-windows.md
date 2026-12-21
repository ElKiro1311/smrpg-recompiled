# Building LAS Recomp on Windows (x86-64)

> **SMRPG Recomp:** this is LASRecomp's own document (Link's Awakening), kept as it is for reference. In this port, bugs
> go to [this repository's issues](https://github.com/ElKiro1311/smrpg-recompiled/issues) (never to peiikai/LASRecomp or its
> Discord); work happens on `main`; there are no `beta_<n>` branches, no randomizer and no `make dist`, and the executable
> is `smrpg-recomp.exe`. How to install and build: README.md and GUIDE.md.

Status: part of main. Builds and runs the game on Vulkan (with your own game files); `make dist` packages the
release zip.

## One-time setup
Run in PowerShell from the repo root:

    powershell -ExecutionPolicy Bypass -File tools\setup_windows.ps1

This installs MSYS2 (UCRT64: clang, lld, make, SDL3, FFmpeg, Vulkan loader + headers, shaderc, Vulkan Memory
Allocator, validation layers), Python 3.12 for the tools (`tools\venv`: unicorn, capstone, lz4) and the randomizer
(`third_party\LAS-Randomizer\venv`) and switches the clone to LF line endings.

UCRT64 is the environment we use and release with. CLANG64 also compiles and runs, per its contributor; we have
not tested it here. `play.cmd` picks the DLLs to match the build: `LARECOMP_MSYS_PREFIX=clang64` (or `ucrt64`)
overrides the choice; otherwise a CLANG64 shell (`MSYSTEM=CLANG64`) wins, then a CLANG64-only install, else UCRT64.

## Build
From an MSYS2 UCRT64 shell, or Git Bash with MSYS2 first on PATH (a CLANG64 shell also compiles, untested by us):

    export PATH="/c/msys64/ucrt64/bin:/c/msys64/usr/bin:$PATH"
    make gen        # once: recompile the game from extracted/exefs (your own game files; see the start screen)
    make -j         # -> build/lasrecomp.exe and the game code library build/lasgame.dll

Without `generated/` only the app is built: the start screen builds the game code itself when you set up the game
files (as for players), given the generator and the compiler (`make gen-helper`, `tools/fetch_zig.sh`).
`make runtime-objs` compiles the runtime only (quick check).

Run from a shell that has `C:\msys64\ucrt64\bin` on PATH (SDL3, FFmpeg, Vulkan, shaderc DLLs).

## Package
    make rando-helper   # the seed generator without Python (build/helper/rando-gen)
    make gen-helper     # the game code generator without Python (build/helper/lasgen)
    tools/fetch_zig.sh  # the compiler the start screen builds the game code with (build/zig)
    make dist           # -> build/dist/LAS Recomp-<version>-windows.zip (no game code inside)

The zip's `LAS Recomp/` folder holds `lasrecomp.exe` (icon from `docs/icon/icon.ico`, via windres),
`rando-gen/` and the MSYS2 DLLs. No installer: game files, saves, seeds and settings are kept next to the exe, so
the folder must be writable (the app says so and quits if it isn't, e.g. under Program Files). A source checkout
with `extracted/` in the starting folder keeps using that folder instead.

## Differences from macOS
- Guest window 0x70_0000_0000..0x73_2000_0000 is reserved with VirtualAlloc and committed per region
  (kernel regions, modules, HLE heap); stray first touches are committed by a vectored exception handler.
- AArch64 FP/SIMD instructions are lowered to C (`gen.py --simd=c`, the default on non-arm64 hosts) instead of
  inline-asm passthrough.
- Renderer: Vulkan (runtime/nvn/vulkan) instead of Metal; shaders are translated to GLSL and compiled with
  shaderc. macOS keeps Metal.
- Seed switches and "Title screen" reboot the game in place on both (runtime/main.c); the only re-exec left is
  the startup retry when the guest window is taken, which on Windows starts a new process and exits.

## Tests
- `tools/test_translate.sh`: shader translator fuzz (MSL output unchanged, GLSL compiles and validates).
- `tools/test_vk_pipelines.sh`: fuzzed shaders through the backend's compile/reflection into real pipelines.
- `LARECOMP_VK_VALIDATION=1` with `VK_ADD_LAYER_PATH` pointing at `C:\msys64\ucrt64\bin`: Khronos validation layer.
- Run test windows directly, not under MSYS `timeout` (it stalls the window).
