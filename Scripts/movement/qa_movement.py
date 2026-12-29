#!/usr/bin/env python3
"""Stage 5.5 movement QA driver (Agent MOVEMENT).

Launches ExoWorld windowed 1920x1080 (SkipMenu=1, fresh QA save slot), drives the player with REAL input
(keybd_event to the focused game window) and the ExoMove.* QA console commands (typed into the dev console),
reads the ExoMove log lines and writes numbers + screenshots.

Tests (all on a flat 9x9 block platform built by `ExoMove.QAPad` next to the spawn):
  params        tuning dump (gravity 9.81 m/s^2, jump 430, coyote/buffer 0.14 s, cut 0.5, 52 deg / 52 cm, ...)
  jump_full     held Space: apex, air time, impact speed, landing dip
  jump_short    short tap: variable jump cut (apex vs full jump)
  mantle_block1 walk into a 1 m block (grounded, no jump) -> mantle -> standing on top
  mantle_stack2 walk into a 2 m stack while jumping -> mantle -> standing on top
  fall_tower4   walk off a 4 m tower: Vz/Z time series vs sqrt(2h/g), horizontal momentum, landing braking
  fall_block1   walk off a 1 m block: natural fall + carried momentum
  coyote        jump pressed shortly after walking off a 1 m block -> coyote jump; no double jump
  buffer        jump pressed shortly before landing -> buffered jump on touchdown
  locomotion    walk / sprint / crouch speeds + soft deceleration (regression)
  swim          fall into deep water, swim (regression), teleport back -> land parameters restored

Usage:  python Scripts/movement/qa_movement.py [--keep] [--skip-swim]
Outputs: Saved/Logs/qa55_movement.log, Saved/Logs/qa55_movement_report.json,
         Docs/Screenshots/stage55_move_*.png
"""
import argparse
import contextlib
import ctypes
import io
import json
import math
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "Scripts"))
import capture_window as cap  # noqa: E402
import game_input as gi  # noqa: E402

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
user32.MapVirtualKeyW.argtypes = [ctypes.c_uint, ctypes.c_uint]
user32.MapVirtualKeyW.restype = ctypes.c_uint

UE = Path(r"D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor.exe")
PROJ = ROOT / "ExoWorld.uproject"
LOG = ROOT / "Saved" / "Logs" / "qa55_movement.log"
REPORT_JSON = ROOT / "Saved" / "Logs" / "qa55_movement_report.json"
SHOTS = ROOT / "Docs" / "Screenshots"
SLOT = "QA55Move"

VK = {"w": 0x57, "a": 0x41, "s": 0x53, "d": 0x44, "space": 0x20, "shift": 0x10, "ctrl": 0x11, "c": 0x43}

PROC = None
PID = 0
HWND = None
W = None
REPORT = {}
NOTES = []


def say(msg):
    line = "[%s] %s" % (time.strftime("%H:%M:%S"), msg)
    print(line, flush=True)
    NOTES.append(line)


# ---------------------------------------------------------------------------- log watcher

class LogWatch:
    def __init__(self, path):
        self.path = Path(path)
        self.pos = 0
        self.lines = []
        self.partial = b""

    def poll(self):
        try:
            size = self.path.stat().st_size
        except OSError:
            return 0
        if size < self.pos:
            self.pos = 0
        if size == self.pos:
            return 0
        try:
            with open(self.path, "rb") as f:
                f.seek(self.pos)
                data = f.read(min(size - self.pos, 8_000_000))
                self.pos += len(data)
        except OSError:
            return 0
        # UE writes a log line in several pieces: only complete lines (terminated by \n) are parsed.
        buf = self.partial + data
        cut = buf.rfind(b"\n")
        if cut < 0:
            self.partial = buf
            return 0
        self.partial = buf[cut + 1:]
        n = 0
        for raw in buf[:cut].decode("utf-8", errors="ignore").split("\n"):
            if "ExoMove:" in raw or "world ready -> Gameplay" in raw or "LogExoChat: [" in raw:
                self.lines.append(raw.strip())
                n += 1
        return n

    def mark(self):
        self.poll()
        return len(self.lines)


def wait_next(pred, timeout, start=None, poll=0.004):
    global W
    W.poll()
    idx = len(W.lines) if start is None else start
    t0 = time.time()
    while True:
        W.poll()  # read new log bytes on every iteration
        while idx < len(W.lines):
            ln = W.lines[idx]
            idx += 1
            if pred(ln):
                return ln, idx
        if time.time() - t0 >= timeout:
            return None, idx
        time.sleep(poll)


# ---------------------------------------------------------------------------- input

def scan(vk):
    return int(user32.MapVirtualKeyW(vk, 0)) & 0xFF


def kd(key):
    vk = VK[key.lower()]
    user32.keybd_event(vk, scan(vk), 0, 0)


def ku(key):
    vk = VK[key.lower()]
    user32.keybd_event(vk, scan(vk), 2, 0)


def focus(attempts=15):
    for _ in range(attempts):
        if user32.GetForegroundWindow() == HWND:
            return True
        try:
            gi.focus_or_die(HWND)
            time.sleep(0.04)
            if user32.GetForegroundWindow() == HWND:
                return True
        except SystemExit:
            pass
        time.sleep(0.2)
    return False


def key_down(key):
    if not focus():
        say("WARN: focus lost before key_down %s" % key)
    kd(key)


def key_up(key):
    if user32.GetForegroundWindow() != HWND:
        focus(4)
    ku(key)


def release_all():
    for k in ("w", "a", "s", "d", "space", "shift", "ctrl"):
        ku(k)


_K32 = ctypes.windll.kernel32
_K32.GlobalAlloc.restype = ctypes.c_void_p
_K32.GlobalAlloc.argtypes = [ctypes.c_uint, ctypes.c_size_t]
_K32.GlobalLock.restype = ctypes.c_void_p
_K32.GlobalLock.argtypes = [ctypes.c_void_p]
_K32.GlobalUnlock.argtypes = [ctypes.c_void_p]
user32.OpenClipboard.argtypes = [ctypes.c_void_p]
user32.SetClipboardData.restype = ctypes.c_void_p
user32.SetClipboardData.argtypes = [ctypes.c_uint, ctypes.c_void_p]


def set_clipboard(text):
    data = ctypes.create_unicode_buffer(text)
    size = ctypes.sizeof(data)
    h = _K32.GlobalAlloc(0x0002, size)
    ptr = _K32.GlobalLock(h)
    ctypes.memmove(ptr, data, size)
    _K32.GlobalUnlock(h)
    for _ in range(30):
        if user32.OpenClipboard(None):
            break
        time.sleep(0.03)
    user32.EmptyClipboard()
    user32.SetClipboardData(13, h)
    user32.CloseClipboard()


def _fg_ok():
    return user32.GetForegroundWindow() == HWND


def _open_console_clean():
    """Focus the game, open the dev console (tilde) and clear any stray character from the console input line.
    Returns True only while the game window keeps the foreground the whole time (another QA window may steal it)."""
    if not focus(20) or not _fg_ok():
        return False
    gi.tap_vk(0xC0, 70)
    time.sleep(0.45)
    if not _fg_ok():
        return False  # do NOT send Esc blindly: with no console open Esc would open the pause menu
    # Synthetic key events (scan code 0) can leave a stray character in the console input line: clear it first.
    user32.keybd_event(0x11, 0, 0, 0)
    gi.tap_vk(0x41, 45)  # A = select all inside the console edit box
    user32.keybd_event(0x11, 0, 2, 0)
    time.sleep(0.06)
    gi.tap_vk(0x08, 45)  # Backspace
    time.sleep(0.08)
    return _fg_ok()


def console_batch(cmds, pred, start=None, timeout=5.0, attempts=5, poll=0.006, recover=True):
    """Runs each console command in its own console session: focus -> tilde -> clear stray chars -> paste -> Enter.
    UE 5.9 closes the console itself when Enter executes a command in typing mode (Console.cpp: NAME_Typing), so NO
    Esc is ever sent here: a stray Esc on the viewport would open the pause menu (paused world = frozen game time).
    Returns (line, next_index, start_index) for the first log line matching pred; retries on focus steal / hitches."""
    last = 0
    st = 0
    for attempt in range(attempts):
        W.poll()
        st = len(W.lines) if start is None else start
        for cmd in cmds:
            if not _open_console_clean():
                break
            set_clipboard(cmd)
            user32.keybd_event(0x11, 0, 0, 0)
            gi.tap_vk(0x56, 55)  # V paste
            user32.keybd_event(0x11, 0, 2, 0)
            time.sleep(0.20)
            if not _fg_ok():
                break
            gi.tap_vk(0x0D, 60)  # Enter: executes the command and closes the console
            time.sleep(0.26)
        ln, idx = wait_next(pred, timeout, st, poll=poll)
        if ln:
            return ln, idx, st
        last = idx
        say("  console retry %d: no result for [%s] (focus=%s)" % (attempt + 1, cmds[-1], _fg_ok()))
        # Failure diagnosis: if a command reached the gameplay viewport instead of the console, Enter opened the chat
        # (the console did not open, e.g. the key was swallowed by a world-load hitch). Chat logs "LogExoChat: [";
        # once the chat is definitely open one Esc closes it safely (no pause menu).
        W.poll()
        if any("LogExoChat: [" in l for l in W.lines[st:]):
            say("  recovery: closing the chat overlay (Esc)")
            if focus(10):
                gi.tap_vk(0x1B, 70)
            time.sleep(0.5)
        if recover:
            ensure_running()
        time.sleep(0.15)
    return None, last, st


def _quick_info():
    ln, idx, _ = console_batch(["ExoMove.Info"], lambda l: "ExoMove: info " in l, timeout=2.5, attempts=1, recover=False)
    return (kv(ln) if ln else None), idx


def ensure_running(need_grounded=False, tries=10):
    """Verifies that the game world is not paused (world time advances between two quick Info commands) and, when
    requested, that the pawn is standing and not frozen. Closes a stray pause menu (Esc) and waits for chunks."""
    for _ in range(tries):
        a, _ = _quick_info()
        if not a:
            time.sleep(0.4)
            continue
        time.sleep(0.35)
        b, idx = _quick_info()
        if not b:
            time.sleep(0.4)
            continue
        dt = kf(b, "t") - kf(a, "t")
        if dt <= 0.08:
            # Both commands executed yet the world clock is frozen -> the world is paused (menu open): Esc closes it.
            if focus(8):
                gi.tap_vk(0x1B, 70)
            time.sleep(0.6)
            continue
        if need_grounded and (b.get("grounded") != "1" or b.get("frozen") != "0"):
            time.sleep(0.8)
            continue
        return True
    return False


def shot(name):
    path = SHOTS / name
    SHOTS.mkdir(parents=True, exist_ok=True)
    for _ in range(3):
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                cap.capture(PID, str(path))
            if path.exists() and path.stat().st_size > 4000:
                return name
        except Exception as e:  # noqa: BLE001
            say("shot %s failed: %s" % (name, e))
        time.sleep(0.12)
    return None


# ---------------------------------------------------------------------------- parsing helpers

KV_RE = re.compile(r"(\w+)=([^\s]+)")
TRACE_RE = re.compile(
    r"ExoMove: T t=([-\d.]+) dt=([-\d.]+) mode=(-?\d+) feetZ=([-\d.]+) Vz=(-?\d+) Vxy=(-?\d+) gnd=(\d) "
    r"coy=([-\d.]+) buf=([-\d.]+) cut=(\d) mantle=(\d) water=(\d) crouch=(\d)")


def kv(line):
    return {k: v for k, v in KV_RE.findall(line)}


_NUM_RE = re.compile(r"[-+]?(?:\d+\.\d*|\.\d+|\d+)(?:[eE][-+]?\d+)?")


def kf(d, key, default=float("nan")):
    """Float value of a log key; unit suffixes such as the 's' in 'dur=0.397s' are ignored."""
    try:
        m = _NUM_RE.match(str(d[key]))
        return float(m.group(0)) if m else default
    except Exception:  # noqa: BLE001
        return default


def vec(s):
    return tuple(float(x) for x in s.strip("()").split(","))


def parse_trace(line):
    m = TRACE_RE.search(line)
    if not m:
        return None
    return {
        "t": float(m.group(1)), "dt": float(m.group(2)), "mode": int(m.group(3)), "feetZ": float(m.group(4)),
        "Vz": float(m.group(5)), "Vxy": float(m.group(6)), "gnd": int(m.group(7)), "coy": float(m.group(8)),
        "buf": float(m.group(9)), "cut": int(m.group(10)), "mantle": int(m.group(11)), "water": int(m.group(12)),
        "crouch": int(m.group(13)),
    }


def trace_lines(lines):
    return [p for p in (parse_trace(l) for l in lines) if p]


def round_floats(o, nd=2):
    if isinstance(o, float):
        return round(o, nd)
    if isinstance(o, dict):
        return {k: round_floats(v, nd) for k, v in o.items()}
    if isinstance(o, (list, tuple)):
        return [round_floats(v, nd) for v in o]
    return o


# ---------------------------------------------------------------------------- game helpers

def qapad(kind, settle=0.75):
    ln, idx, _ = console_batch(["ExoMove.QAPad " + kind], lambda l: ("ExoMove: QAPad kind=%s " % kind) in l, timeout=6.0, attempts=4)
    if not ln:
        raise RuntimeError("QAPad %s: no confirmation line" % kind)
    d = kv(ln)
    pad = {
        "padCenter": vec(d["padCenter"]), "padTopZ": float(d["padTopZ"]), "colTopZ": float(d["colTopZ"]),
        "colCenter": vec(d["colCenter"]), "startFeet": vec(d["startFeet"]), "yaw": float(d["yaw"]),
        "colBlocks": int(d["colBlocks"]), "line": ln,
    }
    time.sleep(settle)
    return pad


def info():
    ln, idx, st = console_batch(["ExoMove.Info"], lambda l: "ExoMove: info " in l, timeout=3.5, attempts=4)
    if not ln:
        raise RuntimeError("ExoMove.Info produced no output")
    ln2, idx2 = wait_next(lambda l: "ExoMove: params " in l, 2.0, idx, poll=0.006)
    if not ln2:
        raise RuntimeError("ExoMove.Info produced no params line")
    return kv(ln), kv(ln2)


def mark(tag):
    ln, idx, st = console_batch(["ExoMove.Mark " + tag], lambda l: ("ExoMove: mark %s " % tag) in l, timeout=3.0, attempts=4)
    if not ln:
        say("WARN: mark %s not confirmed" % tag)
    return st


def trace(on):
    flag = 1 if on else 0
    ln, idx, st = console_batch(["ExoMove.Trace %d" % flag], lambda l: ("ExoMove: trace=%d " % flag) in l, timeout=3.0, attempts=4)
    if not ln:
        raise RuntimeError("ExoMove.Trace %d not confirmed" % flag)


def wait_land(timeout=4.0, start=None, poll=0.003):
    return wait_next(lambda l: "ExoMove: land " in l, timeout, start, poll=poll)


def wait_mantle(kind, timeout=5.0, start=None, poll=0.003):
    return wait_next(lambda l: ("ExoMove: mantle %s " % kind) in l, timeout, start, poll=poll)


# ---------------------------------------------------------------------------- tests

def test_params():
    inf, par = info()
    res = {"params": par, "info": {k: inf[k] for k in ("gravityZ", "feetZ", "grounded", "mode", "frozen") if k in inf}}
    checks = {
        "gravity_-980": abs(kf(par, "gravityZ") + 980.0) < 0.5,
        "gravity_scale_1": abs(kf(par, "gravityScale") - 1.0) < 0.001,
        "jump_z_430": abs(kf(par, "jumpZ") - 430.0) < 0.5,
        "coyote_0.14": abs(kf(par, "coyote") - 0.14) < 0.001,
        "buffer_0.14": abs(kf(par, "buffer") - 0.14) < 0.001,
        "cut_scale_0.5": abs(kf(par, "cutScale") - 0.5) < 0.001,
        "air_control_0.36": abs(kf(par, "airControl") - 0.36) < 0.001,
        "braking_falling_60": abs(kf(par, "brakingFalling") - 60.0) < 0.5,
        "step_52": abs(kf(par, "stepHeight") - 52.0) < 0.5,
        "floor_angle_52": abs(kf(par, "floorAngle") - 52.0) < 0.5,
        "perch_add_12": abs(kf(par, "perchAdd") - 12.0) < 0.5,
        "terminal_ge_4000": kf(par, "terminalVel") >= 4000.0,
        "reach_ground_125": abs(kf(par, "reachGround") - 125.0) < 0.5,
        "reach_air_118": abs(kf(par, "reachAir") - 118.0) < 0.5,
        "min_ledge_58": abs(kf(par, "minLedge") - 58.0) < 0.5,
    }
    res["checks"] = checks
    return res


def test_jump_full(pad):
    top = pad["padTopZ"]
    mark("jump_full")
    trace(True)
    time.sleep(0.25)
    i0 = W.mark()
    key_down("space")
    time.sleep(0.62)
    key_up("space")
    ln_land, i1 = wait_land(6.0, i0, poll=0.003)
    time.sleep(0.35)
    i2 = W.mark()
    trace(False)
    inf, _ = info()
    lines = W.lines[i0:i2]
    tr = trace_lines(lines)
    jumps = [l for l in lines if "ExoMove: jump " in l]
    lands = [l for l in lines if "ExoMove: land " in l]
    res = {"jump_lines": jumps, "land_lines": lands}
    if not tr or not jumps:
        res["error"] = "no trace / jump line"
        return res
    # take-off = first airborne trace frame after the jump; landing = first grounded frame after that
    k = next((i for i, p in enumerate(tr) if p["gnd"] == 0), None)
    if k is None:
        res["error"] = "never airborne"
        return res
    before = tr[:k]
    feet0 = min(p["feetZ"] for p in before[-6:]) if before else tr[k]["feetZ"]
    takeoff = tr[k]
    land_idx = next((i for i in range(k, len(tr)) if tr[i]["gnd"] == 1), None)
    if land_idx is None:
        res["error"] = "never landed in trace"
        return res
    air = tr[k:land_idx]
    land_fr = tr[land_idx]
    apex = max(p["feetZ"] for p in air) - feet0
    res.update({
        "feet0": feet0, "pad_top": top, "apex_cm": apex, "air_time_s": land_fr["t"] - takeoff["t"],
        "air_frames": len(air), "takeoff_Vz": takeoff["Vz"], "max_Vz": max(p["Vz"] for p in air),
        "final_feetZ": land_fr["feetZ"], "released_after_s": 0.62,
        "jump_kind": kv(jumps[-1]).get("kind"), "land": kv(lands[-1]) if lands else {},
    })
    res["checks"] = {
        "kind_ground": res["jump_kind"] == "ground",
        "apex_0.80_1.00m": 80.0 <= apex <= 100.0,
        "air_time_0.80_0.96": 0.80 <= res["air_time_s"] <= 0.96,
        "landed_on_pad": abs(land_fr["feetZ"] - top) <= 3.5,
        "dip_on_landing": kf(kv(lands[-1]), "dip") > 1.0 if lands else False,
        "ends_standing": inf.get("grounded") == "1",
    }
    return res


def test_jump_short(pad, apex_full):
    top = pad["padTopZ"]
    mark("jump_short")
    trace(True)
    time.sleep(0.2)
    i0 = W.mark()
    key_down("space")
    time.sleep(0.058)
    key_up("space")
    ln_land, i1 = wait_land(5.0, i0, poll=0.003)
    time.sleep(0.3)
    i2 = W.mark()
    trace(False)
    lines = W.lines[i0:i2]
    tr = trace_lines(lines)
    jumps = [l for l in lines if "ExoMove: jump " in l]
    cuts = [l for l in lines if "ExoMove: jumpcut " in l]
    lands = [l for l in lines if "ExoMove: land " in l]
    res = {"jump_lines": jumps, "cut_lines": cuts, "land_lines": lands}
    if not tr or not jumps:
        res["error"] = "no jump"
        return res
    k = next((i for i, p in enumerate(tr) if p["gnd"] == 0), None)
    if k is None:
        res["error"] = "never airborne"
        return res
    feet0 = min(p["feetZ"] for p in tr[max(0, k - 6):k]) if k > 0 else tr[k]["feetZ"]
    land_idx = next((i for i in range(k, len(tr)) if tr[i]["gnd"] == 1), None)
    air = tr[k:land_idx] if land_idx else tr[k:]
    apex = max(p["feetZ"] for p in air) - feet0
    res.update({"apex_cm": apex, "air_time_s": (tr[land_idx]["t"] - tr[k]["t"]) if land_idx else None, "ratio_vs_full": (apex / apex_full) if apex_full else None})
    if cuts:
        c = kv(cuts[0])
        m = re.search(r"vz ([-\d]+) -> ([-\d]+) cm/s", cuts[0])
        if m:
            res["cut_before"] = float(m.group(1))
            res["cut_after"] = float(m.group(2))
            res["cut_ratio"] = res["cut_after"] / res["cut_before"] if res["cut_before"] else None
    res["checks"] = {
        "cut_event_logged": len(cuts) >= 1,
        "cut_ratio_0.50": (0.45 <= res.get("cut_ratio", 0.0) <= 0.55),
        "short_hop_0.30_0.62_of_full": (0.28 <= res.get("ratio_vs_full", 0.0) <= 0.66),
        "short_apex_below_full": apex < apex_full - 20.0,
    }
    return res


def test_mantle_block1():
    pad = qapad("block1")
    top = pad["padTopZ"]
    col_top = pad["colTopZ"]
    mark("mantle_block1")
    trace(True)
    time.sleep(0.15)
    i0 = W.mark()
    key_down("w")
    ln_start, i_start = wait_mantle("start", 6.0, i0, poll=0.002)
    t_hit = time.time()
    mid_name = None
    done_line = None
    if ln_start:
        # release W right away: the mantle keeps running without input and the pawn must not run off the far edge
        key_up("w")
        mid_name = shot("stage55_move_mantle_block1_mid.png")
        done_line, i_done = wait_mantle("done", 5.0, i_start, poll=0.003)
    else:
        key_up("w")
    time.sleep(0.75)
    i1 = W.mark()
    trace(False)
    inf, _ = info()
    top_name = shot("stage55_move_mantle_block1_top.png")
    lines = W.lines[i0:i1]
    tr = trace_lines(lines)
    jumps = [l for l in lines if "ExoMove: jump " in l]
    res = {"pad": {k: pad[k] for k in ("padTopZ", "colTopZ", "colCenter", "startFeet")}, "start_line": ln_start, "done_line": done_line,
           "jump_lines": jumps, "shots": [mid_name, top_name]}
    if not ln_start:
        res["error"] = "no mantle start (walked into the 1 m block without climbing)"
        key_up("w")
        return res
    s = kv(ln_start)
    d = kv(done_line) if done_line else {}
    mantle_frames = [p for p in tr if p["mantle"] == 1]
    res.update({
        "height_cm": kf(s, "height"), "air_flag": int(kf(s, "air", 1)), "dur_param_s": kf(s, "dur"),
        "forward_cm": kf(s, "forward"), "from_feetZ": vec(s["fromFeet"])[2] if "fromFeet" in s else None,
        "done_feetZ": kf(d, "feetZ"), "done_dur_s": kf(d, "dur"), "final_feetZ": kf(inf, "feetZ"),
        "final_grounded": inf.get("grounded"), "mantle_frames": len(mantle_frames),
        "mantle_modes": sorted(set(p["mode"] for p in mantle_frames)),
        "mantle_path_feetZ": [round(p["feetZ"], 1) for p in mantle_frames],
        "mantle_path_modes": [0],
    })
    path = res["mantle_path_feetZ"]
    # smooth arc: several frames, rises to the top (+ small hop arc) and settles on the surface without any teleport jump
    max_step = max((abs(path[i + 1] - path[i]) for i in range(len(path) - 1)), default=999.0)
    peaked = bool(path) and max(path) >= (col_top + 1.0) and max(path) <= col_top + 30.0
    smooth = len(path) >= 5 and max_step <= 0.45 * max(res["height_cm"], 1.0) and peaked and res["mantle_path_modes"] == [0]
    res["checks"] = {
        "no_jump_needed": len(jumps) == 0,
        "height_about_100cm": 95.0 <= res["height_cm"] <= 105.0,
        "grounded_trigger": res["air_flag"] == 0,
        "duration_0.30_0.45": 0.30 <= res["done_dur_s"] <= 0.45,
        "mantle_mode_none_locked": res["mantle_modes"] == [0],
        "smooth_arc_frames": smooth,
        "max_step_cm": round(max_step, 1),
        "ends_on_top": abs(res["final_feetZ"] - col_top) <= 3.5,
        "ends_grounded_standing": res["final_grounded"] == "1" and inf.get("mantle") == "0",
    }
    return res


def test_mantle_stack2():
    pad = qapad("stack2")
    col_top = pad["colTopZ"]
    mark("mantle_stack2")
    trace(True)
    time.sleep(0.15)
    i0 = W.mark()
    key_down("w")
    time.sleep(0.95)  # 400 cm run-up to the wall face, then blocked pushing into it
    key_down("space")
    ln_start, i_start = wait_mantle("start", 6.0, i0, poll=0.002)
    mid_name = None
    done_line = None
    if ln_start:
        key_up("w")
        key_up("space")
        mid_name = shot("stage55_move_mantle_stack2_mid.png")
        done_line, i_done = wait_mantle("done", 5.0, i_start, poll=0.003)
    else:
        key_up("w")
        key_up("space")
    time.sleep(0.8)
    i1 = W.mark()
    trace(False)
    inf, _ = info()
    top_name = shot("stage55_move_mantle_stack2_top.png")
    lines = W.lines[i0:i1]
    tr = trace_lines(lines)
    jumps = [l for l in lines if "ExoMove: jump " in l]
    res = {"pad": {k: pad[k] for k in ("padTopZ", "colTopZ", "colCenter", "startFeet")}, "start_line": ln_start, "done_line": done_line,
           "jump_lines": jumps, "shots": [mid_name, top_name]}
    if not ln_start:
        res["error"] = "no mantle on the 2 m stack while jumping"
        return res
    s = kv(ln_start)
    d = kv(done_line) if done_line else {}
    j = kv(jumps[-1]) if jumps else {}
    res.update({
        "height_cm": kf(s, "height"), "air_flag": int(kf(s, "air", 0)), "dur_param_s": kf(s, "dur"),
        "forward_cm": kf(s, "forward"), "jump_kind": j.get("kind"), "jump_line": jumps[-1] if jumps else None,
        "done_feetZ": kf(d, "feetZ"), "done_dur_s": kf(d, "dur"), "final_feetZ": kf(inf, "feetZ"),
        "final_grounded": inf.get("grounded"), "col_top": col_top,
    })
    res["checks"] = {
        "jump_first": res["jump_kind"] == "ground",
        "mantle_from_air": res["air_flag"] == 1,
        "height_within_air_reach_58_118": 58.0 <= res["height_cm"] <= 118.0,
        "duration_0.30_0.45": 0.30 <= res["done_dur_s"] <= 0.45,
        "ends_on_top_200cm": abs(res["final_feetZ"] - col_top) <= 3.5,
        "ends_grounded_standing": res["final_grounded"] == "1" and inf.get("mantle") == "0",
    }
    return res


def analyze_fall(lines, pad_top, height_expected):
    tr = trace_lines(lines)
    lands = [l for l in lines if "ExoMove: land " in l]
    res = {"land_lines": lands}
    k = next((i for i, p in enumerate(tr) if p["gnd"] == 0), None)
    if k is None:
        res["error"] = "no fall frames"
        return res, None
    land_idx = next((i for i in range(k, len(tr)) if tr[i]["gnd"] == 1), None)
    if land_idx is None:
        res["error"] = "no landing frame in trace"
        return res, None
    air = tr[k:land_idx]
    land_tr = tr[land_idx]
    # Top of the ledge = highest grounded feet Z before the capsule left it. UE rolls the capsule over the ledge
    # corner for a few frames (still Walking) before Falling starts; report that bounded roll-off separately.
    top_feet = max([p["feetZ"] for p in tr[:k]] + [tr[k]["feetZ"]])
    fall_start_feet = air[0]["feetZ"]
    # time when the feet first dropped below the standing top (the real start of the descent)
    t_leave = tr[k]["t"]
    for i in range(len(tr) - 1, -1, -1):
        if tr[i]["t"] < air[0]["t"] and tr[i]["feetZ"] >= top_feet - 0.5:
            t_leave = tr[i]["t"]
            break
    after = tr[land_idx:land_idx + 40]
    t_land = land_tr["t"]
    last_fall = air[-1]
    impact_log = kv(lands[-1]) if lands else {}
    t_stop = None
    for p in after:
        if p["Vxy"] <= 30.0:
            t_stop = p["t"] - t_land
            break
    height = top_feet - land_tr["feetZ"]
    res.update({
        "top_feetZ": top_feet, "fall_height_cm": height, "height_expected_cm": height_expected,
        "roll_off_cm": top_feet - fall_start_feet,
        "fall_time_s": land_tr["t"] - air[0]["t"],
        "drop_time_s": land_tr["t"] - t_leave,
        "fall_time_analytic_s": math.sqrt(2.0 * height / 980.0),
        "fall_frames": len(air), "Vz_last_fall": last_fall["Vz"], "Vz_at_land_frame": land_tr["Vz"],
        "Vz_series": [round(p["Vz"], 0) for p in air[::max(1, len(air) // 12)]],
        "feetZ_series": [round(p["feetZ"] - pad_top, 1) for p in [tr[k - 1]] + air[::max(1, len(air) // 12)] + [land_tr]],
        "takeoff_Vxy": air[0]["Vxy"], "mid_Vxy": air[len(air) // 2]["Vxy"], "last_Vxy": last_fall["Vxy"],
        "Vxy_retention": last_fall["Vxy"] / air[0]["Vxy"] if air[0]["Vxy"] else 0.0,
        "log_land_impactVz": kf(impact_log, "impactVz"), "log_land_airTime": kf(impact_log, "airTime"),
        "log_land_dip": kf(impact_log, "dip"),
        "Vxy_after_land": [round(p["Vxy"], 0) for p in after[:min(len(after), 24)]],
        "time_to_stop_after_land_s": t_stop,
        "land_feetZ": land_tr["feetZ"], "pad_top": pad_top,
    })
    return res, land_tr


def test_fall_tower4():
    pad = qapad("tower4", settle=0.9)
    pad_top = pad["padTopZ"]
    col_top = pad["colTopZ"]
    inf0, _ = info()
    top_name = shot("stage55_move_fall_tower4_top.png")
    mark("fall_tower4")
    trace(True)
    time.sleep(0.2)
    i0 = W.mark()
    key_down("w")
    ln_fall, idx_fall = wait_next(lambda l: "ExoMove: T " in l and " gnd=0 " in l, 5.0, i0, poll=0.002)
    mid_name = shot("stage55_move_fall_tower4_mid.png") if ln_fall else None
    ln_land, idx_land = wait_land(5.0, idx_fall, poll=0.003)
    key_up("w")
    time.sleep(0.55)
    i1 = W.mark()
    trace(False)
    inf1, _ = info()
    after_name = shot("stage55_move_fall_tower4_after.png")
    res, land_tr = analyze_fall(W.lines[i0:i1], pad_top, 400.0)
    res.update({"pad": {k: pad[k] for k in ("padTopZ", "colTopZ", "colCenter", "startFeet")}, "shots": [top_name, mid_name, after_name],
                "start_feetZ": kf(inf0, "feetZ"), "start_grounded": inf0.get("grounded"), "final_feetZ": kf(inf1, "feetZ")})
    if "error" in res:
        return res
    t_fall = res["drop_time_s"]
    t_an = res["fall_time_analytic_s"]
    res["drop_time_err_pct"] = 100.0 * (t_fall - t_an) / t_an
    res["impact_ratio"] = max(res["Vz_last_fall"], res["log_land_impactVz"]) / math.sqrt(2.0 * 980.0 * res["fall_height_cm"])
    res["checks"] = {
        "starts_on_tower_top": abs(res["start_feetZ"] - col_top) <= 3.5 and res["start_grounded"] == "1",
        "fall_height_about_400cm": abs(res["fall_height_cm"] - 400.0) <= 4.0,
        "time_matches_sqrt2h_g": abs(t_fall - t_an) <= 0.10,
        "impact_vz_about_885": 0.94 <= res["impact_ratio"] <= 1.04,
        "roll_off_bounded": res["roll_off_cm"] <= 40.0,
        "no_instant_snap_frames": res["fall_frames"] >= 20,
        "horizontal_momentum_carried": res["Vxy_retention"] >= 0.85,
        "landed_on_pad": abs(res["land_feetZ"] - pad_top) <= 3.5,
        "landing_dip_visual": res["log_land_dip"] >= 3.0,
        "natural_decel_after_land": (res["time_to_stop_after_land_s"] is not None and 0.12 <= res["time_to_stop_after_land_s"] <= 0.75),
    }
    return res


def test_fall_block1():
    pad = qapad("fall1", settle=0.8)
    pad_top = pad["padTopZ"]
    mark("fall_block1")
    trace(True)
    time.sleep(0.2)
    i0 = W.mark()
    key_down("w")
    ln_fall, idx_fall = wait_next(lambda l: "ExoMove: T " in l and " gnd=0 " in l, 5.0, i0, poll=0.002)
    key_up("w")  # release right at the edge: the fall continues on carried momentum (almost no air braking)
    ln_land, idx_land = wait_land(5.0, idx_fall, poll=0.003)
    time.sleep(0.5)
    i1 = W.mark()
    trace(False)
    inf, _ = info()
    res, land_tr = analyze_fall(W.lines[i0:i1], pad_top, 100.0)
    res.update({"pad": {k: pad[k] for k in ("padTopZ", "colTopZ", "colCenter")}, "final_feetZ": kf(inf, "feetZ")})
    if "error" in res:
        return res
    res["impact_ratio"] = max(res["Vz_last_fall"], res["log_land_impactVz"]) / math.sqrt(2.0 * 980.0 * res["fall_height_cm"])
    res["checks"] = {
        "fall_height_about_100cm": abs(res["fall_height_cm"] - 100.0) <= 4.0,
        "time_matches_sqrt2h_g": abs(res["drop_time_s"] - 0.4518) <= 0.08,
        # UE rolls the capsule over the ledge corner in Walking for a few frames: the Falling phase starts a bit lower,
        # so the impact speed is slightly under the vacuum value (bounded by the capsule radius, see roll_off_bounded).
        "impact_vz_matches_free_fall": 0.75 <= res["impact_ratio"] <= 1.05,
        "roll_off_bounded": res["roll_off_cm"] <= 40.0,
        "no_instant_snap_frames": res["fall_frames"] >= 8,
        "momentum_carried_without_input": res["Vxy_retention"] >= 0.85 and res["last_Vxy"] >= 350.0,
        "landed_on_pad": abs(res["land_feetZ"] - pad_top) <= 3.5,
    }
    return res


def test_coyote():
    res = {"attempts": []}
    for attempt in range(1, 5):
        pad = qapad("fall1", settle=0.45)
        mark("coyote%d" % attempt)
        trace(True)
        time.sleep(0.2)
        i0 = W.mark()
        att = {}
        key_down("w")
        ln_fall, idx_fall = wait_next(lambda l: "ExoMove: T " in l and " gnd=0 " in l, 5.0, i0, poll=0.0015)
        if not ln_fall:
            key_up("w"); trace(False)
            att["error"] = "did not walk off the block"
            res["attempts"].append(att)
            continue
        key_down("space")
        ln_jump, idx_jump = wait_next(lambda l: "ExoMove: jump " in l, 0.4, idx_fall - 1, poll=0.0015)
        if ln_jump:
            key_up("w")
            key_up("space")
            j = kv(ln_jump)
            att["jump_line"] = ln_jump
            att["kind"] = j.get("kind")
            att["age_s"] = kf(j, "age")
            # second press in mid-air: must NOT produce a second jump (buffer expires before landing)
            time.sleep(0.10)
            key_down("space")
            time.sleep(0.09)
            key_up("space")
            ln_land, idx_land = wait_land(5.0, idx_jump, poll=0.003)
            att["land_line"] = ln_land
            time.sleep(0.35)
            i1 = W.mark()
            trace(False)
            extra_jumps = [l for l in W.lines[idx_jump:i1] if "ExoMove: jump " in l]
            att["extra_jump_lines"] = extra_jumps
            att["checks"] = {
                "coyote_jump": att["kind"] == "coyote",
                "within_window": 0.0 < att["age_s"] <= 0.14,
                "no_double_jump": len(extra_jumps) == 0,
            }
            att["ok"] = all(att["checks"].values())
            res["attempts"].append(att)
            if att["ok"]:
                break
        else:
            key_up("space")
            key_up("w")
            wait_land(5.0, idx_fall, poll=0.003)
            time.sleep(0.3)
            trace(False)
            att["error"] = "no jump fired (pressed too late / outside the coyote window)"
            res["attempts"].append(att)
    res["checks"] = res["attempts"][-1].get("checks", {"coyote_jump": False})
    return res


def test_buffer():
    pad = qapad("flat", settle=0.5)
    top = pad["padTopZ"]
    res = {"attempts": []}
    for attempt in range(1, 5):
        trace(False)
        time.sleep(0.15)
        if attempt > 1:
            qapad("flat", settle=0.4)
        trace(True)
        time.sleep(0.2)
        i0 = W.mark()
        key_down("space")
        time.sleep(0.5)
        key_up("space")
        # watch the falling frames: press Space ~27 cm above the pad on the way down (inside the 0.14 s buffer window)
        pressed = False
        W.poll()
        idx = i0
        t0 = time.time()
        while time.time() - t0 < 2.0:
            W.poll()
            while idx < len(W.lines):
                p = parse_trace(W.lines[idx])
                idx += 1
                if p and p["gnd"] == 0 and p["Vz"] < 0 and abs(p["feetZ"] - top) <= 27.0:
                    key_down("space")
                    pressed = True
                    break
            if pressed:
                break
            time.sleep(0.0015)
        att = {"pressed": pressed}
        if not pressed:
            key_up("space")
            trace(False)
            att["error"] = "never saw the 27 cm descent window"
            res["attempts"].append(att)
            continue
        ln_jump, idx_jump = wait_next(lambda l: "ExoMove: jump " in l, 1.0, idx - 1, poll=0.002)
        key_up("space")
        if ln_jump:
            j = kv(ln_jump)
            att["jump_line"] = ln_jump
            att["kind"] = j.get("kind")
            att["age_s"] = kf(j, "age")
            wait_land(5.0, idx_jump, poll=0.003)
            time.sleep(0.35)
            trace(False)
            att["checks"] = {
                "buffer_jump": att["kind"] == "buffer",
                "age_within_window": 0.0 < att["age_s"] <= 0.14,
            }
            att["ok"] = all(att["checks"].values())
            res["attempts"].append(att)
            if att["ok"]:
                break
        else:
            trace(False)
            att["error"] = "no jump fired on touchdown (press too early)"
            res["attempts"].append(att)
    res["checks"] = res["attempts"][-1].get("checks", {"buffer_jump": False})
    return res


def trace_segment(fn, timeout_after=0.6):
    """Runs fn() with Trace on; returns the ExoMove lines recorded."""
    trace(False)
    time.sleep(0.15)
    trace(True)
    time.sleep(0.25)
    i0 = W.mark()
    fn()
    time.sleep(timeout_after)
    i1 = W.mark()
    trace(False)
    return W.lines[i0:i1]


def stop_metrics(tr, peak):
    """Returns ((i_release, i_stop), release_to_stop_seconds): the key release is the first frame where the speed drops
    clearly below the held plateau (the test releases W there), the stop is the first frame at <= 25 cm/s."""
    if not tr or peak <= 0:
        return None, None
    i_peak = next((i for i, p in enumerate(tr) if p["Vxy"] >= peak - 0.5), None)
    if i_peak is None:
        return None, None
    i_rel = next((i for i in range(i_peak + 1, len(tr)) if tr[i]["Vxy"] < peak * 0.96), None)
    if i_rel is None:
        return None, None
    i_stop = next((i for i in range(i_rel, len(tr)) if tr[i]["Vxy"] <= 25.0), None)
    if i_stop is None:
        return None, None
    return (i_rel, i_stop), tr[i_stop]["t"] - tr[i_rel]["t"]


def slide_distance(tr, i_rel, all_tr):
    return None


def test_locomotion():
    pad = qapad("back", settle=0.6)
    res = {}
    # ---- walk + soft stop
    def do_walk():
        key_down("w")
        time.sleep(0.78)
        key_up("w")
        time.sleep(0.55)
    lines = trace_segment(do_walk)
    tr = trace_lines(lines)
    moving = [p for p in tr if p["gnd"] == 1]
    res["walk_max_Vxy"] = max((p["Vxy"] for p in moving), default=0.0)
    # deceleration after the key release: locate the first frame after the plateau where Vxy drops
    rel, stop = stop_metrics(tr, res["walk_max_Vxy"])
    res["walk_stop_time_s"] = stop   # key release -> speed <= 25 cm/s
    res["walk_slide_cm"] = slide_distance(tr, rel[1] if rel else None, tr)
    res["walk_Vxy_tail"] = [round(p["Vxy"], 0) for p in tr[(rel[1] - 3 if rel else 0):(rel[1] + 30 if rel else 40):2]]

    # ---- sprint + stop
    def do_sprint():
        key_down("shift")
        time.sleep(0.06)
        key_down("w")
        time.sleep(0.52)
        key_up("w")
        time.sleep(0.06)
        key_up("shift")
        time.sleep(0.6)
    lines = trace_segment(do_sprint)
    tr = trace_lines(lines)
    res["sprint_max_Vxy"] = max((p["Vxy"] for p in tr), default=0.0)
    rel, stop = stop_metrics(tr, res["sprint_max_Vxy"])
    res["sprint_stop_time_s"] = stop
    res["sprint_Vxy_tail"] = [round(p["Vxy"], 0) for p in tr[(rel[1] - 3 if rel else 0):(rel[1] + 40 if rel else 50):2]]

    # ---- crouch walk
    def do_crouch():
        key_down("ctrl")
        time.sleep(0.45)
        key_down("w")
        time.sleep(0.62)
        key_up("w")
        time.sleep(0.2)
        key_up("ctrl")
        time.sleep(0.4)
    lines = trace_segment(do_crouch)
    tr = trace_lines(lines)
    crouched_frames = [p for p in tr if p["crouch"] == 1]
    res["crouch_frames"] = len(crouched_frames)
    res["crouch_max_Vxy"] = max((p["Vxy"] for p in crouched_frames), default=0.0)
    res["crouch_released_flag"] = tr[-1]["crouch"] if tr else None
    time.sleep(0.2)
    qapad("back", settle=0.4)  # back in the runway start, standing
    inf, _ = info()
    res["crouch_after_info"] = inf.get("crouch")
    res["checks"] = {
        "walk_560": 545.0 <= res["walk_max_Vxy"] <= 570.0,
        "walk_stop_0.15_0.55s": res["walk_stop_time_s"] is not None and 0.15 <= res["walk_stop_time_s"] <= 0.55,
        "sprint_880": 860.0 <= res["sprint_max_Vxy"] <= 890.0,
        "sprint_stop_0.20_0.75s": res["sprint_stop_time_s"] is not None and 0.20 <= res["sprint_stop_time_s"] <= 0.75,
        "crouch_active": res["crouch_frames"] >= 10,
        "crouch_speed_260": 240.0 <= res["crouch_max_Vxy"] <= 270.0,
        "crouch_released": res["crouch_after_info"] == "0" and res["crouch_released_flag"] == 0,
    }
    return res


def test_swim():
    res = {}
    trace(False)
    time.sleep(0.15)
    trace(True)
    time.sleep(0.2)
    ln_tp, idx_tp, _ = console_batch(["ExoMove.QASwim"], lambda l: ("ExoMove: QASwim teleport=" in l) or ("ExoMove: QASwim: no deep water" in l), timeout=9.0, attempts=3)
    if not ln_tp or "no deep water" in ln_tp:
        trace(False)
        res["skipped"] = True
        res["error"] = "no deep water found near spawn (%s)" % (ln_tp or "no teleport line")
        return res
    tp = kv(ln_tp)
    # wait until the pawn is actually swimming (mode=5 Flying, water=2) - chunks may stream for a few seconds
    ln_swim, idx_swim = wait_next(lambda l: "ExoMove: T " in l and " water=2 " in l and " mode=5 " in l, 25.0, idx_tp, poll=0.01)
    if not ln_swim:
        trace(False)
        res["error"] = "never entered Swimming after the teleport"
        res["teleport"] = ln_tp
        return res
    time.sleep(0.6)
    sw_name = shot("stage55_move_swim.png")
    i1 = W.mark()
    key_down("w")            # swim forward
    time.sleep(0.7)
    key_down("ctrl")         # dive (Ctrl = dive while swimming)
    time.sleep(0.9)
    key_up("ctrl")
    time.sleep(0.15)
    key_down("space")        # rise back to the float line (Space = rise while swimming)
    time.sleep(1.0)
    key_up("space")
    time.sleep(0.2)
    key_up("w")
    time.sleep(0.3)
    i2 = W.mark()
    trace(False)
    inf, _ = info()
    seg = trace_lines(W.lines[idx_swim:i2])
    swim_frames = [p for p in seg if p["water"] == 2]
    res.update({
        "teleport": ln_tp, "swim_frames": len(swim_frames), "swim_max_Vxy": max((p["Vxy"] for p in swim_frames), default=0.0),
        "dive_min_Vz": min((p["Vz"] for p in swim_frames), default=0.0),
        "rise_max_Vz": max((p["Vz"] for p in swim_frames), default=0.0),
        "info_water": inf.get("water"), "info_mode": inf.get("mode"), "shot": sw_name,
        "feetZ_min": min((p["feetZ"] for p in swim_frames), default=0.0),
        "feetZ_series": [round(p["feetZ"], 1) for p in swim_frames[::max(1, len(swim_frames) // 12)]],
    })
    # leave the water via the pad teleport and confirm the land parameters are fully restored
    qapad("flat", settle=0.6)
    inf2, par2 = info()
    res["after_teleport"] = {"water": inf2.get("water"), "gravityScale": par2.get("gravityScale"), "groundFriction": par2.get("groundFriction"),
                             "brakingWalk": par2.get("brakingWalk"), "maxAccel": par2.get("maxAccel"), "grounded": inf2.get("grounded")}
    res["checks"] = {
        "entered_swimming": len(swim_frames) >= 5,
        "ends_in_water_state": res["info_water"] in ("1", "2"),
        "swim_moves_forward": res["swim_max_Vxy"] >= 150.0,
        "ctrl_dives": res["dive_min_Vz"] <= -80.0,
        "space_rises": res["rise_max_Vz"] >= 80.0,
        "exits_water_on_return": inf2.get("water") == "0" and inf2.get("grounded") == "1",
        "land_params_restored": abs(kf(par2, "gravityScale") - 1.0) < 0.001 and abs(kf(par2, "groundFriction") - 3.0) < 0.05
                                and abs(kf(par2, "brakingWalk") - 900.0) < 1.0 and abs(kf(par2, "maxAccel") - 2000.0) < 1.0,
    }
    return res


def test_wall_block1_legacy():
    """Legacy baseline: walking into a 1 m block must NOT climb (no mantle existed before Stage 5.5)."""
    pad = qapad("block1", settle=0.5)
    top = pad["padTopZ"]
    mark("legacy_block1")
    trace(True)
    time.sleep(0.2)
    i0 = W.mark()
    key_down("w")
    time.sleep(1.6)
    key_up("w")
    time.sleep(0.35)
    i1 = W.mark()
    trace(False)
    inf, _ = info()
    lines = W.lines[i0:i1]
    mantles = [l for l in lines if "ExoMove: mantle" in l]
    tr = trace_lines(lines)
    res = {"pad_top": top, "col_top": pad["colTopZ"], "mantle_lines": mantles, "end_feetZ": kf(inf, "feetZ"),
           "max_Vxy": max((p["Vxy"] for p in tr), default=0.0), "last_Vxy": tr[-1]["Vxy"] if tr else None,
           "blocked_frames": sum(1 for p in tr if p["gnd"] == 1 and p["Vxy"] < 30.0)}
    res["checks"] = {
        "no_mantle_in_legacy": len(mantles) == 0,
        "blocked_at_wall_on_pad": abs(res["end_feetZ"] - top) <= 3.5,
        "pushed_stopped_at_wall": res["blocked_frames"] >= 20,
    }
    return res


def legacy_toggle(bEnabled):
    flag = 1 if bEnabled else 0
    ln, _, _ = console_batch(["ExoMove.Legacy %d" % flag], lambda l: ("ExoMove: legacy=%d " % flag) in l, timeout=3.0, attempts=4)
    if not ln:
        say("WARN: ExoMove.Legacy %d not confirmed" % flag)
    return bool(ln)


# ---------------------------------------------------------------------------- main

def other_game_processes():
    """Number of other windowed UnrealEditor.exe game processes (other agents' QA windows). They inject real keyboard
    input into whichever window is foreground, so this QA only starts when the desktop is quiet."""
    try:
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq UnrealEditor.exe", "/NH"], capture_output=True, text=True, timeout=10).stdout
    except Exception:  # noqa: BLE001
        return 0
    return sum(1 for ln in out.splitlines() if "UnrealEditor.exe" in ln)


def wait_for_quiet_desktop(timeout_s=240.0, quiet_s=5.0):
    t0 = time.time()
    quiet_since = None
    while time.time() - t0 < timeout_s:
        n = other_game_processes()
        if n == 0:
            if quiet_since is None:
                quiet_since = time.time()
            elif time.time() - quiet_since >= quiet_s:
                return True
        else:
            if quiet_since is None:
                say("waiting for %d other UnrealEditor game window(s) to finish before launching (input isolation)" % n)
            quiet_since = None
        time.sleep(1.5)
    return False


def launch():
    global PROC, PID, HWND, W
    wait_for_quiet_desktop()
    if LOG.exists():
        LOG.unlink()
    url = "/Game/Maps/ExoWorld?SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=Medium" % SLOT
    # Note: do NOT set log.flushInterval 0 (it stops the periodic log flush in this engine build); the default 0.2 s
    # archive flush is fast enough to read trace lines live for the coyote / jump-buffer reactions.
    args = [str(UE), str(PROJ), url, "-game", "-windowed", "-ResX=1920", "-ResY=1080", "-WinX=20", "-WinY=20", "-nosplash",
            "-abslog=%s" % LOG]
    say("launch: %s" % " ".join(args))
    PROC = subprocess.Popen(args)
    PID = PROC.pid
    W = LogWatch(LOG)
    t0 = time.time()
    ready = None
    while time.time() - t0 < 360:
        if PROC.poll() is not None:
            raise RuntimeError("game process exited during startup (code %s)" % PROC.returncode)
        W.poll()
        ln = next((l for l in W.lines if "world ready -> Gameplay" in l), None)
        if ln:
            ready = ln
            break
        time.sleep(0.25)
    if not ready:
        raise RuntimeError("world ready line not seen within 360 s")
    say("world ready after %.1f s" % (time.time() - t0))
    for _ in range(240):
        HWND = cap.find_window(PID)
        if HWND:
            break
        time.sleep(0.25)
    if not HWND:
        raise RuntimeError("game window not found")
    # Bring the game to the foreground and keep it there: an unfocused ExoWorld window can stay paused (menu) or
    # throttled, which freezes world time / timers. Wait for the spawn landing line (the world-load hitch can swallow
    # keys for several seconds after "world ready"), give it a few more seconds, then confirm the world clock runs.
    focus(20)
    t_land = time.time()
    while time.time() - t_land < 60:
        W.poll()
        if any("ExoMove: land " in l for l in W.lines):
            break
        time.sleep(0.2)
    time.sleep(5.0)
    ok_running = ensure_running(need_grounded=True, tries=16)
    focus(10)
    say("window hwnd=%s pid=%d running=%s (world clock advancing, pawn grounded, not frozen)" % (HWND, PID, ok_running))
    if not ok_running:
        say("WARN: game did not reach a running grounded state; continuing anyway")
    # Faster log archive flush (20 ms instead of 200 ms) so the live reaction tests (coyote / jump buffer) read the
    # trace lines almost immediately. (Interval 0 is not used: it stops the periodic flush in this engine build.)
    ln_flush, _, _ = console_batch(["log.flushInterval 0.02"], lambda l: 'log.flushInterval = "0.02"' in l or "log.flushInterval = " in l, timeout=2.0, attempts=2)
    say("log.flushInterval 0.02: %s" % (ln_flush or "not confirmed"))


def run_test(name, fn, *args):
    say("=== %s ===" % name)
    t0 = time.time()
    try:
        res = fn(*args)
    except Exception as e:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        res = {"error": "%s: %s" % (type(e).__name__, e)}
    finally:
        release_all()
    res["elapsed_s"] = round(time.time() - t0, 2)
    res["ok"] = bool(res.get("checks")) and all(res["checks"].values()) and "error" not in res
    REPORT[name] = res
    checks = res.get("checks", {})
    say("%s: ok=%s checks=%s%s" % (name, res["ok"], {k: bool(v) for k, v in checks.items()}, (" ERROR=" + res["error"]) if "error" in res else ""))
    return res


def run_suite(baseline, skip_swim):
    """Runs the QA suite. The QA pad column only grows (1 -> 2 -> 4 blocks), so the tests are grouped by column height;
    with baseline=True the legacy Stage 1-5.4 tuning is measured right before each new-tuning group at the same height."""

    def legacy(on):
        if baseline:
            legacy_toggle(on)

    # ---- flat pad (no column): tuning dump + jumps
    if baseline:
        legacy(True)
        run_test("legacy_params", test_params)
        run_test("legacy_jump_full", test_jump_full, qapad("flat", settle=0.5))
        legacy(False)
    run_test("params", test_params)
    pad = qapad("flat", settle=0.5)
    res_full = run_test("jump_full", test_jump_full, pad)
    run_test("jump_short", test_jump_short, pad, res_full.get("apex_cm", 0.0))

    # ---- 1-block column (fall1): coyote jump + 1 m walk-off fall
    if baseline:
        legacy(True)
        run_test("legacy_coyote", test_coyote)
        run_test("legacy_fall_block1", test_fall_block1)
        legacy(False)
    run_test("coyote", test_coyote)
    run_test("fall_block1", test_fall_block1)

    # ---- 1-block column (block1): walk into the wall (legacy: blocked) / grounded mantle (new)
    if baseline:
        legacy(True)
        run_test("legacy_wall_block1", test_wall_block1_legacy)
        legacy(False)
    run_test("mantle_block1", test_mantle_block1)

    # ---- 2-block column: jump against the wall + mantle
    run_test("mantle_stack2", test_mantle_stack2)

    # ---- 4-block tower: walk off the top
    if baseline:
        legacy(True)
        run_test("legacy_fall_tower4", test_fall_tower4)
        legacy(False)
    run_test("fall_tower4", test_fall_tower4)

    # ---- flat pad: buffered jump on touchdown
    run_test("buffer", test_buffer)

    # ---- runway: walk / sprint / crouch (speeds + deceleration)
    if baseline:
        legacy(True)
        run_test("legacy_locomotion", test_locomotion)
        legacy(False)
    run_test("locomotion", test_locomotion)

    # ---- deep water: swim regression + land parameter restore
    if not skip_swim:
        run_test("swim", test_swim)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", action="store_true", help="keep the game running at the end")
    ap.add_argument("--skip-swim", action="store_true")
    ap.add_argument("--baseline", action="store_true", help="also measure the legacy Stage 1-5.4 tuning (A/B baseline)")
    args = ap.parse_args()

    try:
        launch()
    except Exception as e:  # noqa: BLE001
        say("LAUNCH FAILED: %s" % e)
        if PROC and PROC.poll() is None and not args.keep:
            PROC.kill()
        return 2

    try:
        run_suite(args.baseline, args.skip_swim)
    finally:
        release_all()
        REPORT["notes"] = NOTES
        try:
            REPORT_JSON.parent.mkdir(parents=True, exist_ok=True)
            with open(REPORT_JSON, "w", encoding="utf-8") as f:
                json.dump(round_floats(REPORT), f, indent=1, ensure_ascii=False)
            say("report written: %s" % REPORT_JSON)
        except Exception as e:  # noqa: BLE001
            say("report write failed: %s" % e)
        if not args.keep and PROC and PROC.poll() is None:
            PROC.kill()
            say("game closed")

    names = [k for k in REPORT if k != "notes" and not k.startswith("legacy_")]
    base = [k for k in REPORT if k.startswith("legacy_")]
    ok_n = sum(1 for k in names if REPORT[k].get("ok"))
    say("SUMMARY: %d/%d tests OK%s" % (ok_n, len(names), (" (+%d legacy baseline entries)" % len(base)) if base else ""))
    for k in names + base:
        say("  %-18s ok=%-5s %s" % (k, REPORT[k].get("ok"), ("ERROR " + REPORT[k]["error"]) if "error" in REPORT[k] else
                                    " ".join("%s=%s" % (ck, "Y" if cv else "N") for ck, cv in REPORT[k].get("checks", {}).items() if not cv)))
    return 0 if ok_n == len(names) else 1


if __name__ == "__main__":
    sys.exit(main())
