SMRPG Recomp @VERSION@
=====================================

Super Mario RPG (Switch, 2023) recompiled for PC from your own copy of the game.

Playing
  The "SMRPG Recomp" shortcut (desktop or Start menu), or smrpg-recomp.exe --play in this folder.
  The port's menu: Esc or F1 (video, sound, controls). With a controller: - and + together.

What is in this folder
  extracted\       the files of your copy of the game and the game code built on your PC (lasgame.dll)
  save\            your saves              larecomp.ini   your settings        cache\   the shaders already prepared
  builder\, gamelib-src\: what the installer uses to build the game code on your PC, inside its own process (the
                   generator in a bundled Python, and clang and lld): there is nothing else to install.
                   builder\prepare.exe is the installer without the program inside it: it builds the game code
                   again in this folder (RecompLauncher runs it through smrpg-recomp.exe --prepare)
  mods\           mods of the game's files, if you add any (below)
  licenses\        the licenses of everything that comes with the program

Updating
  When a new version is out, the game tells you as it starts (in the menu: "Update now" or "Later", and "Don't show
  this again until the next update"). Update now downloads the new installer (checked against the release's SHA-256),
  closes the game and updates this folder with the copy of the game it already has. By hand: close the game, run the
  new installer and choose this same folder both as the installation and as the copy of the game (the one it already
  has, extracted\, works). Your saves and settings stay, and only what changed is compiled again. (Installed by
  RecompLauncher, it is RecompLauncher that updates it: the game doesn't check.)
  To play the other version of the game (1.0.1 where you have 1.0.0, or back): run the installer and choose this
  folder as the installation and your copy of that version as the copy of the game. The copy in extracted\ is
  replaced and the game code is built again for it; your saves and settings stay.

Mods
  Mods of the game's files (RomFS), as they come for emulators: each in a folder of its own inside mods\, with the
  mod's romfs folder in it (mods\<mod>\romfs\... or mods\<mod>\0100BC0018138000\romfs\...). The game reads them when
  it starts, without copying or changing your copy of the game; a folder whose name starts with _ is off, and
  lasrecomp.log says what each one changed.

Uninstalling
  Copy save\ first if you want to keep your saves. Then delete this folder and the shortcuts.

If something goes wrong
  install.log (the installer), build.log (building the game code) and lasrecomp.log (the game).

It needs 64-bit Windows 10 or 11 and a graphics card with Vulkan 1.3. The game code is built for this PC's processor:
with AVX2 (Intel since 2013, AMD since 2015) it runs as intended; without AVX2 it works too, more slowly. If you take
this folder to a PC with another processor, run the installer there again.

Legal notice
  A fan project, not affiliated with or endorsed by Nintendo or Square Enix. Super Mario RPG and Mario are trademarks of
  Nintendo; the game is © Nintendo / SQUARE ENIX. The installer and the program contain nothing of the game: its code
  and data come from your copy. Don't share this folder (extracted\ and any dumped textures belong to the game).
