#!/bin/bash
# Threaded ASTC decode test: tools/test_astc_threads.c against runtime/nvn/astc.c.
# No network needed. Usage: tools/test_astc_threads.sh [--speed]
#   (default) correctness at LARECOMP_ASTC_THREADS=1,2,3,8 (byte-for-byte against a sequential
#             reference, guard zones checked), then two concurrent callers and 10000 small/medium
#             textures in a row. Ends with ALL PASS.
#   --speed   input MB/s for a 2048x2048 texture at 4x4, 6x6, 8x8 with 1, 2, 4, 8 threads,
#             plus the per-texture time (median microseconds) of a 4x4 decode of
#             256..8192 blocks with 1 and 8 threads, for sizing the small-texture cutoff:
#             each measure repeated 5 times, alternating the thread counts (and reversing the
#             order on odd rounds), best value kept.
# Windows: uses the MSYS2 ucrt64 clang in /c/msys64/ucrt64/bin, like test_astc.sh.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SEED="${ASTC_TEST_SEED:-1}"
[ -d /c/msys64/ucrt64/bin ] && export PATH="/c/msys64/ucrt64/bin:/c/msys64/usr/bin:$PATH"
EXE=""; [ -n "${WINDIR:-}" ] && EXE=".exe"
OUT="$ROOT/build/astc_threads_test"
mkdir -p "$OUT"
clang -std=c11 -O2 -Wall -Wextra -pthread -DASTC_POOL_STATS -c "$ROOT/runtime/nvn/astc.c" -o "$OUT/astc.o" || exit 1
clang -std=c11 -O2 -Wall -Wextra -pthread -DASTC_POOL_STATS -c "$ROOT/tools/test_astc_threads.c" -o "$OUT/test_astc_threads.o" || exit 1
clang -pthread "$OUT/test_astc_threads.o" "$OUT/astc.o" -o "$OUT/test_astc_threads$EXE" || exit 1
BIN="$OUT/test_astc_threads$EXE"

if [ "${1:-}" = "--speed" ]; then
    declare -A best
    sizes=("4 4" "6 6" "8 8")
    for rep in 1 2 3 4 5; do
        if [ $((rep % 2)) -eq 1 ]; then order=(1 2 4 8); else order=(8 4 2 1); fi
        for t in "${order[@]}"; do
            for bs in "${sizes[@]}"; do
                set -- $bs
                v=$(LARECOMP_ASTC_THREADS=$t "$BIN" bench "$1" "$2") || { echo "bench failed (threads=$t $1x$2)"; exit 1; }
                key="$t/$1x$2"
                cur=${best[$key]:-0}
                # keep the larger of cur and v (plain-text compare via awk, no bc needed)
                best[$key]=$(awk -v a="$cur" -v b="$v" 'BEGIN { print (b > a) ? b : a }')
            done
        done
    done
    printf "%-10s %10s %10s %10s\n" "threads" "4x4" "6x6" "8x8"
    for t in 1 2 4 8; do
        printf "%-10s %10s %10s %10s\n" "$t" "${best[$t/4x4]}" "${best[$t/6x6]}" "${best[$t/8x8]}"
    done
    echo "speed: MB/s of input blocks, 2048x2048, best of 5 interleaved rounds"
    # Per-texture time (median of 201 single decodes, microseconds) for 4x4 textures of
    # 256..8192 blocks, 1 vs 8 threads. 5 interleaved rounds, alternating order; smallest
    # median kept. The small-texture cutoff in astc.c belongs at the first size where the
    # 8-thread time is at least 20% under the 1-thread time (printed as "first >=20% win").
    declare -A best1 best8
    bsizes=(256 512 1024 2048 4096 8192)
    for rep in 1 2 3 4 5; do
        if [ $((rep % 2)) -eq 1 ]; then order=(1 8); else order=(8 1); fi
        for t in "${order[@]}"; do
            for n in "${bsizes[@]}"; do
                v=$(LARECOMP_ASTC_THREADS=$t "$BIN" bench1 "$n") || { echo "bench1 failed (threads=$t blocks=$n)"; exit 1; }
                if [ "$t" = 1 ]; then
                    cur=${best1[$n]:-0}
                    if [ "$cur" = 0 ] || awk -v a="$v" -v b="$cur" 'BEGIN { exit !(a < b) }'; then best1[$n]=$v; fi
                else
                    cur=${best8[$n]:-0}
                    if [ "$cur" = 0 ] || awk -v a="$v" -v b="$cur" 'BEGIN { exit !(a < b) }'; then best8[$n]=$v; fi
                fi
            done
        done
    done
    printf "%-10s %12s %12s\n" "blocks" "1 thread" "8 threads"
    for n in "${bsizes[@]}"; do
        printf "%-10s %12s %12s\n" "$n" "${best1[$n]}" "${best8[$n]}"
    done
    echo "threshold: median microseconds per 4x4 texture, best median of 5 interleaved rounds (in-binary median of 201)"
    for n in "${bsizes[@]}"; do
        if awk -v a="${best8[$n]}" -v b="${best1[$n]}" 'BEGIN { exit !(a <= 0.8 * b) }'; then
            echo "first >=20% win at $n blocks (8 threads vs 1)"
            break
        fi
    done
    exit 0
fi

fail=0
for t in 1 2 3 8; do
    echo "== check with LARECOMP_ASTC_THREADS=$t =="
    LARECOMP_ASTC_THREADS=$t "$BIN" check "$SEED" || fail=1
done
echo "== two concurrent callers (LARECOMP_ASTC_THREADS=8) =="
LARECOMP_ASTC_THREADS=8 "$BIN" conc "$SEED" || fail=1
echo "== 10000 small/medium textures in a row (LARECOMP_ASTC_THREADS=8) =="
LARECOMP_ASTC_THREADS=8 "$BIN" many "$SEED" || fail=1
echo "== worker entries: once per worker per job at most, 500x8192 blocks (LARECOMP_ASTC_THREADS=8) =="
LARECOMP_ASTC_THREADS=8 "$BIN" entries "$SEED" || fail=1
echo "== stall: worst single call with half the cores spinning (LARECOMP_ASTC_THREADS=8) =="
LARECOMP_ASTC_THREADS=8 "$BIN" stall "$SEED" || fail=1
if [ $fail = 0 ]; then echo "ALL PASS"; else echo "FAILURES"; exit 1; fi
