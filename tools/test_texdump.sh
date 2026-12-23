#!/bin/bash
# Test of the texture dump (runtime/nvn/vulkan/texpack.c): the dump runs on a background thread, bounded
# queue, files whole or not at all, bounded wait at exit. Compiles texpack.c with the fakes around it
# (settings switches, data root, vk_save_png: the fakes in tools/test_texdump.c) and runs the scenarios in
# tools/test_texdump.c, each in its own data root under build/. Windows (MSYS2 UCRT64 clang): the
# queue cap and the exit wait are compiled in (LARECOMP_TEXDUMP_QUEUE_MB / _DRAIN_MS switches in
# texpack.c). Usage: bash tools/test_texdump.sh [build]
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ -d /c/msys64/ucrt64/bin ] && export PATH="/c/msys64/ucrt64/bin:/c/msys64/usr/bin:$PATH"
EXE=""; [ -n "$WINDIR" ] && EXE=".exe"
OUT="$ROOT/build/texdump_test"
mkdir -p "$OUT/obj" "$OUT/main" "$OUT/small" "$OUT/off" "$OUT/race" "$OUT/many" "$OUT/marks" "$OUT/bigquit" "$OUT/wlock"
# (native Windows paths for clang: MSYS paths are not understood by a native tool)
WROOT="$(echo "$ROOT" | cut -c2):/$(echo "$ROOT" | cut -c4-)"
WOUT="${WROOT}/build/texdump_test"
echo "build paths: ROOT=$ROOT WROOT=$WROOT" >&2

SDLINC=/c/msys64/ucrt64/include
if [ ! -d "$SDLINC" ]; then echo "SDL3 headers not found under $SDLINC (MSYS2 UCRT64)"; exit 1; fi
# texpack.c carries the game's own includes (runtime/nvn/vulkan/vk.h pulls Vulkan + VMA + nvn.h +
# maxwell/shader.h); give the compiler the same include paths the Makefile uses for the runtime. The
# fakes around texpack.c (settings switches, data root, vk_save_png) are in tools/test_texdump.c.
INCS="-I${WROOT}/runtime -I${WROOT}/runtime/nvn -I/c/msys64/ucrt64/include"
DEFS="-DSDL_MAIN_HANDLED -D_FILE_OFFSET_BITS=64 -D_POSIX_THREAD_SAFE_FUNCTIONS -D_CRT_RAND_S -DWIN32_LEAN_AND_MEAN -DNOMINMAX"

# the queue cap for the "small" scenario: smaller than two 1024x1024 textures (4 MiB each), so the
# second one overflows; the drain wait is short so the quit check is quick. The test hook
# (LARECOMP_TEXDUMP_TEST_HOOK) parks the dump thread before saving so the overflow cannot race it.
clang -std=c11 -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter $DEFS \
    -DLARECOMP_TEXDUMP_QUEUE_MB=6 -DLARECOMP_TEXDUMP_DRAIN_MS=400 -DLARECOMP_TEXDUMP_TEST_HOOK $INCS \
    -c "${WROOT}/runtime/nvn/vulkan/texpack.c" -o "${WOUT}/obj/texpack_small.o"
clang -std=c11 -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter $DEFS \
    -DLARECOMP_TEXDUMP_QUEUE_MB=512 -DLARECOMP_TEXDUMP_DRAIN_MS=3000 $INCS \
    -c "${WROOT}/runtime/nvn/vulkan/texpack.c" -o "${WOUT}/obj/texpack_main.o"
clang -std=c11 -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter $DEFS -I"${WROOT}/tools" $INCS \
    -c "${WROOT}/tools/test_texdump.c" -o "${WOUT}/obj/test.o"
clang -std=gnu11 -O2 -c "${WROOT}/runtime/log_redact.c" -o "${WOUT}/obj/log_redact.o"

clang "${WOUT}/obj/test.o" "${WOUT}/obj/log_redact.o" "${WOUT}/obj/texpack_main.o" -L/c/msys64/ucrt64/lib -lSDL3 -o "${WOUT}/test_texdump_main${EXE}"
clang "${WOUT}/obj/test.o" "${WOUT}/obj/log_redact.o" "${WOUT}/obj/texpack_small.o" -L/c/msys64/ucrt64/lib -lSDL3 -o "${WOUT}/test_texdump_small${EXE}"
clang "${WOUT}/obj/test.o" "${WOUT}/obj/log_redact.o" "${WOUT}/obj/texpack_main.o" -L/c/msys64/ucrt64/lib -lSDL3 -o "${WOUT}/test_texdump_off${EXE}"
clang "${WOUT}/obj/test.o" "${WOUT}/obj/log_redact.o" "${WOUT}/obj/texpack_main.o" -L/c/msys64/ucrt64/lib -lSDL3 -o "${WOUT}/test_texdump_race${EXE}"
clang "${WOUT}/obj/test.o" "${WOUT}/obj/log_redact.o" "${WOUT}/obj/texpack_main.o" -L/c/msys64/ucrt64/lib -lSDL3 -o "${WOUT}/test_texdump_many${EXE}"
clang "${WOUT}/obj/test.o" "${WOUT}/obj/log_redact.o" "${WOUT}/obj/texpack_main.o" -L/c/msys64/ucrt64/lib -lSDL3 -o "${WOUT}/test_texdump_marks${EXE}"
clang "${WOUT}/obj/test.o" "${WOUT}/obj/log_redact.o" "${WOUT}/obj/texpack_main.o" -L/c/msys64/ucrt64/lib -lSDL3 -o "${WOUT}/test_texdump_bigquit${EXE}"
[ "${1:-}" = build ] && exit 0

fail=0
run() {  # $1 = exe, $2 = scenario, $3 = data root, $4 = dump on/off
    echo "== $2 (dump $4) =="
    TEXDUMP_TESTROOT="$3" TEXDUMP_DUMP="$4" "$1" "$2" "$3" || fail=1
}

# (main: 40 big textures, duplicate, quit with pending work; small: overflow then next load; off: nothing)
rm -rf "$OUT/main" "$OUT/small" "$OUT/off" "$OUT/race" "$OUT/many" "$OUT/marks" "$OUT/bigquit" "$OUT/wlock"
mkdir -p "$OUT/main" "$OUT/small" "$OUT/off" "$OUT/race" "$OUT/many" "$OUT/marks" "$OUT/bigquit" "$OUT/wlock"
run "$OUT/test_texdump_main$EXE" main "$OUT/main" 1
run "$OUT/test_texdump_small$EXE" small "$OUT/small" 1
run "$OUT/test_texdump_off$EXE" off "$OUT/off" 0
run "$OUT/test_texdump_race$EXE" race "$OUT/race" 1
run "$OUT/test_texdump_many$EXE" many "$OUT/many" 1
run "$OUT/test_texdump_marks$EXE" marks "$OUT/marks" 1
run "$OUT/test_texdump_bigquit$EXE" bigquit "$OUT/bigquit" 1
# (wlock: same small/hook build as "small": the dump thread parks inside its write, write lock held)
run "$OUT/test_texdump_small$EXE" wlock "$OUT/wlock" 1

[ $fail = 0 ] && echo "ALL PASS" || { echo "FAILURES"; exit 1; }
