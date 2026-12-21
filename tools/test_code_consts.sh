#!/bin/bash
# Test of runtime/nvn/vulkan/code_consts.h (kept shader code constants: table + block allocator, no Vulkan).
# Usage: bash tools/test_code_consts.sh   (exit code is the test's)
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ -d /c/msys64/ucrt64/bin ] && export PATH="/c/msys64/ucrt64/bin:/c/msys64/usr/bin:$PATH"
EXE=""; [ -n "$WINDIR" ] && EXE=".exe"
OUT="$ROOT/build/test_code_consts"
mkdir -p "$OUT/tmp"
export TMPDIR="$OUT/tmp" TMP="$OUT/tmp" TEMP="$OUT/tmp"  # (clang's temp files: a writable folder even where /tmp is not)
clang -std=c11 -O2 -Wall -Wextra "$ROOT/tools/test_code_consts.c" -o "$OUT/test_code_consts$EXE"
"$OUT/test_code_consts$EXE"
