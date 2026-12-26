#!/bin/sh
# Test of "Confirm in the game's menus" (tools/test_menu_confirm.c): the real runtime/hle/input.c and
# runtime/hle/menu_confirm.c with an SDL virtual gamepad, and the settings, the bindings, the presented frame and the
# game's menu faked around them; then the real runtime/hle/game_menu.c over faked game memory (under other names, next
# to the fake). No game files; no window; physical controllers are left alone.
# usage: tools/test_menu_confirm.sh      (Windows / MSYS2 ucrt64; ends in 0 if every check passes)
set -e
cd "$(dirname "$0")/.."
OUT=build/test_menu_confirm
mkdir -p "$OUT/tmp"
# clang needs a writable temp dir: the inherited TMP/TEMP can point at a missing or unwritable
# directory (the checker runs with one), which fails every compile before any check runs.
WINTMP=""
if command -v cygpath >/dev/null 2>&1; then WINTMP=$(cygpath -w "$PWD/$OUT/tmp" 2>/dev/null) || WINTMP=""; fi
[ -n "$WINTMP" ] || WINTMP="$PWD/$OUT/tmp"
TMPDIR="$PWD/$OUT/tmp" TMP="$WINTMP" TEMP="$WINTMP" export TMPDIR TMP TEMP
# clang (and the SDL3 it links) lives in the MSYS2 ucrt64 toolchain, which a plain
# Git Bash PATH does not carry: add it when clang is not already reachable.
if [ -z "${CC:-}" ] && ! command -v clang >/dev/null 2>&1 && [ -x /c/msys64/ucrt64/bin/clang ]; then
    PATH="/c/msys64/ucrt64/bin:$PATH" export PATH
fi
CC=${CC:-clang}
# (-O2: input.c's functions the test never calls, and what only they use, are dropped)
FLAGS="-O2 -w -Iruntime -Iruntime/nvn -D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS -DWIN32_LEAN_AND_MEAN \
    -DNOMINMAX"
$CC $FLAGS -Drt_game_menu_poll=real_menu_poll -Drt_game_menu_current=real_menu_current \
    -Drt_game_menu_name=real_menu_name -c runtime/hle/game_menu.c -o "$OUT/game_menu.o"
$CC $FLAGS tools/test_menu_confirm.c runtime/hle/menu_confirm.c runtime/log_redact.c "$OUT/game_menu.o" -o "$OUT/test_menu_confirm" -lSDL3
unset LARECOMP_PAD_TYPE LARECOMP_INPUT
"$OUT/test_menu_confirm"
