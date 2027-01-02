SMRPG Recomp @VERSION@ for Linux
================================

Super Mario RPG (Switch, 2023) recompiled for PC from your own copy of the game.

Setting up (the first time)
  Double-click SMRPG-Recomp-@VERSION@-Linux-x64.AppImage (or AppRun, in the tarball's folder). If it doesn't start,
  the file isn't allowed to run yet: in its Properties > Permissions, tick "Allow executing file as program" (GNOME) or
  "Is executable" (KDE), or run chmod +x on it in a terminal.
  A window asks for your own extracted copy of the game: the folder with exefs and romfs inside (Super Mario RPG 1.0.0
  or 1.0.1). Choose it with "Choose folder...", type its path in the field and press "Use this folder", or drop the
  folder on the window. The window checks the copy, copies its files into the data folder (hard links when it is on the
  same drive; your copy is not changed) and builds the game code there for this PC: from about 15 minutes on a fast PC
  to 80-90 minutes on a Steam Deck. The largest files go first, so the bar moves slowly at first and speeds up later.
  When it is ready, the game starts by itself after 10 seconds (any key or button stops the countdown; then press Play).
  - Cancel, or closing the window, keeps what was done: "Go on", or the next start, goes on from there.
  - If something is wrong (another version of the game, an incomplete copy, not enough free space...), the window says
    why and offers "Try again" and "Choose another folder".
  - When the game is ready, "Add to applications menu" adds it to your desktop's applications menu (for you only). The
    entry starts the AppImage you last started the game from, so a newer AppImage takes it over once you start it.
  - The folder window comes from your desktop (xdg-desktop-portal, or zenity). On a desktop with neither, type the path.
  From a terminal it still works without the window: ./AppRun --prepare --game=/path/to/your/extracted/copy (or the
  AppImage with the same options). RecompLauncher does all this for you.

Playing
  Double-click the AppImage (or AppRun), or choose SMRPG Recomp in your applications menu if you added it. The port's
  menu: Esc or F1 (video, sound, controls). With a controller: - and + together.

Steam Deck
  In Desktop Mode it works as above. The setup window works with the controller (the d-pad, and A to press); to type
  the folder's path, Steam + X brings up the on-screen keyboard. Set the game up in Desktop Mode: in Game Mode the
  folder window may not come up (the path can still be typed).

Where your files are
  Everything the game writes goes to $RECOMPLAUNCHER_DATA when RecompLauncher starts it, otherwise to
  $XDG_DATA_HOME/smrpg-recomp (~/.local/share/smrpg-recomp): extracted/ (your copy and the game code built from it),
  save/ (your saves), larecomp.ini (your settings), cache/ (shaders already prepared), lasrecomp.log (the log, the
  setup's too). Nothing is written next to the program, so an update can replace this folder.

Updating
  RecompLauncher updates it. Otherwise the game tells you when a new version is out (outside RecompLauncher only):
  download the new AppImage or tarball and start it. If the new version needs the game code built again, the setup
  window comes up by itself and builds it from the copy already set up: nothing to choose. Your saves and settings
  stay. To switch to the other version of the game (1.0.1 where you had 1.0.0, or back), run --prepare --game= from a
  terminal with your copy of that version: the copy in extracted/ is replaced and the game code is built again for it.

Removing it
  Delete the AppImage (or the tarball's folder) and the data folder (your saves are in it: keep save/ if you want
  them). If you added the game to the applications menu, delete its entry too:
  ~/.local/share/applications/smrpg-recomp.desktop and ~/.local/share/icons/hicolor/512x512/apps/smrpg-recomp.png.
  With RecompLauncher, remove it from the launcher.

It needs glibc 2.35 or newer (Ubuntu 22.04, Fedora 36, Debian 12 and later), a Vulkan 1.3 driver and an x86-64 CPU
with AVX2 (Intel Haswell from 2013 or newer, AMD Zen or Excavator or newer; a Steam Deck has it).
AMD FSR, AMD frame generation and NVIDIA DLSS are Windows-only. Licenses: licenses/.
