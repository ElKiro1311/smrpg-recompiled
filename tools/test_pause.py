#!/usr/bin/env python3
"""Tests of the game waiting while the settings panel is open (runtime/pause.c). Opens the game (hidden, muted), so it is
not part of the automatic checks. Needs build/smrpg-recomp.exe, the player's own extracted game and a save.

  python tools/test_pause.py --game <extracted game folder> --save <folder with SMR_Save_Ver0011000> [--lib lasgame.dll]
         [--launcher <module with lanza(cmd, cwd=, env=, salida=)>] [--lock <folder taken while the game runs>]
         [--cache <shader cache to copy>] [--out build/test_pause] [walk battle sound cycles]

The panel's pause is off by default: every run turns it on (menu_pause = 1), and the case "off" back off.
Each case runs the game twice, without the panel and with it, and compares them:
  walk    walking with the stick held, the panel open 10 s in the middle: the same pictures at the same frames
  battle  the panel open 10 s in the middle of an attack: the battle goes on as without it
  sound   what reaches the audio device: nothing while the panel is open, and no sound lost or repeated
  cycles  opened and closed 30 times in a row: it goes on, and neither memory nor threads grow
  figures the panel's meter still shows the last second played while the game waits (against LARECOMP_LOG_PERF
          without the panel)
  cleanup the panel opens as a battle ends and as a map is left, when the game cleans its memory (docs/
          debug-hooks.md, LARECOMP_GC_PLAIN): it goes on and ends on the same frame as without the panel
Exit code 0: all of them passed.
"""
import argparse
import ctypes
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BOOT = "450:A:8,750:A:8,1050:A:8,1350:A:8"  # title, the save, into the game


def take_lock(path, wait=1800):
    if not path:
        return
    end = time.time() + wait
    while True:
        try:
            os.mkdir(path)
            return
        except FileExistsError:
            if time.time() - os.path.getmtime(path) > 900:  # left by a run that died
                try:
                    os.rmdir(path)
                except OSError:
                    pass
                continue
        if time.time() > end:
            sys.exit("the game is taken by another run")
        time.sleep(3)


def drop_lock(path):
    if path:
        try:
            os.rmdir(path)
        except OSError:
            pass


def make_save(source, dest, place):
    """A copy of the save with Mario in `place`; the original is not touched."""
    shutil.copytree(source, dest)
    if not place:
        return
    p = os.path.join(dest, "SMR_Save_Ver0011000")
    with open(p, "rb") as f:
        text = f.read().decode("utf-16-le")
    body = text.rstrip("\x00")
    d = json.loads(body)
    d["_respawn_floor_name"] = place
    with open(p, "wb") as f:
        f.write(json.dumps(d, ensure_ascii=False, separators=(",", ":")).encode("utf-16-le")
                + b"\x00\x00" * (len(text) - len(body)))


def usage(pid):
    """(CPU seconds, private MB, threads) of a process; Windows only."""
    if os.name != "nt":
        return 0.0, 0.0, 0
    from ctypes import wintypes as w
    k, ps = ctypes.WinDLL("kernel32"), ctypes.WinDLL("psapi")
    k.OpenProcess.restype = w.HANDLE
    h = k.OpenProcess(0x1000 | 0x10, False, pid)
    if not h:
        return 0.0, 0.0, 0

    class Mem(ctypes.Structure):
        _fields_ = [("cb", w.DWORD), ("faults", w.DWORD)] + [(n, ctypes.c_size_t) for n in
                    ("peak_ws", "ws", "a", "b", "c", "d", "pagefile", "peak_pagefile", "private")]
    t = [w.FILETIME() for _ in range(4)]
    k.GetProcessTimes(w.HANDLE(h), *[ctypes.byref(x) for x in t])
    cpu = sum((x.dwHighDateTime << 32 | x.dwLowDateTime) for x in t[2:]) / 1e7
    m = Mem()
    m.cb = ctypes.sizeof(m)
    ps.GetProcessMemoryInfo(w.HANDLE(h), ctypes.byref(m), m.cb)
    k.CloseHandle(w.HANDLE(h))
    return cpu, m.private / 1048576.0, 0


class Plain:
    """The launcher when none is given: a plain process (the game hides its own window, LARECOMP_HIDDEN)."""
    @staticmethod
    def lanza(cmd, cwd=None, env=None, salida=None):
        p = subprocess.Popen(cmd, cwd=cwd, env=dict(env, SDL_AUDIO_DRIVER="dummy"), stdout=salida, stderr=salida)
        p.mata = p.kill
        return p


def run(a, name, place=None, inputs="", pause="", shots=(), env=None, frames=0, limit=2400, settings="", watch=None):
    """One run of the game, until the frames of `shots` are saved and frame `frames` was presented. Returns
    dict(dir, log, shots: {frame: path}, samples: [(seconds, cpu_s, mb, last log line)])."""
    base = os.path.join(a.out, name)
    if os.path.exists(base):
        shutil.rmtree(base)
    data = os.path.join(a.out, "data")
    frame_dir = os.path.join(data, "build", "frames")
    os.makedirs(frame_dir, exist_ok=True)
    if a.cache and not os.path.exists(os.path.join(data, "cache")):
        shutil.copytree(a.cache, os.path.join(data, "cache"))
    os.makedirs(os.path.join(base, "shots"))
    make_save(a.save, os.path.join(base, "save", "save_0"), place)
    ini = os.path.join(base, "settings.ini")
    with open(ini, "w", encoding="utf-8", newline="\n") as f:
        # (the pause is off by default: these runs turn it on; a later line in `settings` wins)
        f.write("fps_limit = 60\nlanguage = en\nvolume = 1.00\nshader_wait = 1\nmenu_pause = 1\n" + settings)
    e = {k: v for k, v in os.environ.items() if not k.startswith(("LARECOMP_", "LASRECOMP_")) and k != "RECOMPLAUNCHER"}
    e.update({"LARECOMP_DATA_ROOT": data, "LARECOMP_SAVE_DIR": os.path.join(base, "save"), "LARECOMP_SETTINGS": ini,
              "LARECOMP_HIDDEN": "1", "LARECOMP_NO_AUDIO": "1", "LARECOMP_NO_MOVIE_AUDIO": "1",
              "LARECOMP_NO_UPDATE_CHECK": "1", "LARECOMP_NO_LAUNCHER": "1", "LARECOMP_FORCE_LAUNCHER": "0",
              "LARECOMP_WINDOW": "1280x720", "LARECOMP_INPUT": BOOT + ("," + inputs if inputs else "")})
    if os.name == "nt" and os.path.isdir(r"C:\msys64\ucrt64\bin"):
        e["PATH"] = r"C:\msys64\ucrt64\bin;" + e.get("PATH", "")
    if a.lib:
        e["LARECOMP_GAME_LIB"] = a.lib
    if pause:
        e["LARECOMP_PAUSE_TEST"] = pause
    if shots:
        e["LARECOMP_SHOT_AT"] = ",".join(str(x) for x in sorted(shots))
    if env:
        e.update(env)
    last = max(list(shots) + [frames])
    if frames:  # (the last picture of all: it says the run got there)
        e["LARECOMP_SHOT_AT"] = ",".join(str(x) for x in sorted(set(list(shots) + [last])))
    for f in os.listdir(frame_dir):
        if f.endswith(".png"):
            os.unlink(os.path.join(frame_dir, f))
    log_path = os.path.join(base, "game.log")
    want = len(set(list(shots) + [last]))
    samples, p, why = [], None, "time ran out"
    take_lock(a.lock)
    t0 = time.time()
    try:
        with open(log_path, "wb") as log:
            p = a.launcher.lanza([a.exe, "--play", a.game], cwd=data, env=e, salida=log)
            while time.time() - t0 < limit:
                time.sleep(1)
                if a.lock and os.path.isdir(a.lock):
                    os.utime(a.lock)
                if p.poll() is not None:
                    why = "the game closed by itself (code %s)" % p.poll()
                    break
                cpu, mb, _ = usage(p.pid)
                samples.append((time.time() - t0, cpu, mb, read(log_path).count("[pause] the game goes on")))
                if watch:
                    watch(p, samples)
                saved = [f for f in os.listdir(frame_dir) if f.endswith(".png")]
                if len(saved) >= want or "frame_%05d.png" % last in saved:  # (saved in order: none comes after)
                    time.sleep(2)
                    saved = [f for f in os.listdir(frame_dir) if f.endswith(".png")]
                    why = "done" if len(saved) >= want else "a picture is missing"
                    break
            p.mata()
            p.wait(20)
    finally:
        if p is not None and p.poll() is None:
            p.mata()
        drop_lock(a.lock)
    time.sleep(1)
    got = {}
    for f in os.listdir(frame_dir):
        m = re.match(r"frame_(\d+)\.png$", f)
        if m:
            got[int(m.group(1))] = os.path.join(base, "shots", f)
            shutil.move(os.path.join(frame_dir, f), got[int(m.group(1))])
    png = os.path.join(data, "build")
    for f in os.listdir(png):  # (the panel's own pictures, LARECOMP_PAUSE_TEST's)
        if f.endswith(".png"):
            shutil.move(os.path.join(png, f), os.path.join(base, "shots", f))
    print("  run %-16s %s in %ds, %d picture(s)" % (name, why, time.time() - t0, len(got)), flush=True)
    return {"dir": base, "log": read(log_path), "shots": got, "samples": samples, "why": why}


def read(path):
    with open(path, "rb") as f:
        return f.read().decode("utf-8", "replace")


def difference(a, b):
    """Mean absolute difference (0..255) of two pictures, and the share of pixels that differ by more than 24."""
    from PIL import Image, ImageChops
    x, y = Image.open(a).convert("RGB"), Image.open(b).convert("RGB")
    if x.size != y.size:
        return 255.0, 1.0
    d = ImageChops.difference(x, y).convert("L").histogram()
    n = float(sum(d))
    return sum(i * c for i, c in enumerate(d)) / n, sum(d[25:]) / n


failures = []


def check(ok, text):
    print("  %s %s" % ("ok  " if ok else "FAIL", text), flush=True)
    if not ok:
        failures.append(text)


# ---- the cases
def waited(r, times):
    check(r["why"] == "done", "the run got to its last frame (%s)" % r["why"])
    n = r["log"].count("[pause] the game goes on")
    check(n == times, "the game waited %d time(s) (%d expected)" % (n, times))


def unseen(log, scale=1.0):
    """Seconds that passed and the game never saw, by its own clock (LARECOMP_LOG_DT's [dt] lines): for each line, the
    real time of its frames less what their Time.unscaledDeltaTime add up to. (Not the first line: its first frame's
    delta is from the boot.) `scale`: LARECOMP_TICK_SCALE, from the line where the deltas show it (TICK_SCALE_FROM)."""
    total, fast = 0.0, False
    for n, real, udt in re.findall(r"\[dt\] (\d+) frames in [\d.]+ s: real ([\d.]+) ms a frame, deltaTime [\d.]+ ms, "
                                   r"unscaledDeltaTime ([\d.]+) ms", log)[1:]:
        fast = fast or float(udt) > 3 * float(real)
        total += int(n) * (float(real) - float(udt) / (scale if fast else 1.0)) / 1000.0
    return total


def time_stood(control, panel, seconds, scale=1.0):
    a, b = unseen(control["log"], scale), unseen(panel["log"], scale)
    check(abs((b - a) - seconds) < 0.15 * seconds,
          "the game's own clock missed %.1f s more with the panel than without it (%.0f s of waits)" % (b - a, seconds))


def in_field(log):
    """No video left playing at the run's end: a boot that stays on the title screen shows its movies."""
    return log.rfind("[movie] decoder created") <= log.rfind("[movie] decoder video stopped")


def case_walk(a):
    # Mario walks with the stick held (a short way down the path: no enemy, and no map exit, whose load takes what the PC
    # takes; there is one just up the path); the panel is open 10 s half way. Once in the field the game's clock runs 20 times faster, so that every
    # frame lasts Unity's longest frame time: the same walk by frames at whatever speed the PC manages. Two runs without
    # the panel say how much two equal runs differ (the camera and the wind aren't the same from one to the next): the
    # run with the panel must be as close to one of them as they are to each other.
    env = {"LARECOMP_TICK_SCALE": "20", "LARECOMP_TICK_SCALE_FROM": "1650", "LARECOMP_LOG_DT": "1"}
    r = {}
    for name, pause in (("walk-control", ""), ("walk-again", ""), ("walk-panel", "1798:10000:F1:walk-panel")):
        r[name] = run(a, name, place="d02out", inputs="1796:STICK_225:5", pause=pause, env=env,
                      shots=[1790, 1797, 1798, 1830, 1860])
    control, again, panel = r["walk-control"], r["walk-again"], r["walk-panel"]
    waited(panel, 1)
    if any(x["why"] != "done" for x in r.values()):
        return
    check(in_field(control["log"]), "no video was playing: the walk was in the game, not on the title screen")
    moved = difference(control["shots"][1790], control["shots"][1830])[1]
    check(moved > 0.10, "he walked: %.1f%% of the picture changed" % (100 * moved))
    stands = difference(control["shots"][1830], control["shots"][1860])[1]  # (a load would change it all)
    check(stands < 0.10, "and then stands on the same map: %.1f%% of the picture changes while he stands" % (100 * stands))
    for f in (1798, 1830, 1860):  # (1798: the first picture after closing, half way along the walk)
        noise = difference(control["shots"][f], again["shots"][f])[1]
        apart = min(difference(x["shots"][f], panel["shots"][f])[1] for x in (control, again))
        check(apart < noise + 0.05, "frame %d as without the panel: %.1f%% of the picture differs (%.1f%% between two "
              "runs without it)" % (f, 100 * apart, 100 * noise))
    time_stood(control, panel, 10, scale=20)


def case_battle(a):
    # a battle on Mushroom Way with A pressed every 45 frames (attacks, their timed hits, the guards) and four waits of
    # 10 s along it: on the enemy's blow (2300), twice during Mario's attack before a press (2440, 2480) and with the
    # button half way down (2507); the battle is over around frame 2600.
    # Two questions, each with its runs:
    # - the same battle with the same presses? Only where a drawn frame is always one logic step (LARECOMP_BATTLE_FIX=0):
    #   at the players' pacing a hitch of the PC adds steps, the presses land elsewhere in the battle and its dice roll
    #   otherwise, with or without the panel. Two runs without the panel, one with it: the same pictures, the same end.
    # - at the players' pacing, is the step count left as it was? Each frame after a wait must have its one step, and the
    #   first one must come one vsync after the last one before it, on the game's clock. No pictures near the waits there:
    #   saving one holds a frame up. Then once with "Battles above 60 FPS" on.
    presses = ",".join("%d:A:6" % f for f in range(2100, 3100, 45))
    stops = [2300, 2440, 2480, 2507]
    after = [p + d for p in stops for d in (0, 1, 20, 45)] + [3150]
    # (p - 1: the last picture before the panel opens; p: the first after it closes)
    shots = sorted(set([f - 1 for f in stops] + after))
    pause = ";".join("%d:10000:F1:stop-%d" % (f, f) for f in stops)
    r = {}
    for name, stop, env in (("battle-control", "", {"LARECOMP_BATTLE_FIX": "0"}),
                            ("battle-again", "", {"LARECOMP_BATTLE_FIX": "0"}),
                            ("battle-panel", pause, {"LARECOMP_BATTLE_FIX": "0"}),
                            ("battle-paced", pause, {"LARECOMP_BATTLE_60": "1"}),
                            ("battle-above60", pause, {"LARECOMP_BATTLE_60": "0"})):
        r[name] = run(a, name, place="d02out", inputs=presses, pause=stop,
                      shots=[3150] if name in ("battle-paced", "battle-above60") else shots,
                      env=dict({"LARECOMP_BATTLE_TEST": "1700:7", "LARECOMP_LOG_DT": "1"}, **env))
    control, again, panel = r["battle-control"], r["battle-again"], r["battle-panel"]
    for name in ("battle-panel", "battle-paced", "battle-above60"):
        waited(r[name], len(stops))
    if any(x["why"] != "done" for x in r.values()):
        return
    check(all("[battle] starts" in x["log"] for x in r.values()), "a battle started in every run")
    compared = 0
    for f in sorted(set(after)):
        noise = difference(control["shots"][f], again["shots"][f])[1]
        apart = min(difference(x["shots"][f], panel["shots"][f])[1] for x in (control, again))
        if noise >= 0.03:
            print("  --   frame %d: the two runs without the panel already differ (%.1f%%); with it: %.1f%%"
                  % (f, 100 * noise, 100 * apart))
            continue
        compared += 1  # (a fighter in another place is only 1 or 2 %% of the picture)
        check(apart < noise + 0.007, "frame %d as without the panel: %.1f%% of the picture differs (%.1f%% between two "
              "runs without it)" % (f, 100 * apart, 100 * noise))
    check(compared >= 8, "%d pictures could be compared" % compared)
    time_stood(control, panel, 10 * len(stops))
    ends = {}
    for name, x in r.items():
        end = re.search(r"\[battle\] ends \(frame (\d+), \d+ ms, (\d+) logic steps", x["log"])
        ends[name] = end.group(1) if end else None
        print("  %s: %s" % (name, "the battle ends at frame %s" % end.group(1) if end
                            else "the battle goes on at the last picture"))
    check(ends["battle-control"] is not None and ends["battle-panel"] in (ends["battle-control"], ends["battle-again"]),
          "with the panel the battle ends on the same frame as without it: every press did the same")
    found = re.findall(r"\[battle\] after the panel: (\d+) logic step\(s\), ([\d.]+) ms", r["battle-paced"]["log"])
    steps = [int(n) for n, _ in found]
    check(len(steps) == 4 * len(stops) and 0 not in steps and sum(n > 1 for n in steps) <= 1,
          "at the players' pacing, one logic step on each frame after a wait: %s" % " ".join(map(str, steps)))
    firsts = [float(ms) for _, ms in found[0::4]]
    check(len(firsts) == len(stops) and all(12.5 < ms < 20.8 for ms in firsts),
          "and the first one a vsync (16.7 ms) after the last one before the wait: %s ms" % " ".join(map(str, firsts)))


def tap(path):
    """LARECOMP_AUDIO_TAP's records: (seconds, mono samples) per callback."""
    import numpy as np
    out = []
    with open(path, "rb") as f:
        data = f.read()
    at = 0
    while at + 16 <= len(data):
        ns, frames, channels = struct.unpack_from("<QII", data, at)
        at += 16
        x = np.frombuffer(data, "<f4", min(frames * channels, (len(data) - at) // 4), at)
        at += frames * channels * 4
        out.append((ns / 1e9, x[:len(x) - len(x) % channels].reshape(-1, channels).mean(axis=1)))
    return out


def where(stream, piece, near, reach=3 * 48000):
    """(offset of `piece` in `stream` near sample `near`, how much alike: 0..1)."""
    import numpy as np
    lo, hi = max(0, near - reach), min(len(stream), near + reach + len(piece))
    s = stream[lo:hi].astype(np.float64)
    q = piece.astype(np.float64)
    n = 1
    while n < len(s) + len(q):
        n *= 2
    c = np.fft.irfft(np.fft.rfft(s, n) * np.conj(np.fft.rfft(q, n)), n)[:len(s) - len(q) + 1]
    e = np.concatenate(([0.0], np.cumsum(s * s)))
    norm = np.sqrt(np.maximum(e[len(q):] - e[:-len(q)], 1e-12) * max((q * q).sum(), 1e-12))
    c = c / norm
    i = int(np.argmax(c))
    return lo + i, float(c[i])


def starved(x):
    """The samples of `x` outside its stretches of exact silence (2 ms or more): what the device got when the game
    hadn't given it anything in time. It happens with and without the panel on a busy PC, and isn't the music moving."""
    import numpy as np
    d = np.diff(np.concatenate(([0], (np.abs(x) < 1e-7).view(np.int8), [0])))
    keep = np.ones(len(x), bool)
    for start, end in zip(np.where(d == 1)[0], np.where(d == -1)[0]):
        if end - start >= 96:
            keep[start:end] = False
    return keep


def shift_of(reference, x, start):
    """How far (in samples) the second of `x` from `start` is from the same music in `reference`: the middle value over
    its tenths of a second that are found there, and how many were. Tenth by tenth: on a busy PC each run starves at
    different moments, so the shift drifts a little and a longer piece no longer matches as a whole."""
    found = []
    for at in range(start, start + 10 * 4800, 4800):
        piece = x[at:at + 4800] if at >= 0 else x[:0]
        if len(piece) == 4800 and abs(piece).max() > 1e-3:
            i, alike = where(reference, piece, at, 12 * 48000)
            if alike > 0.8:
                found.append(i - at)
    return (sorted(found)[len(found) // 2] if found else 0), len(found)


def case_sound(a):
    import numpy as np
    frame, seconds, last = 1800, 8, 2300
    got = {}
    for name, pause in (("sound-control", ""), ("sound-panel", "%d:%d" % (frame, seconds * 1000))):
        path = os.path.join(a.out, name + ".raw")
        for f in (path, path + ".out"):
            if os.path.exists(f):
                os.unlink(f)
        run(a, name, pause=pause, frames=last, env={"LARECOMP_NO_AUDIO": "0", "LARECOMP_AUDIO_TAP": path})
        # (this game plays through audout, tapped to <path>.out; audren's output would be in <path>)
        got[name] = next((x for x in (tap(f) for f in (path + ".out", path) if os.path.exists(f)) if x), [])
    control, panel = got["sound-control"], got["sound-panel"]
    check(bool(control) and bool(panel), "the game's sound was recorded (%d / %d pieces)" % (len(control), len(panel)))
    if not (control and panel):
        return
    # the longest stretch with nothing sent to the device: from the end of one piece to the next one with sound
    best, end, cut, total, heard = 0.0, None, 0, 0, 0
    for t0, x in panel:
        if np.abs(x).max(initial=0) > 1e-4:
            if end is not None and t0 - end > best:
                best, cut = t0 - end, heard
            end = t0 + len(x) / 48000.0
            heard = total + len(x)
        total += len(x)
    check(best >= seconds - 1, "nothing reaches the device while the panel is open: %.1f s of silence (%d s open)"
          % (best, seconds))
    one = np.concatenate([x for _, x in control])
    two = np.concatenate([x for _, x in panel])
    # nothing clicks at either side of the wait: the sound fades out and back in
    jumps = np.abs(np.diff(two))
    step = jumps[max(cut - 4800, 0):cut + 4800].max(initial=0)
    check(step <= 1.5 * np.percentile(jumps, 99.99), "no click where it stops and goes on (largest step %.3f, in the "
          "whole run %.3f)" % (step, np.percentile(jumps, 99.99)))
    k = starved(one), starved(two)
    cut = int(k[1][:cut].sum())
    print("  silence because the game didn't keep up: %.2f s without the panel, %.2f s with it (its wait apart)"
          % ((~k[0]).sum() / 48000.0, (~k[1]).sum() / 48000.0))
    one, two = one[k[0]], two[k[1]]
    # the second before the wait and the second after it, found in the run without the panel: the same shift for both
    # means nothing was lost or repeated
    (p, found_p), (q, found_q) = shift_of(one, two, cut - 4800 - 48000), shift_of(one, two, cut)
    moved = q - p
    check(found_p >= 3 and found_q >= 3 and abs(moved) < 48 * 120,
          "the music goes on where it was (%.0f ms apart, at most 120; %d and %d tenths of a second found)"
          % (moved / 48.0, found_p, found_q))
    for n in (0.5, 1.0, 2.0):  # no stretch heard before the wait is heard again after it
        k = int(n * 48000)
        again = where(two[:cut], two[cut:cut + 9600], cut - k, 4800)
        print("  the sound after the wait against %.1f s before it: alike %.2f" % (n, again[1]))


def case_cycles(a):
    frames = [1800 + 20 * i for i in range(30)]
    r = run(a, "cycles", pause=";".join("%d:400" % f for f in frames), frames=2500)
    waited = r["log"].count("[pause] the game goes on")
    check(waited == 30, "opened and closed 30 times: the game waited %d times and went on" % waited)
    check(r["why"] == "done", "and reached frame 2500 (%s)" % r["why"])
    early = [mb for _, _, mb, n in r["samples"] if 1 <= n <= 8]
    late = [mb for _, _, mb, n in r["samples"] if n >= 30]
    if early and late:
        check(late[-1] - early[0] < 200, "memory: %.0f MB after the first times, %.0f MB at the end" % (early[0], late[-1]))
    elif os.name == "nt":
        check(False, "memory was sampled")


def case_quit(a):
    r = run(a, "quit", pause="1800:3000:quit", frames=2000)
    check(r["why"] == "the game closed by itself (code 0)" and "window closed" in r["log"] and "[crash]" not in r["log"],
          "closed with the panel open: %s" % r["why"])


def case_away(a):
    r = run(a, "away", pause="1800:2000:away", frames=2100)
    waited(r, 1)


def case_long(a):
    # ten minutes with the panel open: no more memory, and less processor than playing
    paused = []  # (seconds, CPU seconds, MB) while the game waits
    playing = []

    def watch(p, samples):
        log = read(os.path.join(a.out, "long", "game.log"))
        t, cpu, mb, gone = samples[-1]
        if "[pause] the game waits" not in log:
            if t > 20:
                playing.append((t, cpu, mb))
        elif not gone:
            paused.append((t, cpu, mb))

    r = run(a, "long", pause="1800:600000:F1:long", frames=2100, limit=3000, watch=watch)
    waited(r, 1)
    if len(playing) < 3 or len(paused) < 500:
        check(False, "processor and memory were sampled (%d / %d times)" % (len(playing), len(paused)))
        return
    a0, a1, b0, b1 = playing[0], playing[-1], paused[10], paused[-10]
    used, waiting = (a1[1] - a0[1]) / (a1[0] - a0[0]), (b1[1] - b0[1]) / (b1[0] - b0[0])
    check(waiting < used, "processor: %.2f cores playing, %.2f waiting" % (used, waiting))
    check(b1[2] - b0[2] < 100, "memory: %.0f MB at the start of the wait, %.0f MB after ten minutes" % (b0[2], b1[2]))


def case_off(a):
    # the checkbox off: the game never waits, and the choice is still there in the settings file
    r = run(a, "off", pause="1800:2000", frames=2100, settings="menu_pause = 0\n")
    check(r["why"] == "done" and "[pause] test: F1" in r["log"], "the panel opened and closed (%s)" % r["why"])
    check("[pause] the game waits" not in r["log"], "with the checkbox off the game does not wait")
    ini = read(os.path.join(r["dir"], "settings.ini"))
    check("menu_pause = 0" in ini, "and it stays off in the settings file")


PERF = (r"cpu ([\d.]+)% gpu ([\d.]+)% ([\d.]+) ms/frame ram ([\d.]+) GB disk ([\d.]+) MB/s "
        r"vram ([\d.]+)/([\d.]+) GB")


def median(xs):
    xs = sorted(xs)
    return xs[len(xs) // 2] if xs else 0.0


def case_figures(a):
    # the meter of the Video tab (AHORA/NOW) while the game waits: the "[pause] the game waits" line carries the five
    # figures of the last second played; they must match a run without the panel (LARECOMP_LOG_PERF=1) standing in the
    # same place: CPU and GPU within 10 points, RAM within 300 MB, and none of them zero except the disk
    # (LARECOMP_LOG_PERF only without the panel: it measures while the game plays, and would fill the panel's meter
    # in the other run, hiding a meter that has nothing of its own to show)
    control = run(a, "figures-control", place="d02out", env={"LARECOMP_LOG_PERF": "1"}, frames=2100)
    panel = run(a, "figures-panel", place="d02out", pause="1800:10000:F1:figures-panel", frames=2100)
    waited(panel, 1)
    perf = [(int(f), float(cpu), float(gpu), float(ram), float(vram)) for f, cpu, gpu, _, ram, _, vram, _ in
            re.findall(r"\[perf\] frame (\d+) [\d.]+ fps " + PERF, control["log"])]
    near = [x for x in perf if x[0] >= 1700]
    m = re.search(r"\[pause\] the game waits at frame 1800 " + PERF, panel["log"])
    check(bool(near), "the run without the panel logged its figures (%d near the wait)" % len(near))
    check(m is not None, "the wait line carries the five figures")
    if not (near and m):
        return
    cpu, gpu, ms, ram, disk, vram = (float(m.group(i)) for i in range(1, 7))
    print("  figures at the wait: cpu %.1f%% gpu %.1f%% (%.2f ms) ram %.2f GB disk %.1f MB/s vram %.2f GB; "
          "without the panel: cpu %.1f%% gpu %.1f%% ram %.2f GB vram %.2f GB"
          % (cpu, gpu, ms, ram, disk, vram, median([x[1] for x in near]), median([x[2] for x in near]),
             median([x[3] for x in near]), median([x[4] for x in near])))
    check(cpu > 0 and gpu > 0 and ram > 0 and vram > 0,
          "none of CPU, GPU, RAM or VRAM is zero while the game waits (the disk may be)")
    check(abs(cpu - median([x[1] for x in near])) < 10,
          "CPU as without the panel (%.1f%% against %.1f%%)" % (cpu, median([x[1] for x in near])))
    check(abs(gpu - median([x[2] for x in near])) < 10,
          "GPU as without the panel (%.1f%% against %.1f%%)" % (gpu, median([x[2] for x in near])))
    check(abs(ram - median([x[3] for x in near])) < 0.3,
          "RAM as without the panel (%.2f GB against %.2f GB)" % (ram, median([x[3] for x in near])))


def frame_before(log, marker):
    """The presented frame the log had reached just before `marker`: the last frame number any line names."""
    last = None
    for line in log.splitlines():
        if marker in line:
            return last
        m = re.search(r"frame (\d+)| f=(\d+)", line)
        if m:
            last = int(m.group(1) or m.group(2))
    return None


def battle_end(log):
    m = re.search(r"\[battle\] ends \(frame (\d+)", log)
    return int(m.group(1)) if m else None


def case_cleanup(a):
    # the panel opens ten times where the game cleans its memory (LARECOMP_GC_PLAIN: the end of a battle and leaving a
    # map, docs/debug-hooks.md): five around the battle's last frame, five around the frame the log reaches when it
    # leaves the map. The game must go on every time and end on the same frame as without the panel (a wait refused
    # while something loads does not count as a wait, but the panel did open and close there)
    total_waits = 0
    # -- the end of a battle (LARECOMP_BATTLE_FIX=0, A every 45 frames, as in case_battle; "Action commands always
    # perfect", a Cheat, so a timed hit does not depend on the machine's frame rate)
    # Even so a battle does not always go the same way, panel or no panel: two runs without the panel have ended at
    # 2721 and at 2856. So the runs go in pairs, without and with the panel, and their ends are compared. When they
    # differ, a picture taken before the first wait says whose doing it was: the same picture, the panel's (a
    # failure); another one, the battle had already gone its own way, and the pair is run again (3 pairs at most).
    presses = ",".join("%d:A:6" % f for f in range(2100, 3160, 45))
    env = {"LARECOMP_BATTLE_TEST": "1700:7", "LARECOMP_BATTLE_FIX": "0"}
    settings = "cheat_action_perfect = 1\n"
    grid = list(range(2500, 3126, 25))  # (the end is only known once the run without the panel is over)
    end = panel = panel_end = None
    cleaned = False
    for _ in range(3):
        control = run(a, "cleanup-battle", place="d02out", inputs=presses, env=env, settings=settings, shots=grid,
                      frames=3150)
        end = battle_end(control["log"])
        cleaned = end is not None and "[gc] " in control["log"] and "(leaving battle)" in control["log"]
        if not cleaned:
            break
        pause = ";".join("%d:1500" % f for f in (end - 2, end - 1, end, end + 1, end + 3))
        before = max(f for f in grid if f < end - 2)
        panel = run(a, "cleanup-battle-panel", place="d02out", inputs=presses, pause=pause, env=env,
                    settings=settings, shots=[before], frames=3150)
        check(panel["why"] == "done", "it went on after the battle cleanup (%s)" % panel["why"])
        panel_end = battle_end(panel["log"])
        if panel_end == end or before not in control["shots"] or before not in panel["shots"]:
            break
        apart = difference(control["shots"][before], panel["shots"][before])[1]
        print("  battle end: %s with the panel, %s without it; at frame %d, before the first wait, %.1f%% of the "
              "picture differs" % (panel_end, end, before, 100 * apart))
        if apart < 0.03:  # (the same battle until the panel opened)
            break
    check(cleaned, "the control cleaned its memory at the battle's end (frame %s)" % end)
    if cleaned:
        n = panel["log"].count("[pause] the game goes on")
        total_waits += n
        print("  battle end: the panel waited %d of 5 times there" % n)
        check(panel_end == end, "the battle ends on the same frame as without the panel (%s against %s)"
              % (panel_end, end))
        check("(leaving battle)" in panel["log"], "and the cleanup ran with the panel opening there")
    # -- leaving a map (up the path from the Mushroom Way entrance, as in case_walk; after it, the town's scene)
    env = {"LARECOMP_TICK_SCALE": "20", "LARECOMP_TICK_SCALE_FROM": "1650", "LARECOMP_LOG_DT": "1"}
    control = run(a, "cleanup-map", place="d02out", inputs="1796:STICK_90:600", env=env, frames=2600)
    at = frame_before(control["log"], "leaving the map")
    scenes = re.findall(r"\[scene\] (\S+)", control["log"])
    check(at is not None, "the control left the map (the log reached frame %s there)" % at)
    if at:
        pause = ";".join("%d:1500" % f for f in (at - 2, at - 1, at, at + 1, at + 3))
        panel = run(a, "cleanup-map-panel", place="d02out", inputs="1796:STICK_90:600", pause=pause, env=env,
                    frames=2800)
        n = panel["log"].count("[pause] the game goes on")
        total_waits += n
        print("  leaving the map: the panel waited %d of 5 times there" % n)
        check(panel["why"] == "done", "it went on after the map cleanup (%s)" % panel["why"])
        check(re.findall(r"\[scene\] (\S+)", panel["log"]) == scenes,
              "the same scenes in the same order as without the panel (%s)" % " ".join(scenes))
        check("leaving the map" in panel["log"], "and the cleanup ran with the panel opening there")
    check(total_waits >= 6, "the game waited at most of the ten cleanups (%d waits)" % total_waits)


CASES = {"walk": case_walk, "battle": case_battle, "sound": case_sound, "cycles": case_cycles, "quit": case_quit,
         "away": case_away, "off": case_off, "long": case_long, "figures": case_figures, "cleanup": case_cleanup}


def arguments(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--game", required=True)
    p.add_argument("--save", required=True)
    p.add_argument("--exe", default=os.path.join(HERE, "build", "smrpg-recomp.exe"))
    p.add_argument("--lib")
    p.add_argument("--launcher")
    p.add_argument("--lock")
    p.add_argument("--cache")
    p.add_argument("--out", default=os.path.join(HERE, "build", "test_pause"))
    p.add_argument("cases", nargs="*", choices=list(CASES) + [[]])
    a = p.parse_args(argv)
    a.out, a.exe = os.path.abspath(a.out), os.path.abspath(a.exe)
    a.lib = a.lib and os.path.abspath(a.lib)  # (the game runs from another folder; --exe may be away from the library)
    if a.launcher:
        import importlib.util
        spec = importlib.util.spec_from_file_location("launcher", a.launcher)
        a.launcher = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(a.launcher)
    else:
        a.launcher = Plain
    return a


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    a = arguments()
    for name in a.cases or list(CASES):
        print(name, flush=True)
        CASES[name](a)
    print("FAILED: %d" % len(failures) if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
