SMRPG Recomp @VERSION@ for Linux
================================

Super Mario RPG (Switch, 2023) recompiled for PC from your own copy of the game.

Setting up (once per version)
  ./AppRun --prepare --game=/path/to/your/extracted/copy
  (or SMRPG-Recomp-@VERSION@-Linux-x64.AppImage --prepare --game=...). The copy is the folder with exefs and romfs of
  Super Mario RPG 1.0.0 or 1.0.1. It is copied into the data folder (hard links when it is on the same drive) and the
  game code is built there for this PC's processor: from about 10 minutes to an hour, depending on the processor.
  RecompLauncher does this for you.

Playing
  ./AppRun --play (or the AppImage). The port's menu: Esc or F1 (video, sound, controls). With a controller: - and +
  together.

Where your files are
  Everything the game writes goes to $RECOMPLAUNCHER_DATA when RecompLauncher starts it, otherwise to
  $XDG_DATA_HOME/smrpg-recomp (~/.local/share/smrpg-recomp): extracted/ (your copy and the game code built from it),
  save/ (your saves), larecomp.ini (your settings), cache/ (shaders already prepared), lasrecomp.log, build.log.
  Nothing is written next to the program, so an update can replace this folder.

Updating
  RecompLauncher updates it. Otherwise the game tells you when a new version is out (outside RecompLauncher only): get
  the new AppImage or tarball and run --prepare again; your saves and settings stay. To switch to the other version of
  the game (1.0.1 where you had 1.0.0, or back), run --prepare --game= with your copy of that version: the copy in
  extracted/ is replaced and the game code is built again for it.

It needs glibc 2.35 or newer (Ubuntu 22.04, Fedora 36, Debian 12 and later), a Vulkan 1.3 driver and an x86-64 CPU.
AMD FSR, AMD frame generation and NVIDIA DLSS are Windows-only. Licenses: licenses/.
