#!/bin/sh
# tools/run_test.sh <seconds> <log> [VARIABLE=value ...]
# A test run that leaves any other open copy of the game alone (the one somebody is playing): at the end it closes only
# its own, by its Windows PID (before: taskkill by name, which closed them all). Its PID is the smrpg-recomp.exe that
# runs under this test's env (see below).
# Example: tools/run_test.sh 60 build/boot_X.log LARECOMP_NO_AUDIO=1 LARECOMP_INPUT="1300:A:8"
cd "$(dirname "$0")/.." || exit 1
secs=$1
log=$2
shift 2
running() { tasklist //FI "IMAGENAME eq smrpg-recomp.exe" //FO CSV //NH 2>/dev/null | grep -i smrpg-recomp; }
pids() { running | cut -d, -f2 | tr -d '"'; }
# With another copy open (also under the old name, lasrecomp.exe) it only starts with a separate data folder
# (LARECOMP_DATA_ROOT=... among the arguments: its own save/ and larecomp.ini): they share no saves or settings.
isolated=0
for a in "$@"; do case "$a" in LARECOMP_DATA_ROOT=?*) isolated=1 ;; esac; done
before=" $(pids | tr '\n' ' ') "
if [ $isolated = 0 ] && { [ -n "$(echo $before)" ] || tasklist //FI "IMAGENAME eq lasrecomp.exe" //NH 2>/dev/null | grep -qi lasrecomp; }; then
    echo "[test] the game is already open: not starting (with LARECOMP_DATA_ROOT=<separate folder>, it does)"
    exit 2
fi
if [ -d /ucrt64/bin ]; then export PATH="/ucrt64/bin:$PATH"; else export PATH="/c/msys64/ucrt64/bin:$PATH"; fi
env LARECOMP_FORCE_LAUNCHER=0 "$@" ./build/smrpg-recomp.exe --play extracted > "$log" 2>&1 &
pid=$!
# This test's copies: env's Windows PID (/proc/<pid>/winpid - the env.exe process, or the game itself once env has
# handed over to it) and every smrpg-recomp.exe under it. Matched by parent, never "the first new one": several tests
# run at once (agents in parallel) and one of them must never close another's copy, nor the one somebody is playing.
procs() {  # "pid parent" of each running copy (wmic is gone from current Windows 11: PowerShell)
    powershell -NoProfile -Command "Get-CimInstance Win32_Process -Filter \"Name='smrpg-recomp.exe'\" | ForEach-Object { '{0} {1}' -f \$_.ProcessId, \$_.ParentProcessId }" 2>/dev/null | tr -d '\r'
}
envwin=
winpid=
for i in $(seq 1 40); do
    [ -n "$envwin" ] || envwin=$(cat /proc/$pid/winpid 2>/dev/null)
    if [ -n "$envwin" ]; then
        winpid=$(procs | awk -v r="$envwin" '$1 == r || $2 == r { print $1; exit }')
        [ -n "$winpid" ] && break
    fi
    timeout 0.25 tail -f /dev/null
done
timeout "$secs" tail --pid="$pid" -f /dev/null
own=" $envwin $winpid "
# The copy and its tree (plat_exec restarts the program and waits: /T takes the child too); then what is left whose
# parent is one of ours (a restarted copy whose first process had already ended stayed and held the data folder: the
# next test hung at boot, ~100 lines in).
if [ -n "$winpid" ]; then taskkill //PID "$winpid" //T //F > /dev/null 2>&1; fi
for round in 1 2 3; do
    for line in $(procs | awk '{ print $1 ":" $2 }'); do
        c=${line%%:*}; par=${line#*:}
        case "$own" in *" $par "*) taskkill //PID "$c" //T //F > /dev/null 2>&1; own="$own$c " ;; esac
    done
done
# env itself ends with its child; if it doesn't, it's stopped too so that this script never hangs here
for i in 1 2 3 4 5 6 7 8; do kill -0 "$pid" 2>/dev/null || break; timeout 0.5 tail -f /dev/null; done
kill "$pid" 2>/dev/null
wait "$pid" 2>/dev/null
echo "[test] done (Windows PID ${winpid:-?}, under ${envwin:-?})"
