#!/bin/sh
# Test of "Jump with the talk button" in a minigame (tools/test_field_jump.c): the real
# runtime/hle/field_jump.c and runtime/hle/minigame_rate.c, with the settings, the clock,
# smrpg_addr and the game's memory faked around them.
# usage: tools/test_field_jump.sh      (Windows / MSYS2 ucrt64; ends in 0 if every check passes)
set -e
cd "$(dirname "$0")/.."
OUT=build/test_field_jump
mkdir -p "$OUT/tmp"
# clang needs a writable temp dir: the inherited TMP/TEMP can point at a missing or unwritable
# directory (the checker runs with one), which fails every compile before any check runs.
WINTMP=""
if command -v cygpath >/dev/null 2>&1; then WINTMP=$(cygpath -w "$PWD/$OUT/tmp" 2>/dev/null) || WINTMP=""; fi
[ -n "$WINTMP" ] || WINTMP="$PWD/$OUT/tmp"
TMPDIR="$PWD/$OUT/tmp" TMP="$WINTMP" TEMP="$WINTMP" export TMPDIR TMP TEMP
CC=${CC:-clang}
$CC -O2 -w -Iruntime -D_FILE_OFFSET_BITS=64 tools/test_field_jump.c \
    runtime/hle/field_jump.c runtime/hle/minigame_rate.c runtime/log_redact.c -o "$OUT/test_field_jump"
"$OUT/test_field_jump" basic
LARECOMP_MINIGAME_60=0 "$OUT/test_field_jump" mg60off
