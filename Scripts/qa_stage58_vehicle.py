"""Stage 5.8 VEHICLE QA driver (live windowed check + smoothness / behaviour metrics).

Launches ExoWorld windowed (1600x900, Medium, SkipMenu=1, fresh save slot QA58Veh) with a deferred in-game QA
script (`-ExecCmds="Exo.UI.QAScript '...'"` -> wait / exec <console cmd> / mark / close / tab).  The driver watches
the log for "ExoUI QA: MARK <name>" steps, captures PrintWindow screenshots (no focus stealing), posts WM_MOUSEWHEEL
to scroll the pilot panel and injects real key messages (PostMessage WM_KEYDOWN/UP) for the pilot-seat test.

Modes:
  --mode baseline   baseline run (no ExoVehTrace / bumpy|water|slope probes; screenshots named stage58_veh_base_*)
  --mode final      full run against the VEH-CORE / VEH-UI rework: adds ExoVehTrace capture per segment and the
                    terrain probes (ExoVehBuildTest bumpy|water|slope, expected structure ids 3/4/5)

Metrics:
  * ExoVehInfo segments (always): per-sample origin / speed / fwdYaw / upZ / unit contact / load / travel, sampled
    from QAScript.  QAScript applies a 0.2 s delay after every `exec` step (ExoUISubsystem.cpp ExoUIQA_ScriptTick),
    so the effective cadence is ~0.4 s while a QA input pulse is refreshed (InputTimeoutSec = 0.45 s) and ~0.2 s
    for info-only (coasting / parked) segments.
  * ExoVehTrace lines (auto-detected, final build): parsed generically (CSV header + rows, or key=value lines) into
    actor / sim / camera tracks with frame-step jitter, zero-step (stair-step) runs, max jump ratio and sim-vs-actor lag.

Usage:
  python Scripts/qa_stage58_vehicle.py --mode baseline
  python Scripts/qa_stage58_vehicle.py --mode final
  python Scripts/qa_stage58_vehicle.py --mode baseline --dry-run      (print script + planned duration only)

Outputs: Saved/Logs/qa58_vehicle.log, Saved/QA/stage58_vehicle/*.png + qa58_vehicle_report.txt + metrics.json,
         curated copies in Docs/Screenshots/stage58_veh[_base]_*.png
"""
import argparse
import ctypes
import glob
import io
import json
import math
import os
import re
import shutil
import statistics as pystat
import subprocess
import sys
import time
from ctypes import wintypes
from datetime import datetime

import psutil
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capture_window as cap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UE = os.environ.get("EXO_UE_ROOT", r"D:\Epic Games\UE_5.9")
EDITOR = os.path.join(UE, "Engine", "Binaries", "Win64", "UnrealEditor.exe")
PROJECT = os.path.join(ROOT, "ExoWorld.uproject")
OUT = os.path.join(ROOT, "Saved", "QA", "stage58_vehicle")
SHOTS_DIR = os.path.join(ROOT, "Docs", "Screenshots")
LOG = os.path.join(ROOT, "Saved", "Logs", "qa58_vehicle.log")
REPORT = os.path.join(OUT, "qa58_vehicle_report.txt")
METRICS = os.path.join(OUT, "metrics.json")
SLOT = "QA58Veh"
RESX, RESY = 1600, 900
WINX, WINY = 20, 20

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.PostMessageW.restype = wintypes.BOOL
PID = 0
HWND = 0

ARGS = None
SEAT_SID = [3]      # structure id of the fresh rover spawned for the pilot-seat test (computed in init_seat_ids)
SEAT_BLOCK = 13     # pilot_seat block index in the ExoVehBuildTest rover (9 floor + 4 wheels, seat, 8 batteries)
MODE = "baseline"
TAG = "base"  # screenshot tag: stage58_veh_<tag>_<name>.png ("base" -> stage58_veh_base_<name>.png)
PREFIX = "stage58_veh_base_"

MODE_LABEL = {"baseline": "BASELINE (pre-rework build)", "final": "FINAL (VEH-CORE + VEH-UI rework)"}


def say(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


# ============================================================================ process helpers
def find_procs(names):
    out = []
    for p in psutil.process_iter(["pid", "name"]):
        try:
            n = (p.info.get("name") or "").lower()
            if n in names:
                out.append(p)
        except Exception:
            pass
    return out


def wait_for_clear(exo_wait, editor_wait):
    """Never launch while the user's packaged game runs or another UnrealEditor.exe exists."""
    t0 = time.time()
    last_say = 0.0
    exo_note = False
    ed_note = False
    while True:
        exo = find_procs({"exoworld.exe"})
        ed = find_procs({"unrealeditor.exe"})
        el = time.time() - t0
        if not exo and not ed:
            return True, "clear after %.0fs" % el
        if el - last_say >= 30.0 or last_say == 0.0:
            last_say = el
            if exo:
                say("WAIT: ExoWorld.exe is running (pid %s) - user is playing; not launching. elapsed %.0fs" % ([p.pid for p in exo], el))
            if ed:
                say("WAIT: UnrealEditor.exe already running (pid %s) - not starting a second Editor. elapsed %.0fs" % ([p.pid for p in ed], el))
        if exo and not exo_note and el > exo_wait:
            exo_note = True
        if ed and not ed_note and el > editor_wait:
            ed_note = True
        if (not exo or exo_note) and (not ed or ed_note):
            bad = []
            if exo:
                bad.append("ExoWorld.exe still running (pid %s)" % [p.pid for p in exo])
            if ed:
                bad.append("UnrealEditor.exe still running (pid %s)" % [p.pid for p in ed])
            return False, "; ".join(bad)
        time.sleep(5.0)


def kill_pid_tree(pid):
    """Terminate the Editor process we launched and any descendants (UnrealEditor / crash reporter helpers)."""
    killed = []
    try:
        root = psutil.Process(pid)
    except psutil.NoSuchProcess:
        return killed
    try:
        kids = root.children(recursive=True)
    except Exception:
        kids = []
    for k in kids:
        try:
            n = (k.name() or "").lower()
            if n.startswith("exoworld") or n.startswith("exolauncher"):
                continue  # never touch the user's packaged game
            k.terminate()
        except Exception:
            pass
    try:
        root.terminate()
    except Exception:
        pass
    gone, alive = psutil.wait_procs(kids + [root], timeout=12)
    for k in alive:
        try:
            n = (k.name() or "").lower()
            if n.startswith("exoworld") or n.startswith("exolauncher"):
                continue
            k.kill()
            killed.append((k.pid, k.name()))
        except Exception:
            pass
    return killed


def terminate_editor(proc):
    global PID
    if not proc:
        return
    say("terminating Editor pid=%d ..." % proc.pid)
    try:
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.wait(timeout=15)
        except Exception:
            pass
        kill_pid_tree(proc.pid)
    except Exception as e:
        say("terminate failed: %s" % e)
    time.sleep(1.0)
    left = find_procs({"unrealeditor.exe"})
    say("editor processes left after cleanup: %s" % ([p.pid for p in left] if left else "none"))


# ============================================================================ log + window helpers
def log_text():
    try:
        with open(LOG, "r", encoding="utf-8", errors="ignore") as f:
            return f.read()
    except Exception:
        return ""


class MarkWatcher:
    def __init__(self):
        self.pos = 0

    def wait(self, name, timeout=60.0):
        rx = re.compile(r"ExoUI QA: MARK %s\s*$" % re.escape(name), re.M)
        t0 = time.time()
        while time.time() - t0 < timeout:
            txt = log_text()
            if len(txt) > self.pos:
                seg = txt[self.pos:]
                m = rx.search(seg)
                if m:
                    self.pos += m.end()
                    return True
                # keep a small tail so a mark split across reads is still found
                self.pos = max(self.pos, len(txt) - 64)
            time.sleep(0.05)
        say("TIMEOUT waiting for mark %s (%.0fs)" % (name, timeout))
        return False


def shot(name):
    path = os.path.join(OUT, PREFIX + name + ".png")
    try:
        cap.capture(PID, path)
        say("captured %s" % os.path.basename(path))
    except Exception as e:
        say("capture failed %s: %s" % (name, e))
    return path


def post_key(vk, scan, down, hwnd=None):
    h = hwnd or HWND
    if not h:
        return False
    lparam = ((scan << 16) | 1) if down else (0xC0000000 | (scan << 16) | 1)
    return bool(user32.PostMessageW(h, 0x0100 if down else 0x0101, vk, lparam))


def tap_key(vk, scan, hold=0.06):
    post_key(vk, scan, True)
    time.sleep(hold)
    post_key(vk, scan, False)


def post_wheel(hwnd, fx, fy, notches):
    """WM_MOUSEWHEEL (screen coords in lParam, high word of wParam = signed delta) posted to the QA window."""
    rc = wintypes.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(rc))
    pt = wintypes.POINT(int(rc.right * fx), int(rc.bottom * fy))
    user32.ClientToScreen(hwnd, ctypes.byref(pt))
    step = -120 if notches < 0 else 120
    wp = ((step & 0xFFFF) << 16)
    lp = ((pt.y & 0xFFFF) << 16) | (pt.x & 0xFFFF)
    for _ in range(abs(notches)):
        user32.PostMessageW(hwnd, 0x020A, wp, lp)
        time.sleep(0.035)


PREV_FG = [0]


def focus_window(keep_prev=True):
    """Bring the QA window to the foreground (Slate drops keyboard input for inactive windows).  Does NOT change the
    window size/state beyond un-minimising (SW_SHOW=5).  Remembers the previous foreground window for restore_focus()."""
    if not HWND:
        return False
    if user32.GetForegroundWindow() == HWND:
        return True
    if keep_prev and not PREV_FG[0]:
        PREV_FG[0] = user32.GetForegroundWindow()
    user32.keybd_event(0x12, 0, 0, 0)
    user32.keybd_event(0x12, 0, 2, 0)
    user32.ShowWindow(HWND, 5)  # SW_SHOW: un-minimise without restoring a maximised window
    user32.SetForegroundWindow(HWND)
    time.sleep(0.35)
    if user32.GetForegroundWindow() != HWND:
        # attach to the foreground thread's input queue as a fallback
        try:
            fg = user32.GetForegroundWindow()
            tid_fg = user32.GetWindowThreadProcessId(fg, None)
            tid_me = ctypes.windll.kernel32.GetCurrentThreadId()
            user32.AttachThreadInput(tid_me, tid_fg, True)
            user32.BringWindowToTop(HWND)
            user32.SetForegroundWindow(HWND)
            user32.AttachThreadInput(tid_me, tid_fg, False)
            time.sleep(0.3)
        except Exception:
            pass
    return user32.GetForegroundWindow() == HWND


def restore_focus():
    prev = PREV_FG[0]
    PREV_FG[0] = 0
    if prev and prev != HWND:
        try:
            user32.SetForegroundWindow(prev)
        except Exception:
            pass


def mouse_look(dx, dy, steps=10, restore=True):
    """Real relative mouse motion (raw input) for the seated free-look test; restores the previous foreground window."""
    if not HWND:
        return False
    ok = focus_window()
    if ok:
        for _ in range(steps):
            user32.mouse_event(0x0001, int(dx / steps), int(dy / steps), 0, 0)
            time.sleep(0.025)
    time.sleep(0.25)
    if restore:
        restore_focus()
    return ok


def real_wheel(fx, fy, notches):
    """Real cursor move + wheel: UE's FSlateApplication::OnMouseWheel uses the OS cursor position (not the message
    lParam), so a posted WM_MOUSEWHEEL is routed to wherever the physical cursor is.  Requires our window foreground."""
    rc = wintypes.RECT()
    user32.GetClientRect(HWND, ctypes.byref(rc))
    pt = wintypes.POINT(int(rc.right * fx), int(rc.bottom * fy))
    user32.ClientToScreen(HWND, ctypes.byref(pt))
    user32.SetCursorPos(pt.x, pt.y)
    time.sleep(0.12)
    step = 120 if notches > 0 else -120
    for _ in range(abs(notches)):
        user32.mouse_event(0x0800, 0, 0, step, 0)  # MOUSEEVENTF_WHEEL
        time.sleep(0.045)


def real_click(fx, fy):
    """Real left click at a client-area fraction (requires our window foreground)."""
    rc = wintypes.RECT()
    user32.GetClientRect(HWND, ctypes.byref(rc))
    pt = wintypes.POINT(int(rc.right * fx), int(rc.bottom * fy))
    user32.ClientToScreen(HWND, ctypes.byref(pt))
    user32.SetCursorPos(pt.x, pt.y)
    time.sleep(0.15)
    user32.mouse_event(0x0001, 1, 0, 0, 0)   # tiny move so Slate updates hover
    user32.mouse_event(0x0001, -1, 0, 0, 0)
    time.sleep(0.08)
    user32.mouse_event(0x0002, 0, 0, 0, 0)   # LEFTDOWN
    time.sleep(0.07)
    user32.mouse_event(0x0004, 0, 0, 0, 0)   # LEFTUP
    time.sleep(0.35)


# ============================================================================ QAScript builder
class Script:
    def __init__(self):
        self.steps = []

    def wait(self, s):
        self.steps.append("wait %g" % s)

    def exec(self, cmd):
        self.steps.append("exec " + cmd)

    def mark(self, name):
        self.steps.append("mark " + name)

    def text(self):
        return "; ".join(self.steps)

    def est_seconds(self):
        """QAScript delay model from ExoUISubsystem.cpp ExoUIQA_ScriptTick (frame overhead not included)."""
        tot = 0.0
        for st in self.steps:
            c = st.split(" ", 1)[0].lower()
            a = st.split(" ", 1)[1] if " " in st else ""
            if c == "wait":
                try:
                    tot += max(0.0, min(60.0, float(a)))
                except Exception:
                    pass
            elif c == "exec":
                tot += 0.2
            elif c == "mark":
                tot += 0.05
            else:
                tot += 0.25
        return tot


def poll_input(sc, sid, thr, steer, brake, n, wait=0.0, mid_mark=None, mid_at=None, before=None, after=None):
    """n cycles of [ExoVehInput; ExoVehInfo; wait].  Input refreshed every ~0.4 s (< InputTimeoutSec 0.45 s)."""
    for i in range(n):
        if mid_mark and i == (mid_at if mid_at is not None else n // 2):
            sc.mark(mid_mark)
        if before and i == 0:
            sc.mark(before)
        sc.exec("ExoVehInput %d %g %g %g" % (sid, thr, steer, brake))
        sc.exec("ExoVehInfo %d" % sid)
        sc.wait(wait)
    if after:
        sc.mark(after)


def poll_info(sc, sid, n, wait=0.0, extra=None):
    """n cycles of [ExoVehInfo; wait] (~0.2 s + frame per sample).  extra: {index: console command}."""
    for i in range(n):
        if extra and i in extra:
            sc.exec(extra[i])
        sc.exec("ExoVehInfo %d" % sid)
        sc.wait(wait)


def trace(sc, sid, seconds):
    """VEH-CORE trace hook (only called in --mode final): stops/saves any active trace, then traces <sid> every frame
    to Saved/QA/veh_trace_<sid>.csv + log lines 'ExoVehTrace: t=.. sim=(..) pred=(..) actor=(..) cam=(..) simv=(..) angv=(..) seat=N'."""
    sc.exec("ExoVehTrace 0 0")
    sc.exec("ExoVehTrace %d %g" % (sid, seconds))


def build_slope_steps():
    """Slope-only pass (--slope-run, fresh save: slope is structure 1): 3 settle samples, 20 s trace, ~16 s throttle 1."""
    sc = Script()
    SEAT_SID[0] = 2
    sc.wait(7.0)
    sc.exec("ExoVehBuildTest slope")
    sc.wait(3.4)
    sc.mark("terrain_slope")
    sc.mark("s_slope_long_settle")
    poll_info(sc, 1, 3)
    sc.mark("e_slope_long_settle")
    trace(sc, 1, 20.0)
    sc.mark("s_slope_long_drive")
    poll_input(sc, 1, 1, 0, 0, 36, mid_mark="slope_long_mid")
    sc.mark("e_slope_long_drive")
    poll_input(sc, 1, 0, 0, 1, 3, wait=0.1)
    sc.mark("slope_long_done")
    sc.wait(0.5)
    sc.mark("done")
    return sc


def build_water_steps():
    """Water view pass (--water-shot): teleport the player to the deep water body (-47000, 500 is ~9 m east of the
    body used by ExoVehBuildTest water at (-47900, 500)), spawn the floating wooden rover next to the player and look
    around (4 x 90 deg) so the shots show the rover in the water + the WATER-VIS river/waterfall."""
    sc = Script()
    SEAT_SID[0] = 3
    sc.wait(7.0)
    sc.exec("ExoTeleport -47000 500")
    sc.wait(4.0)
    sc.exec("ExoVehBuildTest water")
    sc.wait(4.5)
    sc.exec("ExoVehInfo 1")
    sc.wait(0.3)
    sc.mark("water_view_0")
    sc.wait(1.2)
    sc.exec("ExoLookAt -10 90")
    sc.wait(0.8)
    sc.mark("water_view_90")
    sc.wait(1.2)
    sc.exec("ExoLookAt -10 90")
    sc.wait(0.8)
    sc.mark("water_view_180")
    sc.wait(1.2)
    sc.exec("ExoLookAt -10 90")
    sc.wait(0.8)
    sc.mark("water_view_270")
    sc.wait(1.2)
    sc.exec("ExoLookAt 0 45")
    sc.wait(0.8)
    sc.mark("water_view_315")
    sc.wait(1.2)
    sc.mark("done")
    return sc


def build_ui_steps():
    """Short Movement-tab interaction pass (--ui-run): brake test B + real mouse clicks on chips / presets / sliders."""
    sc = Script()
    SEAT_SID[0] = 3
    sc.wait(6.0)
    sc.exec("ExoVehBuildTest rover")
    sc.wait(3.0)
    sc.mark("s_rb_fwd")
    poll_input(sc, 1, 1, 0, 0, 7)              # ~3.0 s from rest at the spawn point
    sc.mark("e_rb_fwd")
    sc.mark("s_rb_brake")
    poll_input(sc, 1, 0, 0, 1, 8, wait=0.05)   # ~3.6 s brake
    sc.mark("e_rb_brake")
    sc.exec("ExoPilotPanel 1")
    sc.wait(1.2)
    sc.exec("Exo.UI.QABaseTab 4")
    sc.wait(1.0)
    sc.mark("ui_panel")
    sc.wait(16.0)
    sc.mark("ui_end")
    sc.exec("Exo.UI.QABaseTab -1")
    sc.wait(0.1)
    sc.steps.append("close")
    sc.wait(0.8)
    sc.mark("done")
    return sc


def ui_test():
    """Movement-tab clicks (coordinates = client-area fractions measured on the 1600x900 render; layout is identical
    in S-units at 1920x1080).  Runs while QAScript waits 16 s after ui_panel."""
    prev = wintypes.POINT()
    user32.GetCursorPos(ctypes.byref(prev))
    ok = focus_window()
    say("ui pass: QA window foreground=%s" % ok)
    time.sleep(0.25)
    shot("ui_00_top")
    if ok:
        real_click(0.348, 0.3433)          # unit chip K2
        shot("ui_01_unit_k2")
        real_click(0.3563, 0.3944)         # preset "Быстрый"
        time.sleep(0.35)
        shot("ui_02_preset_fast")
        real_click(0.405, 0.4422)          # quick slider "Макс. скорость" at ~80 % of its band
        shot("ui_03_quick_slider")
        real_click(0.7213, 0.6022)         # unit row slider "Жёсткость подвески" at ~65 %
        shot("ui_04_unit_slider")
        real_wheel(0.4325, 0.5711, -8)     # wheel over the section header (scroll view, not a slider)
        time.sleep(0.45)
        shot("ui_05_scrolled")
        real_wheel(0.4325, 0.5711, -10)
        time.sleep(0.45)
        shot("ui_06_bottom")
        real_click(0.4125, 0.3944) if False else None
        real_wheel(0.4325, 0.5711, 20)
        user32.SetCursorPos(prev.x, prev.y)
        restore_focus()
    say("ui pass done")


def build_steps():
    if ARGS.slope_run:
        return build_slope_steps()
    if ARGS.water_shot:
        return build_water_steps()
    if ARGS.ui_run:
        return build_ui_steps()
    terrain = (MODE == "final") and not ARGS.skip_terrain
    # structure ids: rover=1, tracked=2, [final terrain: bumpy=3, water=4, stone=5, slope=6], fresh rover for the seat test
    SEAT_SID[0] = 7 if terrain else 3
    sc = Script()
    sc.wait(7.0)
    # ------------------------------------------------------------------ rover spawn + rest telemetry
    sc.exec("ExoVehBuildTest rover")
    sc.wait(3.2)
    sc.mark("rover_spawn")
    sc.mark("s_rover_rest")
    sc.exec("ExoVehInfo 1")
    sc.wait(0.6)
    sc.mark("e_rover_rest")
    sc.mark("rover_settled")
    sc.wait(0.8)
    # ------------------------------------------------------------------ rover forward (throttle 1, straight)
    sc.mark("s_rover_fwd")
    if MODE == "final":
        trace(sc, 1, 12.0)  # covers fwd + coast + steer
    poll_input(sc, 1, 1, 0, 0, 12, mid_mark="rover_fwd_mid")
    sc.mark("e_rover_fwd")
    # ------------------------------------------------------------------ rover coast (info-only, ~4.8 Hz)
    sc.exec("ExoVehInput 1 0 0 0")
    sc.wait(0.15)
    sc.mark("s_rover_coast")
    poll_info(sc, 1, 7)
    sc.mark("e_rover_coast")
    # ------------------------------------------------------------------ rover steer left while driving
    sc.mark("s_rover_steer")
    poll_input(sc, 1, 1, 1, 0, 8, mid_mark="rover_steer_mid")
    sc.mark("e_rover_steer")
    # ------------------------------------------------------------------ rover brake
    sc.mark("s_rover_brake")
    poll_input(sc, 1, 0, 0, 1, 4, wait=0.1)
    poll_info(sc, 1, 2)
    sc.mark("e_rover_brake")
    sc.exec("ExoVehInfo 1")
    sc.wait(0.6)
    sc.mark("rover_stop")
    # ------------------------------------------------------------------ rover settings (stiffness + ride height)
    sc.exec("ExoVehSet 1 0 0 2.0")
    sc.wait(0.6)
    sc.exec("ExoVehSet 1 0 2 1.0")
    sc.wait(1.8)
    sc.exec("ExoVehInfo 1")
    sc.wait(0.6)
    sc.mark("rover_set")
    sc.wait(0.4)
    # ------------------------------------------------------------------ tracked vehicle
    sc.exec("ExoVehBuildTest tracked")
    sc.wait(3.5)
    sc.mark("s_tracked_rest")
    sc.exec("ExoVehInfo 2")
    sc.wait(0.6)
    sc.mark("e_tracked_rest")
    sc.mark("tracked_spawn")
    sc.wait(0.8)
    sc.mark("s_tracked_fwd")
    if MODE == "final":
        trace(sc, 2, 12.5)  # covers tracked fwd + stop + pivot
    poll_input(sc, 2, 1, 0, 0, 10, mid_mark="tracked_fwd_mid")
    sc.mark("e_tracked_fwd")
    # stop before the pivot
    sc.mark("s_tracked_stop1")
    poll_input(sc, 2, 0, 0, 1, 3, wait=0.1)
    sc.mark("e_tracked_stop1")
    # ------------------------------------------------------------------ tank neutral pivot (default power, steer only)
    sc.mark("s_tracked_pivot")
    poll_input(sc, 2, 0, 1, 0, 12, mid_mark="tracked_pivot_mid")
    sc.mark("e_tracked_pivot")
    # ------------------------------------------------------------------ tracked forward + steer
    sc.mark("s_tracked_fwdsteer")
    poll_input(sc, 2, 1, 1, 0, 6, mid_mark="tracked_fwdsteer_mid")
    sc.mark("e_tracked_fwdsteer")
    # ------------------------------------------------------------------ tracked brake
    sc.mark("s_tracked_brake")
    poll_input(sc, 2, 0, 0, 1, 4, wait=0.1)
    sc.mark("e_tracked_brake")
    sc.exec("ExoVehInfo 2")
    sc.wait(0.6)
    sc.mark("tracked_stop")
    sc.wait(0.5)

    if terrain:
        # ---- VEH-CORE terrain scenarios (spawn order after rover/tracked): bumpy=3, water=4, stone=5, slope=6.
        #      bumpy = demo rover on the natural uneven ground near the player; water = wooden rover spawned in the
        #      nearest deep water body (floats); stone = heavy 2-layer stone hull in water (sinks); slope = rover on
        #      a 7..20 deg hillside near the player.
        for kind, sid, trace_s in (("bumpy", 3, 9.5), ("water", 4, 10.5), ("stone", 5, 6.5), ("slope", 6, 8.5)):
            sc.exec("ExoVehBuildTest " + kind)
            sc.wait(3.4)
            sc.mark("terrain_" + kind)
            sc.mark("s_%s_settle" % kind)
            if MODE == "final":
                trace(sc, sid, trace_s)
            poll_info(sc, sid, 4)
            sc.mark("e_%s_settle" % kind)
            sc.mark("s_%s_drive" % kind)
            if kind == "water":
                poll_input(sc, sid, 1, 0, 0, 12, mid_mark="terrain_%s_mid" % kind)
                poll_input(sc, sid, 1, 1, 0, 6, mid_mark="terrain_%s_steer" % kind)
            elif kind == "stone":
                poll_input(sc, sid, 1, 0, 0, 10, mid_mark="terrain_%s_mid" % kind)
            else:
                poll_input(sc, sid, 1, 0, 0, 14, mid_mark="terrain_%s_mid" % kind)
            sc.mark("e_%s_drive" % kind)
            poll_input(sc, sid, 0, 0, 1, 3, wait=0.1)
            sc.mark("terrain_%s_done" % kind)
            sc.wait(0.4)

    if not ARGS.skip_panel:
        # ------------------------------------------------------------------ pilot panel Movement tab (scroll test)
        # NB: Exo.UI.QABaseTab is only applied while the panel is already open, so open first, then select tab 4.
        sc.exec("ExoPilotPanel 1")
        sc.wait(1.2)
        sc.exec("Exo.UI.QABaseTab 4")
        sc.wait(1.0)
        sc.mark("pilot_panel")
        sc.wait(7.5)
        sc.mark("pilot_panel_end")
        sc.exec("Exo.UI.QABaseTab -1")
        sc.wait(0.1)
        sc.steps.append("close")  # QAScript step (closes inventory/control/base/pilot panels); NOT a console command
        sc.wait(0.8)
        sc.mark("panel_closed")

    if not ARGS.skip_seat:
        # ------------------------------------------------------------------ real pilot seat: keys via PostMessage
        # ExoSitSeat enforces the 5 m seat reach on the server, so spawn a fresh demo rover 2.8 m ahead of the player
        # (the test vehicles above have usually driven away by now) and sit in its pilot seat (block 13 on the rover).
        sc.exec("ExoVehBuildTest rover")
        sc.wait(3.4)
        sc.mark("s_seat_spawn_rest")
        sc.exec("ExoVehInfo %d" % SEAT_SID[0])
        sc.wait(0.5)
        sc.mark("e_seat_spawn_rest")
        sc.mark("seat_spawn")
        if MODE == "final":
            trace(sc, SEAT_SID[0], 13.0)  # seated camera + actor trace: sit, panel, K, W/A/Space, mouse look
        sc.exec("ExoSitSeat %d %d" % (SEAT_SID[0], SEAT_BLOCK))
        sc.wait(2.6)
        sc.mark("seat_ready")
        sc.wait(12.5)
        sc.mark("s_seat_after")
        sc.exec("ExoVehInfo %d" % SEAT_SID[0])
        sc.wait(0.7)
        sc.mark("e_seat_after")
        sc.mark("seat_after")
        sc.wait(1.8)
        sc.mark("stood_up")
        sc.wait(0.8)
    sc.mark("done")
    return sc


# ============================================================================ harness plan (mark -> actions)
def seat_test():
    """Runs while QAScript waits 12.5 s after seat_ready (must stay under ~10 s)."""
    ok = focus_window()
    say("seat test: QA window foreground=%s" % ok)
    time.sleep(0.25)
    shot("15_seated_overview")
    tap_key(0x35, 0x06)            # '5' -> Movement tab
    time.sleep(0.85)
    shot("16_seated_panel_movement")
    tap_key(0x4B, 0x25)            # K -> close pilot panel
    time.sleep(0.6)
    shot("17_seated_panel_closed")
    post_key(0x57, 0x11, True)     # W down
    time.sleep(1.1)
    shot("18_seated_driving")
    post_key(0x41, 0x1E, True)     # A down (W still held)
    time.sleep(0.8)
    shot("19_seated_steering")
    post_key(0x41, 0x1E, False)
    post_key(0x57, 0x11, False)
    time.sleep(0.25)
    post_key(0x20, 0x39, True)     # Space (brake/handbrake)
    time.sleep(0.7)
    post_key(0x20, 0x39, False)
    time.sleep(0.4)
    tap_key(0x4B, 0x25)            # K -> reopen pilot panel
    time.sleep(0.6)
    shot("20_seated_panel_reopen")
    tap_key(0x4B, 0x25)            # K -> close again
    time.sleep(0.55)
    shot("21_seated_before_look")
    ok = mouse_look(300, 0, steps=10, restore=False)
    say("mouse look injected: focus_ok=%s" % ok)
    time.sleep(0.35)
    shot("22_seated_mouselook")


def panel_test():
    """Pilot panel open on the Movement tab: top screenshot, wheel-scroll over the content column / unit list,
    then scroll back and give focus + cursor back."""
    prev = wintypes.POINT()
    user32.GetCursorPos(ctypes.byref(prev))
    ok = focus_window()
    say("panel scroll: QA window foreground=%s" % ok)
    time.sleep(0.25)
    shot("10_panel_top")
    if ok:
        real_wheel(0.40, 0.50, -3)
        time.sleep(0.45)
        shot("11_panel_scroll_1")
        real_wheel(0.62, 0.50, -6)
        time.sleep(0.45)
        shot("12_panel_scroll_2")
        real_wheel(0.40, 0.50, -6)
        time.sleep(0.45)
        shot("13_panel_scroll_3")
        real_wheel(0.40, 0.50, 14)
        real_wheel(0.62, 0.50, 14)
        user32.SetCursorPos(prev.x, prev.y)
        restore_focus()
    say("panel scroll test done")


def seat_after():
    time.sleep(0.3)
    shot("23_seated_after")
    time.sleep(0.35)
    tap_key(0x46, 0x21)            # F -> stand up
    say("F pressed (stand up)")
    time.sleep(0.35)
    restore_focus()


def build_plan():
    if ARGS.slope_run:
        return [("terrain_slope", lambda: shot("slope_long_start")), ("slope_long_mid", lambda: shot("slope_long_mid")),
                ("slope_long_done", lambda: shot("slope_long_done")), ("done", lambda: None)]
    if ARGS.water_shot:
        return [("water_view_0", lambda: shot("wv_0")), ("water_view_90", lambda: shot("wv_90")),
                ("water_view_180", lambda: shot("wv_180")), ("water_view_270", lambda: shot("wv_270")),
                ("water_view_315", lambda: shot("wv_315")), ("done", lambda: None)]
    if ARGS.ui_run:
        return [("ui_panel", ui_test), ("ui_end", lambda: None), ("done", lambda: None)]
    terrain = (MODE == "final") and not ARGS.skip_terrain
    plan = [
        ("rover_spawn", lambda: shot("01_rover_spawn")),
        ("rover_settled", lambda: shot("02_rover_settled")),
        ("rover_fwd_mid", lambda: shot("03_rover_driving")),
        ("rover_steer_mid", lambda: shot("04_rover_steer")),
        ("rover_stop", lambda: shot("05_rover_stopped")),
        ("rover_set", lambda: None),
        ("tracked_spawn", lambda: shot("06_tracked_spawn")),
        ("tracked_fwd_mid", lambda: shot("07_tracked_driving")),
        ("tracked_pivot_mid", lambda: shot("08_tracked_pivot")),
        ("tracked_fwdsteer_mid", lambda: None),
        ("tracked_stop", lambda: shot("09_tracked_stopped")),
    ]
    if terrain:
        plan += [
            ("terrain_bumpy", lambda: shot("30_terrain_bumpy")),
            ("terrain_bumpy_mid", lambda: shot("31_terrain_bumpy_drive")),
            ("terrain_bumpy_done", lambda: None),
            ("terrain_water", lambda: shot("32_terrain_water")),
            ("terrain_water_mid", lambda: shot("33_terrain_water_float")),
            ("terrain_water_steer", lambda: shot("34_terrain_water_steer")),
            ("terrain_water_done", lambda: shot("35_terrain_water_done")),
            ("terrain_stone", lambda: shot("36_terrain_stone")),
            ("terrain_stone_mid", lambda: shot("37_terrain_stone_sink")),
            ("terrain_stone_done", lambda: shot("38_terrain_stone_done")),
            ("terrain_slope", lambda: shot("39_terrain_slope")),
            ("terrain_slope_mid", lambda: shot("40_terrain_slope_drive")),
            ("terrain_slope_done", lambda: shot("41_terrain_slope_done")),
        ]
    if not ARGS.skip_panel:
        plan += [("pilot_panel", panel_test), ("panel_closed", lambda: None)]
    if not ARGS.skip_seat:
        plan += [("seat_spawn", lambda: shot("14_seat_rover_spawn")), ("seat_ready", seat_test), ("seat_after", seat_after), ("stood_up", lambda: None)]
    plan += [("done", lambda: None)]
    return plan


# ============================================================================ log analysis
LINE_RX = re.compile(r"^\[(\d{4})\.(\d{2})\.(\d{2})-(\d{2})\.(\d{2})\.(\d{2}):(\d{3})\]\[\s*(\d+)\](.*)$")
MARK_RX = re.compile(r"ExoUI QA: MARK (\S+)")
INFO_RX = re.compile(r"ExoVeh: structure (\d+) (.*)$")
UNIT_RX = re.compile(r"ExoVeh:\s+unit block=(\d+) type=(\w+)(.*)$")
KV_RX = re.compile(r"(\w+)=\(([^)]*)\)|(\w+)=([^\s,]+)")
SPAWN_RX = re.compile(r"ExoVehBuildTest: spawned '(\w+)' structure=(\d+) blocks=(\d+)/(\d+)")
CMDNR_RX = re.compile(r"command not recognized[:\s]+([^\s.]+)", re.I)


def _to_float(s):
    try:
        v = float(s)
        return v if math.isfinite(v) else None
    except Exception:
        return None


def parse_fields(rest):
    d = {}
    for m in KV_RX.finditer(rest):
        if m.group(1):
            vals = [_to_float(v) for v in m.group(2).split(",")]
            d[m.group(1)] = vals
        else:
            v = _to_float(m.group(4))
            d[m.group(3)] = v if v is not None else m.group(4)
    return d


def load_records():
    txt = log_text()
    recs = []
    day0 = None
    for raw in txt.splitlines():
        m = LINE_RX.match(raw)
        if not m:
            continue
        try:
            dt = datetime(int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)), int(m.group(5)), int(m.group(6)), int(m.group(7)) * 1000)
        except Exception:
            continue
        if day0 is None:
            day0 = dt.replace(hour=0, minute=0, second=0, microsecond=0)
        t = (dt - day0).total_seconds()
        recs.append({"t": t, "frame": int(m.group(8)), "msg": m.group(9), "i": len(recs)})
    return txt, recs


def analyze(txt, recs):
    A = {
        "marks": {}, "samples": [], "trace_lines": [], "spawns": [], "cmd_missing": [], "cmd_execs": {},
        "vehdrive": [], "raw_events": [], "starts": [],
    }
    cur_info = None
    for r in recs:
        msg = r["msg"]
        m = MARK_RX.search(msg)
        if m:
            A["marks"].setdefault(m.group(1), (r["i"], r["t"], r["frame"]))
            continue
        m = INFO_RX.search(msg)
        if m:
            f = parse_fields(m.group(2))
            cur_info = {"sid": int(m.group(1)), "t": r["t"], "frame": r["frame"], "i": r["i"], "f": f, "units": []}
            A["samples"].append(cur_info)
            continue
        m = UNIT_RX.search(msg)
        if m and cur_info is not None:
            u = parse_fields(m.group(3))
            u["block"] = int(m.group(1))
            u["type"] = m.group(2)
            cur_info["units"].append(u)
            continue
        if "ExoVehTrace" in msg:
            A["trace_lines"].append((r["t"], r["frame"], msg))
            continue
        m = SPAWN_RX.search(msg)
        if m:
            A["spawns"].append({"kind": m.group(1), "sid": int(m.group(2)), "blocks": int(m.group(3)), "total": int(m.group(4)), "t": r["t"], "frame": r["frame"]})
            continue
        m = CMDNR_RX.search(msg)
        if m:
            A["cmd_missing"].append(m.group(1))
            continue
        m = re.search(r"ExoUI QA: exec '([^']+)'", msg)
        if m:
            A["cmd_execs"].setdefault(m.group(1), []).append((r["t"], r["frame"]))
        if "VehDrive:" in msg:
            A["vehdrive"].append((r["t"], r["frame"], msg.split("VehDrive:", 1)[1].strip()[:160]))
        for key in ("STRUCTUR start", "STRUCTURE start", "VehTrace: begin", "ExoVehTrace: start", "ExoVehTrace: BEGIN"):
            if key in msg:
                A["starts"].append((r["i"], msg[:160]))
    return A


def _stdev(xs):
    return pystat.pstdev(xs) if len(xs) >= 2 else 0.0


def wrap180(a):
    return ((a + 180.0) % 360.0) - 180.0


def seg_samples(A, name, sid=None):
    marks = A["marks"]
    s = marks.get("s_" + name)
    e = marks.get("e_" + name)
    if not s or not e:
        return []
    lo, hi = s[0], e[0]
    out = [x for x in A["samples"] if lo < x["i"] < hi and (sid is None or x["sid"] == sid)]
    return out


def seg_metrics(samples, sid=None):
    """Smoothness / behaviour metrics from a sequence of ExoVehInfo samples."""
    if not samples:
        return None
    s0 = samples[0]
    units0 = s0["units"]
    m = {
        "sid": s0["sid"], "n": len(samples), "dur_s": round(samples[-1]["t"] - samples[0]["t"], 3),
        "t0": round(samples[0]["t"], 3), "t1": round(samples[-1]["t"], 3),
        "units": len(units0), "unit_types": [u.get("type") for u in units0],
    }
    f0 = s0["f"]
    m["spawn"] = {"units": f0.get("units"), "active": f0.get("active")}
    xs = [s["f"].get("origin") or [0, 0, 0] for s in samples]
    yaws = [s["f"].get("fwdYaw", s["f"].get("yaw", 0.0)) or 0.0 for s in samples]
    speeds_rep = [s["f"].get("speed", 0.0) or 0.0 for s in samples]  # km/h as logged
    upz = [s["f"].get("upZ", 1.0) or 1.0 for s in samples]
    ts = [s["t"] for s in samples]
    dts = [ts[i] - ts[i - 1] for i in range(1, len(ts))]
    if dts:
        m["dt_mean"] = round(pystat.mean(dts), 3)
        m["dt_min"] = round(min(dts), 3)
        m["dt_max"] = round(max(dts), 3)
        m["dt_std"] = round(_stdev(dts), 3)
        frames = [s["frame"] for s in samples]
        dfr = frames[-1] - frames[0]
        m["fps_est"] = round(dfr / max(1e-6, ts[-1] - ts[0]), 1) if ts[-1] > ts[0] else None
    steps_h = []
    step_v = []
    step_dt = []
    for i in range(1, len(samples)):
        dx = xs[i][0] - xs[i - 1][0]
        dy = xs[i][1] - xs[i - 1][1]
        dz = xs[i][2] - xs[i - 1][2]
        dh = math.hypot(dx, dy)
        steps_h.append(dh)
        step_dt.append(max(1e-6, ts[i] - ts[i - 1]))
        step_dt_i = step_dt[-1]
        step_v.append(dh / step_dt_i)  # ground speed cm/s
    m["dist_cm"] = round(sum(steps_h), 2)
    m["net_h_cm"] = round(math.hypot(xs[-1][0] - xs[0][0], xs[-1][1] - xs[0][1]), 2)
    # signed progress along the initial heading (fwdYaw = atan2(FwdW.Y, FwdW.X)): negative = rolled backwards
    yaw0 = math.radians(yaws[0] if yaws else 0.0)
    m["fwd_progress_cm"] = round((xs[-1][0] - xs[0][0]) * math.cos(yaw0) + (xs[-1][1] - xs[0][1]) * math.sin(yaw0), 2)
    m["dz_cm"] = round(xs[-1][2] - xs[0][2], 2)
    m["z_min"] = round(min(p[2] for p in xs), 2)
    m["z_max"] = round(max(p[2] for p in xs), 2)
    m["reported_speed_mean_kmh"] = round(pystat.mean(speeds_rep), 2)
    m["reported_speed_signed_first_last"] = [round(speeds_rep[0], 2), round(speeds_rep[-1], 2)]
    m["reported_speed_std_kmh"] = round(_stdev(speeds_rep), 2)
    m["reported_speed_max_kmh"] = round(max(abs(v) for v in speeds_rep), 2)
    if step_v:
        m["ground_speed_mean_cms"] = round(pystat.mean(step_v), 2)
        m["ground_speed_max_cms"] = round(max(step_v), 2)
        m["ground_speed_std_cms"] = round(_stdev(step_v), 2)
        # per-step displacement quantization detectors
        moving = [i for i in range(len(steps_h)) if pystat.mean(step_v) > 10.0]
        zero = [i for i in moving if steps_h[i] < 0.25]
        m["zero_step_frac"] = round(len(zero) / len(moving), 3) if moving else None
        if moving:
            moved = [steps_h[i] for i in moving]
            mean_s = pystat.mean(moved)
            m["step_cm_mean"] = round(mean_s, 2)
            m["step_cv"] = round(_stdev(moved) / mean_s, 3) if mean_s > 1e-6 else None
            m["step_max_over_min_nonzero"] = round(max(moved) / max(1e-6, min(v for v in moved if v > 0.25) if any(v > 0.25 for v in moved) else 1e-6), 2)
            # consecutive zero-run length while moving (in samples)
            run = best = 0
            for i in moving:
                if steps_h[i] < 0.25:
                    run += 1
                    best = max(best, run)
                else:
                    run = 0
            m["zero_run_max_samples"] = best
        # acceleration (ground speed derivative)
        acc = []
        for i in range(1, len(step_v)):
            acc.append((step_v[i] - step_v[i - 1]) / max(1e-6, 0.5 * (step_dt[i] + step_dt[i - 1])))
        if acc:
            m["accel_max_cms2"] = round(max(abs(a) for a in acc), 1)
            m["accel_std_cms2"] = round(_stdev(acc), 1)
            # smoothness: fraction of consecutive samples where speed does not drop while throttle is held
            drops = [1 for i in range(len(step_v) - 1) if step_v[i] < step_v[i - 1] * 0.85 and step_v[i - 1] > 15.0]
            m["speed_drop_frac"] = round(len(drops) / max(1, len(step_v) - 1), 3)
    # yaw
    dyaws = [wrap180(yaws[i] - yaws[i - 1]) for i in range(1, len(yaws))]
    if dyaws:
        m["yaw_total_deg"] = round(sum(dyaws), 1)
        yr = [dyaws[i] / max(1e-6, ts[i + 1] - ts[i]) for i in range(len(dyaws))]
        m["yaw_rate_max_dps"] = round(max(abs(v) for v in yr), 1)
        m["yaw_rate_std_dps"] = round(_stdev(yr), 1)
        m["yaw_step_max_deg"] = round(max(abs(v) for v in dyaws), 2)
    # attitude
    m["upz_min"] = round(min(upz), 3)
    m["upz_max"] = round(max(upz), 3)
    m["upz_std"] = round(_stdev(upz), 4)
    m["roll_pitch_proxy_deg_max"] = round(math.degrees(math.acos(max(-1.0, min(1.0, min(upz))))), 1)
    # units: contact / load / travel / steer
    cont = [sum(int(u.get("contact", 0) or 0) for u in s["units"]) for s in samples if s["units"]]
    loads = [sum(u.get("load", 0.0) or 0.0 for u in s["units"]) for s in samples if s["units"]]
    if cont:
        m["contacts_min"] = min(cont)
        m["contacts_max"] = max(cont)
        m["units_per_sample"] = len(samples[0]["units"])
        m["samples_with_lost_contact"] = sum(1 for c in cont if c < len(samples[0]["units"]))
        m["samples_all_airborne"] = sum(1 for c in cont if c == 0)
    if loads:
        m["load_total_min_kg"] = round(min(loads), 1)
        m["load_total_max_kg"] = round(max(loads), 1)
        m["load_total_std_kg"] = round(_stdev(loads), 1)
    per_unit = {}
    for bi in range(len(units0)):
        tr = [u.get("travel") for s in samples for u in s["units"] if u.get("block") == units0[bi].get("block") and u.get("travel") is not None]
        st_ = [u.get("steer") for s in samples for u in s["units"] if u.get("block") == units0[bi].get("block") and u.get("steer") is not None]
        ct = [int(u.get("contact", 0) or 0) for s in samples for u in s["units"] if u.get("block") == units0[bi].get("block")]
        if tr:
            per_unit[str(units0[bi].get("block"))] = {
                "type": units0[bi].get("type"), "travel_min": round(min(tr), 1), "travel_max": round(max(tr), 1),
                "steer_min": round(min(st_), 1) if st_ else None, "steer_max": round(max(st_), 1) if st_ else None,
                "contact_frac": round(sum(ct) / max(1, len(ct)), 2),
            }
    m["units_detail"] = per_unit
    pw = [s["f"].get("power") for s in samples if isinstance(s["f"].get("power"), (int, float))]
    if pw:
        m["power_max_w"] = round(max(pw), 1)
    av = [s["f"].get("avg") for s in samples if isinstance(s["f"].get("avg"), (int, float))]
    if av:
        m["avg_power_first_last"] = [round(av[0], 1), round(av[-1], 1)]
    m["z_curve"] = [round(p[2], 1) for p in xs]
    m["speed_curve_kmh"] = [round(v, 2) for v in speeds_rep]
    m["yaw_curve_deg"] = [round(v, 1) for v in yaws]
    m["upz_curve"] = [round(v, 3) for v in upz]
    m["contacts_curve"] = cont
    return m


# ---------------------------------------------------------------------------- ExoVehTrace (generic, auto-detect)
def _track_names(prefixes, cols):
    """Find a (x, y, z) column triplet for a track prefix such as actor / sim / cam."""
    low = {c.lower(): c for c in cols}
    cands = []
    for px in prefixes:
        tris = []
        for sx, sy, sz in (("x", "y", "z"), ("_x", "_y", "_z"), ("posx", "posy", "posz"), ("pos_x", "pos_y", "pos_z")):
            nx, ny, nz = px + sx, px + sy, px + sz
            if nx in low and ny in low and nz in low:
                tris = [low[nx], low[ny], low[nz]]
                break
        if tris:
            cands.append((px, tris))
    return cands


def _track_metrics(ts, pts, moving=None):
    """Frame-step metrics of a 3D track.  `moving` (list[bool] per frame, e.g. sim speed > 25 cm/s) restricts the
    stair-step / jitter metrics to frames where the vehicle is actually being driven, so parked / floating-at-rest /
    sitting periods do not count as 'zero steps'.
      zero_step_frac / zero_run_max_s / zero_run_max_frames : zero-motion frames (step < 0.05 cm) inside moving runs
      jitter_rms_cm / jitter_ratio : RMS residual from a centred 0.1 s moving average of the track (per axis), and the
          same normalised by (mean moving speed * median frame dt) = wobble expressed in 'frames of travel' (a 120 Hz
          fixed-step sim on a 60-144 Hz display gives ratio ~0.3-0.6; a 10 Hz stair-step gives ratio >> 5)
      dv_std_cms / dv_max_abs_cms : std / max of frame-to-frame speed deltas (includes real acceleration changes)
      max_jump_over_median : max single-frame step / median step (moving pairs)
    """
    n = len(pts)
    if n < 3:
        return None
    if moving is None:
        moving = [True] * n
    steps, dts, vs, pairs, idx_steps = [], [], [], [], []
    for i in range(1, n):
        dt = ts[i] - ts[i - 1]
        if dt <= 0:
            continue
        d = math.dist(pts[i], pts[i - 1])
        steps.append(d)
        dts.append(dt)
        vs.append(d / dt)
        ok = bool(moving[i - 1] and moving[i])
        pairs.append(ok)
        idx_steps.append(i)
    if len(steps) < 2:
        return None
    mv_all = pystat.mean(vs)
    dt_med = pystat.median(dts)
    msteps = [d for d, ok in zip(steps, pairs) if ok]
    mvs = [v for v, ok in zip(vs, pairs) if ok]
    mdts = [dt for dt, ok in zip(dts, pairs) if ok]
    mv = pystat.mean(mvs) if mvs else 0.0
    out = {
        "n": n, "dur_s": round(ts[-1] - ts[0], 3), "dt_mean": round(pystat.mean(dts), 5), "dt_std": round(_stdev(dts), 5),
        "dt_max": round(max(dts), 4),
        "speed_mean_cms": round(mv_all, 2), "speed_max_cms": round(max(vs), 2),
        "moving_frames": len(msteps), "moving_frac": round(len(msteps) / max(1, len(steps)), 3),
    }
    if len(msteps) >= 4:
        out["speed_moving_mean_cms"] = round(mv, 2)
        out["speed_moving_std_cms"] = round(_stdev(mvs), 2)
        # zero-step frames inside moving runs
        runs, run = [], 0
        for i, ok in zip(idx_steps, pairs):
            if not ok:
                if run:
                    runs.append(run)
                run = 0
                continue
            if steps[idx_steps.index(i)] < 0.05:
                run += 1
            else:
                if run:
                    runs.append(run)
                run = 0
        if run:
            runs.append(run)
        # (rebuild cleanly: walk pairs with their step)
        runs, run = [], 0
        for d, ok in zip(steps, pairs):
            if not ok:
                if run:
                    runs.append(run)
                run = 0
                continue
            if d < 0.05:
                run += 1
            else:
                if run:
                    runs.append(run)
                run = 0
        if run:
            runs.append(run)
        zero_cnt = sum(runs)
        out["zero_step_frac"] = round(zero_cnt / len(msteps), 4)
        out["zero_runs"] = len(runs)
        out["zero_run_max_frames"] = max(runs) if runs else 0
        out["zero_run_max_s"] = round((max(runs) if runs else 0) * dt_med, 4)
        out["zero_run_mean_s"] = round(pystat.mean(runs) * dt_med, 4) if runs else 0.0
        out["step_cm_mean"] = round(pystat.mean(msteps), 4)
        out["step_cm_median"] = round(pystat.median(msteps), 4)
        out["step_cm_max"] = round(max(msteps), 4)
        med = pystat.median(msteps)
        out["max_jump_over_median"] = round(max(msteps) / med, 2) if med > 0.02 else None
        # velocity deltas over consecutive moving pairs
        dvs = [mvs[i] - mvs[i - 1] for i in range(1, len(mvs))]
        if dvs:
            out["dv_mean_cms"] = round(pystat.mean(dvs), 3)
            out["dv_std_cms"] = round(_stdev(dvs), 3)
            out["dv_max_abs_cms"] = round(max(abs(v) for v in dvs), 3)
            mad = pystat.median([abs(v) for v in dvs])
            out["dv_mad_cms"] = round(mad, 3)
            out["dv_spikes_over_4mad"] = sum(1 for v in dvs if abs(v) > max(0.5, 4.0 * mad))
        # jitter: residual from a centred 0.1 s moving average inside contiguous moving runs
        h = max(1, int(round(0.05 / max(1e-4, dt_med))))
        res2, rmax, cnt = 0.0, 0.0, 0
        i = 1
        while i < n:
            if not (moving[i - 1] and moving[i]):
                i += 1
                continue
            j = i
            while j + 1 < n and moving[j] and moving[j + 1]:
                j += 1
            # run is frames [i-1 .. j]
            a, b = i - 1, j
            if b - a + 1 >= 2 * h + 3:
                for k in range(a + h, b - h + 1):
                    for ax in range(3):
                        avg = sum(pts[q][ax] for q in range(k - h, k + h + 1)) / (2 * h + 1)
                        r = pts[k][ax] - avg
                        res2 += r * r
                        if abs(r) > rmax:
                            rmax = abs(r)
                    cnt += 1
            i = j + 1
        if cnt > 0:
            rms = math.sqrt(res2 / cnt)
            out["jitter_rms_cm"] = round(rms, 4)
            out["jitter_max_cm"] = round(rmax, 4)
            out["jitter_ratio"] = round(rms / max(1e-6, mv * dt_med), 3)
            out["jitter_window_frames"] = 2 * h + 1
    return out


def _yaw_metrics(ts, yaws):
    if len(yaws) < 3:
        return None
    rates, dys = [], []
    for i in range(1, len(yaws)):
        dt = ts[i] - ts[i - 1]
        if dt <= 0:
            continue
        dy = wrap180(yaws[i] - yaws[i - 1])
        dys.append(dy)
        rates.append(dy / dt)
    if len(rates) < 2:
        return None
    dr = [rates[i] - rates[i - 1] for i in range(1, len(rates))]
    return {
        "yaw_total_deg": round(sum(dys), 2), "yaw_rate_mean_dps": round(pystat.mean(rates), 2),
        "yaw_rate_std_dps": round(_stdev(rates), 2), "yaw_rate_max_dps": round(max(abs(v) for v in rates), 2),
        "yaw_step_max_deg": round(max(abs(v) for v in dys), 3),
        "yaw_rate_jitter_dps_per_frame": round(_stdev(dr), 3),
    }


def _att_metrics(ts, angs):
    """Frame-to-frame attitude (yaw/pitch/roll in degrees) jitter: std of per-frame deltas and of their change."""
    if len(angs) < 4:
        return None
    d = [wrap180(angs[i] - angs[i - 1]) for i in range(1, len(angs))]
    dd = [d[i] - d[i - 1] for i in range(1, len(d))]
    return {"total_deg": round(sum(d), 2), "step_abs_max_deg": round(max(abs(v) for v in d), 3),
            "step_std_deg": round(_stdev(d), 3), "dd_std_deg": round(_stdev(dd), 3)}


def parse_trace(A):
    """Parse VEH-CORE ExoVehTrace log lines (Stage 5.9, ExoConstructionSubsystem.cpp TickVehicleTrace):
         ExoVehTrace: started structure <sid> for <s> s -> <csv>
         ExoVehTrace: t=0.0160 sim=(x,y,z,yaw,pitch,roll) pred=(x,y,z,yaw,pitch,roll) actor=(x,y,z,yaw,pitch,roll)
                      cam=(x,y,z,yaw,pitch) simv=(vx,vy,vz) angv=(wx,wy,wz) seat=0
         ExoVehTrace: finished|stopped structure <sid> ...
       Tracks: actor (smoothed actor transform), sim (authoritative 120 Hz state), pred (client motion target), cam;
       `moving` mask = authoritative sim speed > 25 cm/s (rest / parked / floating-at-rest frames are excluded from the
       stair-step & jitter metrics).  Seated-only sub-tracks (seat=1) give the in-seat camera / actor smoothness."""
    lines = A["trace_lines"]
    if not lines:
        return {"available": False, "blocks": []}
    blocks = []
    cur = None
    for (tw, frame, msg) in lines:
        body = msg.split("ExoVehTrace", 1)[1].lstrip(": ").strip()
        m = re.match(r"started structure (\d+) for ([\d.]+) s", body)
        if m:
            cur = {"sid": int(m.group(1)), "want_s": float(m.group(2)), "rows": [], "finished": False}
            blocks.append(cur)
            continue
        m = re.match(r"(?:finished|stopped) structure (\d+)", body)
        if m:
            if cur is not None and int(m.group(1)) == cur["sid"]:
                cur["finished"] = True
            cur = None
            continue
        if body.startswith("t=") and cur is not None:
            mt = re.match(r"t=([-+0-9.eE]+)", body)
            row = {"t": _to_float(mt.group(1))}
            for key in ("sim", "pred", "actor", "cam", "simv", "angv"):
                mm = re.search(key + r"=\(([^)]*)\)", body)
                if mm:
                    row[key] = [_to_float(v) for v in mm.group(1).split(",")]
            ms = re.search(r"seat=(\d+)", body)
            row["seat"] = int(ms.group(1)) if ms else 0
            if row["t"] is not None and "actor" in row and "sim" in row:
                cur["rows"].append(row)
    out_blocks = []
    for b in blocks:
        rows = b["rows"]
        ent = {"sid": b["sid"], "want_s": b["want_s"], "rows": len(rows), "finished": b["finished"], "tracks": {}}
        if len(rows) < 3:
            out_blocks.append(ent)
            continue
        ts = [r["t"] for r in rows]
        n = len(rows)
        ent["dur_s"] = round(ts[-1] - ts[0], 3)
        ent["seat_rows"] = sum(1 for r in rows if r.get("seat"))
        # authoritative moving mask: sim step speed > 25 cm/s
        moving = [False] * n
        for i in range(1, n):
            dt = ts[i] - ts[i - 1]
            if dt > 0 and "sim" in rows[i] and "sim" in rows[i - 1]:
                moving[i] = (math.dist(rows[i]["sim"][:3], rows[i - 1]["sim"][:3]) / dt) > 25.0
        seat_moving = [mv and bool(r.get("seat")) for mv, r in zip(moving, rows)]
        ent["moving_frames"] = sum(1 for x in moving if x)
        for key, label in (("actor", "actor"), ("sim", "sim"), ("pred", "pred"), ("cam", "cam")):
            pp = [(r[key][0], r[key][1], r[key][2]) for r in rows if key in r and len(r[key]) >= 3]
            if len(pp) == n:
                tm = _track_metrics(ts, pp, moving)
                if tm:
                    ent["tracks"][label + ":" + key] = tm
        for key in ("actor", "sim", "pred"):
            for ci, cname in ((3, "yaw"), (4, "pitch"), (5, "roll")):
                vals = [r[key][ci] for r in rows if key in r and len(r[key]) > ci]
                if len(vals) == n:
                    am = _att_metrics(ts, vals)
                    if am:
                        ent["tracks"]["att:%s_%s" % (key, cname)] = am
        seat_idx = [i for i, r in enumerate(rows) if r.get("seat")]
        if len(seat_idx) >= 6:
            sts = [ts[i] for i in seat_idx]
            smask = [moving[i] for i in seat_idx]
            for key, label in (("cam", "camera_seated"), ("actor", "actor_seated")):
                pp = [(rows[i][key][0], rows[i][key][1], rows[i][key][2]) for i in seat_idx if key in rows[i]]
                if len(pp) == len(seat_idx):
                    tm = _track_metrics(sts, pp, smask)
                    if tm:
                        ent["tracks"][label + ":" + key] = tm
            # in-seat camera yaw jitter while moving and seated
            cv = [rows[i]["cam"][3] for i in seat_idx if len(rows[i].get("cam", [])) > 3]
            if len(cv) == len(seat_idx):
                am = _att_metrics(sts, cv)
                if am:
                    ent["tracks"]["att:camera_seated_yaw"] = am
                am2 = _att_metrics([ts[i] for i, mv in zip(seat_idx, smask) if mv], [v for v, mv in zip(cv, smask) if mv])
                if am2:
                    ent["tracks"]["att:camera_seated_yaw_moving"] = am2
        def lag(k1, k2, mask=None):
            ds = []
            for i, r in enumerate(rows):
                if mask is not None and not mask[i]:
                    continue
                if k1 in r and k2 in r and len(r[k1]) >= 3 and len(r[k2]) >= 3:
                    ds.append(math.dist(tuple(r[k1][:3]), tuple(r[k2][:3])))
            if len(ds) < 3:
                return None
            return {"mean": round(pystat.mean(ds), 3), "std": round(_stdev(ds), 3), "max": round(max(ds), 3), "frames": len(ds)}
        am = ent["tracks"].get("actor:actor", {})
        vmov = max(1e-6, am.get("speed_moving_mean_cms", 1.0))
        vmax_s = max(1e-6, am.get("speed_max_cms", 1.0))
        for (k1, k2, nm, mask) in (("pred", "sim", "pred_vs_sim_lag_cm", None), ("actor", "sim", "sim_actor_lag_cm", None),
                                   ("actor", "pred", "actor_vs_pred_lag_cm", None), ("cam", "actor", "cam_vs_actor_lag_cm", seat_idx and [bool(r.get("seat")) for r in rows] or None)):
            lg = lag(k1, k2, mask)
            if lg:
                lg["lag_time_s"] = round(lg["max"] / vmax_s, 4)   # max lag expressed as travel time at the block's top speed
                ent[nm] = lg
        out_blocks.append(ent)
    return {"available": True, "lines": len(lines), "blocks": out_blocks}


# ============================================================================ report helpers
CHECKS = []
PUBLISH = [True]


def check(name, ok, detail=""):
    CHECKS.append((name, bool(ok), detail))
    say("%s %s%s" % ("PASS" if ok else "FAIL", name, (" :: " + detail) if detail else ""))
    return bool(ok)


def info_check(name, detail):
    CHECKS.append((name, None, detail))
    say("INFO %s :: %s" % (name, detail))


def seg_specs():
    return [
    # (segment name, sid, label, kind)
    ("seat_spawn_rest", SEAT_SID[0], "fresh rover at rest before sitting (seat test)", "rest"),
    ("slope_long_settle", 1, "slope-only pass: rover at rest on the hillside", "rest"),
    ("slope_long_drive", 1, "slope-only pass: rover under throttle 1 for ~16 s on the hillside", "fwd"),
    ("rb_fwd", 1, "UI-pass rover: throttle 1 straight from spawn (test B)", "fwd"),
    ("rb_brake", 1, "UI-pass rover: brake from moderate speed on the hillside (test B)", "brake"),
    ("rover_rest", 1, "rover parked at spawn", "rest"),
    ("rover_fwd", 1, "rover throttle 1, straight (QA input refreshed)", "fwd"),
    ("rover_coast", 1, "rover coast, throttle 0 (info-only 0.2 s polling)", "coast"),
    ("rover_steer", 1, "rover throttle 1 + steer 1", "steer"),
    ("rover_brake", 1, "rover brake", "brake"),
    ("tracked_rest", 2, "tracked parked at spawn", "rest"),
    ("tracked_fwd", 2, "tracked throttle 1, straight", "fwd"),
    ("tracked_stop1", 2, "tracked brake before pivot", "stop"),
    ("tracked_pivot", 2, "tracked neutral pivot (throttle 0, steer 1)", "pivot"),
    ("tracked_fwdsteer", 2, "tracked throttle 1 + steer 1", "steer"),
    ("tracked_brake", 2, "tracked brake", "brake"),
    ("seat_after", SEAT_SID[0], "seat-test rover during/after real-keyboard driving (W/A/Space)", "seat"),
    ("bumpy_settle", 3, "bumpy build settle (rest)", "rest"),
    ("bumpy_drive", 3, "bumpy terrain drive (throttle 1)", "fwd"),
    ("water_settle", 4, "water build settle (floating at rest)", "rest"),
    ("water_drive", 4, "water float / swim (throttle 1 straight, then + steer 1)", "water"),
    ("stone_settle", 5, "stone build settle (sinking)", "rest"),
    ("stone_drive", 5, "stone heavy hull under throttle in deep water (sinks)", "sink"),
    ("slope_settle", 6, "slope build settle (parking brake on hillside)", "rest"),
    ("slope_drive", 6, "slope rover under throttle on hillside", "fwd"),
    ]


SEG_SPECS = []


def fmt_row(name, m):
    if not m:
        return "%-16s  (no samples)" % name
    return ("%-16s n=%-3d dur=%5.1fs dt=%.3f(max %.2f) dist=%6.0fcm net=%5.0fcm  v_ground=%5.1f/%-5.1fcm/s  "
            "v_rep=%5.2f..%5.2f km/h  zero=%s stepCV=%s accelMax=%s  yaw=%6.1fdeg rateMax=%s  upZ=[%.3f..%.3f]  "
            "contactMin=%s lost=%s/%s  load=[%s..%s]kg") % (
        name, m["n"], m["dur_s"], m.get("dt_mean", 0), m.get("dt_max", 0), m["dist_cm"], m["net_h_cm"],
        m.get("ground_speed_mean_cms", 0), m.get("ground_speed_max_cms", 0),
        m.get("reported_speed_signed_first_last", [0, 0])[0], m.get("reported_speed_signed_first_last", [0, 0])[1],
        m.get("zero_step_frac"), m.get("step_cv"), m.get("accel_max_cms2"),
        m.get("yaw_total_deg", 0), m.get("yaw_rate_max_dps"), m["upz_min"], m["upz_max"],
        m.get("contacts_min"), m.get("samples_with_lost_contact", 0), m["n"],
        m.get("load_total_min_kg"), m.get("load_total_max_kg"))


def build_checks(A, SEG, trace_res, spawns_by_kind):
    marks = A["marks"]
    txt = log_text()
    have = lambda n: n in marks

    # ---------------- spawn / existence
    sp = {s["kind"] + str(s["sid"]): s for s in A["spawns"]}
    check("rover spawned by ExoVehBuildTest (structure 1)", any(s["kind"] == "rover" and s["sid"] == 1 for s in A["spawns"]),
          "; ".join("%s->%d (%d blocks)" % (s["kind"], s["sid"], s["blocks"]) for s in A["spawns"]))
    m = SEG.get("rover_rest")
    if m:
        check("rover at rest: 4 wheel units, active, all in contact, near upright (upZ > 0.95)", m["units"] == 4 and m["spawn"].get("active") == 1 and m.get("contacts_min") == 4 and m.get("upz_min", 0) > 0.95,
              "units=%s active=%s contactMin=%s upZ=[%.3f..%.3f] tilt<=%.0f deg" % (m["units"], m["spawn"].get("active"), m.get("contacts_min"), m.get("upz_min", 0), m.get("upz_max", 0), m.get("roll_pitch_proxy_deg_max", 0)))
        check("rover at rest: speed ~ 0", abs(m.get("reported_speed_mean_kmh", 9)) < 0.5, "|speed| mean=%.2f km/h" % abs(m.get("reported_speed_mean_kmh", 9)))
    # ---------------- rover driving
    m = SEG.get("rover_fwd")
    if m:
        vmax = m.get("reported_speed_max_kmh", 0)
        check("rover drives forward under ExoVehInput (max speed > 1.5 km/h, > 80 cm along heading, >= 3 wheels contact)",
              vmax > 1.5 and m.get("fwd_progress_cm", 0.0) > 80.0 and m.get("contacts_min", 0) >= 3,
              "vmax=%.2f km/h fwd_progress=%.0f cm (net %.0f, path %.0f) contacts min/max=%s/%s speedCurve=%s" % (
                  vmax, m.get("fwd_progress_cm", 0.0), m["net_h_cm"], m["dist_cm"], m.get("contacts_min"), m.get("contacts_max"), m["speed_curve_kmh"]))
        cur = m.get("speed_curve_kmh", [])
        sign_ok = all(v >= -0.5 for v in cur) and (cur[-1] > 0 if cur else False)
        check("rover forward: reported speed stays positive & finite (no sign inversion / reset while throttle=1)", sign_ok, "curve=%s" % cur)
        info_check("smoothness[rover_fwd]", "dt=%s s  step_cv=%s  accelMax=%s cm/s2  accelStd=%s  speed_drop_frac=%s  zero_frac=%s  upZ_std=%.4f  yawStd=%s deg/s" % (
            m.get("dt_mean"), m.get("step_cv"), m.get("accel_max_cms2"), m.get("accel_std_cms2"), m.get("speed_drop_frac"), m.get("zero_step_frac"), m.get("upz_std", 0), m.get("yaw_rate_std_dps")))
    m = SEG.get("rover_coast")
    if m:
        info_check("smoothness[rover_coast 0.2s poll]", "n=%d dt=%.3f(max %.2f) step_cv=%s zero_frac=%s accelMax=%s speed=%s" % (
            m["n"], m.get("dt_mean", 0), m.get("dt_max", 0), m.get("step_cv"), m.get("zero_step_frac"), m.get("accel_max_cms2"), m.get("speed_curve_kmh")))
    m = SEG.get("rover_steer")
    if m:
        st_ok = any((u.get("steer_max") or 0) > 15.0 for u in m["units_detail"].values())
        check("rover steering: front wheels steer (> 15 deg) and hull yaws (> 5 deg)", st_ok and abs(m.get("yaw_total_deg", 0)) > 5.0,
              "yaw total=%.1f deg rateMax=%s units=%s" % (m.get("yaw_total_deg", 0), m.get("yaw_rate_max_dps"), {k: (v.get("steer_max"), v.get("contact_frac")) for k, v in m["units_detail"].items()}))
    m = SEG.get("rover_brake")
    if m:
        check("rover brake stops the vehicle within ~2 s (|speed| < 0.5 km/h) — test A brakes at ~20 km/h on the hillside descent",
              abs(m.get("reported_speed_signed_first_last", [0, 0])[-1]) < 0.5,
              "curve=%s km/h, dz=%.0f cm during brake (downhill)" % (m.get("speed_curve_kmh"), m.get("dz_cm", 0)))
    m = SEG.get("rb_brake")
    mb = SEG.get("rb_fwd")
    if m:
        v_in = (mb.get("speed_curve_kmh") or [0])[-1] if mb else None
        check("rover brake from moderate speed on the spawn hillside (test B, ~3.6 s brake) stops the vehicle (|speed| < 0.5 km/h)",
              abs(m.get("reported_speed_signed_first_last", [0, 0])[-1]) < 0.5,
              "speed into brake=%s km/h, curve=%s km/h, dz=%.0f cm, contacts=%s" % (v_in, m.get("speed_curve_kmh"), m.get("dz_cm", 0), m.get("contacts_curve")))
    # ---------------- tracked
    if not ARGS.ui_run:
        check("tracked spawned by ExoVehBuildTest (structure 2)", any(s["kind"] == "tracked" and s["sid"] == 2 for s in A["spawns"]))
    m = SEG.get("tracked_rest")
    if m:
        check("tracked at rest: 2 track units, active, in contact", m["units"] == 2 and m["spawn"].get("active") == 1 and (m.get("contacts_min") or 0) >= 2,
              "units=%s contacts=%s upZ=[%.3f..%.3f]" % (m["units"], m.get("contacts_curve"), m.get("upz_min", 0), m.get("upz_max", 0)))
    m = SEG.get("tracked_fwd")
    if m:
        check("tracked drives forward (max speed > 1.5 km/h, > 80 cm along heading)", m.get("reported_speed_max_kmh", 0) > 1.5 and m.get("fwd_progress_cm", 0.0) > 80.0,
              "vmax=%.2f km/h curve=%s fwd_progress=%.0f cm (net %.0f, path %.0f)" % (m.get("reported_speed_max_kmh", 0), m.get("speed_curve_kmh"), m.get("fwd_progress_cm", 0.0), m["net_h_cm"], m["dist_cm"]))
    m = SEG.get("tracked_pivot")
    if m:
        # yaw over the first 2 s of the pivot segment
        yaws = m["yaw_curve_deg"]
        ts = None
        sm = seg_samples(A, "tracked_pivot", 2)
        ts = [s["t"] for s in sm]
        yaw2 = None
        if len(sm) >= 2:
            t0 = ts[0]
            last = 0
            for i in range(len(ts)):
                if ts[i] - t0 <= 2.0:
                    last = i
            if last > 0:
                yaw2 = abs(wrap180(yaws[last] - yaws[0]))
        tot = abs(m.get("yaw_total_deg", 0))
        detail = "yaw_2s=%s deg, yaw_total=%.1f deg over %.1f s, rateMax=%s deg/s, curve=%s" % (
            ("%.1f" % yaw2) if yaw2 is not None else "n/a", m.get("yaw_total_deg", 0), m["dur_s"], m.get("yaw_rate_max_dps"), yaws)
        if MODE == "final":
            check("tracked neutral pivot >= 30 deg in 2 s with default power", (yaw2 or 0) >= 30.0, detail)
        else:
            info_check("tracked neutral pivot (baseline measurement)", detail)
    m = SEG.get("tracked_fwdsteer")
    if m:
        check("tracked differential steer yaws the hull while driving (> 5 deg)", abs(m.get("yaw_total_deg", 0)) > 5.0,
              "yaw total=%.1f deg rateMax=%s curve=%s" % (m.get("yaw_total_deg", 0), m.get("yaw_rate_max_dps"), m.get("speed_curve_kmh")))
    m = SEG.get("tracked_brake")
    if m:
        check("tracked brake stops the vehicle (|speed| < 0.5 km/h)", abs(m.get("reported_speed_signed_first_last", [0, 0])[-1]) < 0.5, "curve=%s" % m.get("speed_curve_kmh"))

    # ---------------- settings
    vlog = [ln for ln in txt.splitlines() if "VehSettings:" in ln]
    info_check("settings (ExoVehSet) log lines", "%d VehSettings lines" % len(vlog) + (" :: " + vlog[-1].split("LogExoWorld: ")[-1][:140] if vlog else ""))
    rset = [x for x in A["samples"] if x["sid"] == 1 and (marks.get("rover_set") and marks.get("rover_stop") and marks["rover_stop"][0] < x["i"] < marks["rover_set"][0])]
    prev = [x for x in A["samples"] if x["sid"] == 1 and marks.get("rover_stop") and marks.get("rover_set") and marks["rover_stop"][0] - 4 < x["i"] < marks["rover_stop"][0]]
    if rset and prev and rset[-1]["units"] and prev[-1]["units"]:
        t_a = [u.get("travel") for u in prev[-1]["units"]]
        t_b = [u.get("travel") for u in rset[-1]["units"]]
        check("settings: stiffness 2.0 + ride height +1 on wheel block 0 change its travel", len(t_b) >= 4 and t_b[0] is not None and t_a[0] is not None and abs(t_b[0] - t_a[0]) > 0.5,
              "travel before=%s after=%s cm" % (t_a, t_b))

    # ---------------- pilot panel
    if not ARGS.skip_panel:
        check("UI: pilot panel opened (ExoPilotPanel + QABaseTab 4)", "ExoPilotPanel: open=1 structure=1" in txt or "ExoPilotPanel: open=1" in txt,
              next((ln.split("LogExoWorld: ")[-1][:120] for ln in txt.splitlines() if "ExoPilotPanel:" in ln), "no ExoPilotPanel log"))
    # ---------------- Movement tab interaction pass (--ui-run): real clicks on unit chip / presets / sliders
    if "ui_panel" in marks:
        sel = [ln.split("ExoWorld: ")[-1][:130] for ln in txt.splitlines() if "movement tab selected unit block=" in ln]
        pre = [ln.split("ExoWorld: ")[-1][:130] for ln in txt.splitlines() if "vehicle preset" in ln and "applied" in ln]
        setr = [ln for ln in txt.splitlines() if "SetVehicleSettings request" in ln]
        vs = [ln for ln in txt.splitlines() if "VehSettings:" in ln]
        check("UI Movement: clicking unit chip K2 selects another unit (log 'movement tab selected unit block=')", len(sel) >= 1, " | ".join(sel[:4]))
        check("UI Movement: clicking presets applies them (log 'vehicle preset N applied', >1 unit)", len(pre) >= 1, " | ".join(pre[:4]))
        check("UI Movement: clicking quick/unit sliders sends SetVehicleSettings requests (>= 6)", len(setr) >= 6,
              "%d requests; last: %s" % (len(setr), " | ".join(ln.split("ExoUI: ")[-1][:90] for ln in setr[-3:])))
        check("UI Movement: server applied the changes (VehSettings: log lines >= 6)", len(vs) >= 6, "%d VehSettings lines; last: %s" % (len(vs), (vs[-1].split("LogExoWorld: ")[-1][:110] if vs else "none")))
    # ---------------- pilot seat real keyboard
    drv = A["vehdrive"]
    if (not ARGS.skip_seat) and not ARGS.ui_run:
        ssid = SEAT_SID[0]
        rejected = [ln.split("LogExoWorld: ")[-1][:140] for ln in txt.splitlines() if "SitSeat rejected" in ln]
        seated = [ln.split("LogExoNet: ")[-1][:120] for ln in txt.splitlines() if "Client_OnPilotSeatChanged" in ln and "seated=1" in ln]
        check("pilot seat: ExoSitSeat sat the player in structure %d (not rejected)" % ssid,
              ("Client_OnPilotSeatChanged" in txt and "seated=1 structure=%d " % ssid in txt), "; ".join(seated) or ("REJECTED: " + "; ".join(rejected) if rejected else "no seated log"))
        drv_s = [ln for ln in drv if ("structure %d " % ssid) in ("structure " + ln[2])]
        w_ok = any("input throttle=1" in ln[2] for ln in drv_s)
        check("pilot seat: holding W sends throttle=1 (VehDrive)", w_ok, " | ".join(ln[2][:80] for ln in drv_s[:4]))
        steer_ok = any(("steer=1" in ln[2] or "steer=-1" in ln[2]) and "throttle=1" in ln[2] for ln in drv_s)
        check("pilot seat: W + A sends throttle=1 with steer!=0 (VehDrive)", steer_ok, " | ".join(ln[2][:80] for ln in drv_s[4:12]))
        brk_ok = any(("brake=1" in ln[2] or "brake=0.5" in ln[2] or "brake=0.8" in ln[2] or "brake=0.6" in ln[2] or "brake=0.4" in ln[2]) for ln in drv_s)
        check("pilot seat: Space sends brake>0 (VehDrive)", brk_ok, " | ".join(ln[2][:80] for ln in drv_s[-8:]))
        neutral_ok = any("neutral" in ln[2] for ln in drv_s)
        check("pilot seat: releasing keys / standing up (F) sends neutral VehicleInput", neutral_ok, " | ".join(ln[2][:80] for ln in drv_s[-3:]))
        panel_toggle = txt.count("pilot panel closed") + txt.count("pilot panel opened")
        info_check("pilot panel K-toggles / opens logged", "%d open/close events: %s" % (panel_toggle, " | ".join(ln.split("ExoUI: ")[-1][:100].strip() for ln in txt.splitlines() if "ExoUI: pilot panel" in ln)))
        m = SEG.get("seat_after")
        if m:
            info_check("seat driving effect (rover after W/A/Space)", "speed first/last=%s km/h z=[%.0f..%.0f] contacts=%s" % (m.get("reported_speed_signed_first_last"), m.get("z_min", 0), m.get("z_max", 0), m.get("contacts_curve")))
    # ---------------- terrain scenarios (final build: bumpy=3, water=4, stone=5, slope=6)
    if MODE == "final" and not ARGS.skip_terrain and not ARGS.ui_run and not ARGS.water_shot and not ARGS.slope_run:
        sp_txt = "; ".join("%s->%d (%d/%d blocks)" % (s["kind"], s["sid"], s["blocks"], s["total"]) for s in A["spawns"])
        for kind, sid in (("bumpy", 3), ("water", 4), ("stone", 5), ("slope", 6)):
            spk = [s for s in A["spawns"] if s["kind"] == kind]
            check("terrain scenario ExoVehBuildTest %s spawned as structure %d" % (kind, sid), bool(spk) and spk[0]["sid"] == sid, sp_txt or "no spawn log")
        for needle, label in (("water scenario in water at", "water: spawned in a deep water body (depth >= 2 m)"),
                              ("stone scenario in water at", "stone: spawned in a deep water body (depth >= 2 m)"),
                              ("slope scenario at", "slope: placed on a 7..20 deg hillside")):
            check("terrain setup %s" % label, needle in txt,
                  next((ln.split("LogExoWorld: ")[-1][:130] for ln in txt.splitlines() if needle in ln), "no scenario log line"))
        m = SEG.get("bumpy_drive")
        if m:
            check("bumpy: rover drives over uneven ground - never all wheels airborne, no flip (upZ>0.7), > 80 cm along heading",
                  m.get("samples_all_airborne", 1) == 0 and m.get("upz_min", 0) > 0.7 and m.get("fwd_progress_cm", 0) > 80.0 and m.get("reported_speed_max_kmh", 0) > 1.5,
                  "vmax=%.2f km/h fwd_progress=%.0f cm path=%.0f contacts=%s airborne_samples=%s upZ=[%.3f..%.3f] step_cv=%s speedCurve=%s" % (
                      m.get("reported_speed_max_kmh", 0), m.get("fwd_progress_cm", 0), m["dist_cm"], m.get("contacts_curve"), m.get("samples_all_airborne"),
                      m.get("upz_min", 0), m.get("upz_max", 0), m.get("step_cv"), m.get("speed_curve_kmh")))
        mw, mdw = SEG.get("water_settle"), SEG.get("water_drive")
        if mw:
            zc = mw.get("z_curve", [0])
            check("water: wooden rover floats steadily at rest (0 terrain contacts, upZ>0.97, Z drift < 10 cm over settle)",
                  (mw.get("contacts_max", 1) == 0) and mw.get("upz_min", 0) > 0.97 and abs(mw.get("dz_cm", 99)) < 10.0,
                  "z=%s contacts=%s upZ=[%.3f..%.3f] yaw=%.1f" % (zc, mw.get("contacts_curve"), mw.get("upz_min", 0), mw.get("upz_max", 0), mw.get("yaw_total_deg", 0)))
        if mdw:
            zc = mdw.get("z_curve", [0])
            sink = max(0.0, (mw.get("z_curve") or zc)[0] - min(zc)) if zc else 999.0
            check("water: wooden rover paddles forward in water (> 50 cm along heading, stays afloat: sink < 70 cm)",
                  mdw.get("fwd_progress_cm", 0) > 50.0 and sink < 70.0,
                  "fwd=%.0f cm path=%.0f cm, z %s -> %s (max sink %.0f cm), z_curve=%s speedCurve=%s upZ=[%.3f..%.3f]" % (
                      mdw.get("fwd_progress_cm", 0), mdw["dist_cm"], zc[0] if zc else None, zc[-1] if zc else None, sink, zc, mdw.get("speed_curve_kmh"), mdw.get("upz_min", 0), mdw.get("upz_max", 0)))
            ws = [s for s in seg_samples(A, "water_drive", 4) if isinstance(s["f"].get("in"), list) and len(s["f"]["in"]) >= 2 and abs(s["f"]["in"][1]) > 0.5]
            if len(ws) >= 2:
                y0 = ws[0]["f"].get("fwdYaw", ws[0]["f"].get("yaw", 0.0)) or 0.0
                y1 = ws[-1]["f"].get("fwdYaw", ws[-1]["f"].get("yaw", 0.0)) or 0.0
                dyw = wrap180(y1 - y0)
                check("water: rover steers while afloat (yaw change > 5 deg during steer=1)", abs(dyw) > 5.0,
                      "yaw %.1f -> %.1f (delta %.1f deg) over %d samples; speedCurve=%s; upZ %.3f -> %.3f" % (
                          y0, y1, dyw, len(ws), [round(s["f"].get("speed", 0.0) or 0.0, 2) for s in ws], ws[0]["f"].get("upZ", 0), ws[-1]["f"].get("upZ", 0)))
            else:
                check("water: rover steers while afloat (yaw change > 5 deg during steer=1)", False, "no steer=1 samples captured")
        ms, md = SEG.get("stone_settle"), SEG.get("stone_drive")
        if ms or md:
            msp = re.search(r"ExoVehBuildTest: spawned 'stone' structure=\d+ blocks=\d+/\d+ at \(([-\d.]+), ([-\d.]+), ([-\d.]+)\)", txt)
            z_spawn = float(msp.group(3)) if msp else None
            z1 = ((md or {}).get("z_curve") or (ms or {}).get("z_curve") or [None])[-1]
            drop = (z_spawn - z1) if (z_spawn is not None and z1 is not None) else None
            check("water: heavy stone hull (84 blocks) sinks in deep water (Z drops >= 60 cm from spawn, rests on the bed)",
                  drop is not None and drop >= 60.0,
                  "spawn z=%s -> settle/drive z=%s (drop %s cm), settle z=%s drive z=%s, settle contacts=%s drive speed=%s" % (
                      z_spawn, z1, ("%.0f" % drop) if drop is not None else "n/a", (ms or {}).get("z_curve"), (md or {}).get("z_curve"),
                      (ms or {}).get("contacts_curve"), (md or {}).get("speed_curve_kmh")))
        ml = SEG.get("slope_long_drive")
        if ml:
            check("slope-long: rover climbs the hillside under sustained throttle (~16 s) — >= 50 cm along heading, no flip",
                  ml.get("fwd_progress_cm", 0) > 50.0 and ml.get("upz_min", 0) > 0.55 and ml.get("samples_all_airborne", 1) == 0,
                  "fwd=%.0f cm (net_h %.0f, path %.0f) dz=%.0f cm contacts=%s upZ=[%.3f..%.3f] yaw_total=%.1f deg speedCurve=%s z_curve=%s" % (
                      ml.get("fwd_progress_cm", 0), ml["net_h_cm"], ml["dist_cm"], ml.get("dz_cm", 0), ml.get("contacts_curve"), ml.get("upz_min", 0), ml.get("upz_max", 0),
                      ml.get("yaw_total_deg", 0), ml.get("speed_curve_kmh"), ml.get("z_curve")))
        ms, md = SEG.get("slope_settle"), SEG.get("slope_drive")
        if ms:
            check("slope: holds on the hillside at rest with parking brake (drift < 10 cm)", ms["dist_cm"] < 10.0,
                  "drift=%.1f cm yaw=%.1f upZ=[%.3f..%.3f] z=[%.0f..%.0f]" % (ms["dist_cm"], ms.get("yaw_total_deg", 0), ms.get("upz_min", 0), ms.get("upz_max", 0), ms.get("z_min", 0), ms.get("z_max", 0)))
        if md:
            check("slope: rover drives on the hillside under throttle (>= 50 cm, >= 2 wheels contact, no flip/airborne)",
                  abs(md.get("fwd_progress_cm", 0)) > 50.0 and md.get("contacts_min", 0) >= 2 and md.get("upz_min", 0) > 0.55 and md.get("samples_all_airborne", 1) == 0,
                  "fwd=%.0f cm path=%.0f dz=%.0f cm contacts=%s upZ=[%.3f..%.3f] speedCurve=%s" % (
                      md.get("fwd_progress_cm", 0), md["dist_cm"], md.get("dz_cm", 0), md.get("contacts_curve"), md.get("upz_min", 0), md.get("upz_max", 0), md.get("speed_curve_kmh")))
    missing = sorted(set(A["cmd_missing"]))
    info_check("console commands not recognized", ", ".join(missing) if missing else "none")
    # ---------------- run integrity: user interference (pause menu / settings) or frozen simulation
    dirty = [ln for ln in txt.splitlines() if re.search(r"display settings applied|EnterPause|ResumeFromPause|paused the game|Game Paused", ln)]
    frozen = []
    for name, sid, label, kind in seg_specs():
        if kind not in ("fwd", "steer", "pivot", "water"):
            continue
        m = SEG.get(name)
        if m and m["n"] >= 3 and m["dist_cm"] < 0.5 and abs(m.get("yaw_total_deg", 0.0)) < 0.2:
            frozen.append(name)
    check("run integrity: simulation live in all dynamic segments (no frozen/paused samples)", not frozen, "frozen segments: %s" % (frozen or "none"))
    check("run integrity: no pause menu / display-settings change during the script (user interference)", not dirty,
          "%d event(s): %s" % (len(dirty), " | ".join(l.split("LogExoWorld: ")[-1][:110] for l in dirty[:3])))
    return missing


# ============================================================================ screenshots curation
CURATED_BASE = [
    "01_rover_spawn", "03_rover_driving", "04_rover_steer", "06_tracked_spawn", "08_tracked_pivot",
    "10_panel_top", "11_panel_scroll_1", "12_panel_scroll_2", "16_seated_panel_movement",
    "18_seated_driving", "19_seated_steering", "22_seated_mouselook",
]
CURATED_FINAL = [
    "03_rover_driving", "08_tracked_pivot", "31_terrain_bumpy_drive", "33_terrain_water_float",
    "37_terrain_stone_sink", "40_terrain_slope_drive", "10_panel_top", "11_panel_scroll_1",
    "12_panel_scroll_2", "16_seated_panel_movement", "18_seated_driving", "22_seated_mouselook",
]
CURATED = CURATED_BASE if MODE == "baseline" else CURATED_FINAL


def publish_shots(max_kb=420):
    """Copy curated screenshots to Docs/Screenshots as compact PNGs (1600x900 / 1280x720, <= ~350 KB)."""
    for old in glob.glob(os.path.join(SHOTS_DIR, PREFIX + "*.png")):
        try:
            os.remove(old)
        except Exception:
            pass
    copied = []
    for nm in CURATED:
        src = os.path.join(OUT, PREFIX + nm + ".png")
        if not os.path.exists(src):
            continue
        dst = os.path.join(SHOTS_DIR, PREFIX + nm + ".png")
        try:
            img = Image.open(src).convert("RGB")
            # crop the 8 px Win10/11 window border + title bar and scale to 16:9 (1600x900 kept when already 16:9)
            w, h = img.size
            if w > 1700:
                img = img.resize((1280, 720), Image.LANCZOS)
            buf = io.BytesIO()
            img.save(buf, "PNG", optimize=True, compress_level=6)
            kb = len(buf.getvalue()) / 1024.0
            if kb > max_kb:
                img = img.resize((1280, 720), Image.LANCZOS)
                q = img.quantize(colors=256, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
                buf = io.BytesIO()
                q.save(buf, "PNG", optimize=True)
                kb = len(buf.getvalue()) / 1024.0
            with open(dst, "wb") as f:
                f.write(buf.getvalue())
            copied.append((os.path.basename(dst), round(kb)))
        except Exception as e:
            say("publish failed %s: %s" % (nm, e))
    say("curated screenshots (%d): %s" % (len(copied), copied))
    return copied


# ============================================================================ finalize
def finalize(proc, launch_ok=True, wait_note="", aborted=""):
    txt, recs = load_records()
    A = analyze(txt, recs)
    trace_res = parse_trace(A)
    SEG_SPECS[:] = seg_specs()
    SEG = {}
    for name, sid, label, kind in SEG_SPECS:
        sm = seg_samples(A, name, sid)
        if sm:
            SEG[name] = seg_metrics(sm, sid)

    spawns = A["spawns"]
    missing = build_checks(A, SEG, trace_res, spawns)
    # trace-based checks (final)
    if MODE == "final" and not ARGS.ui_run:
        blocks = trace_res.get("blocks", [])
        if not blocks:
            check("ExoVehTrace lines captured & parsed (frame-level actor/camera/sim smoothness)", False, "no ExoVehTrace lines in log (missing hook or format mismatch)")
        else:
            bad = [b for b in blocks if not b.get("tracks") or b["rows"] < 5]
            check("ExoVehTrace blocks parsed (started/finished markers, per-frame rows)", not bad,
                  "%d block(s): %s" % (len(blocks), "; ".join("sid=%s rows=%d dur=%ss seat_rows=%s%s" % (
                      b["sid"], b["rows"], b.get("dur_s"), b.get("seat_rows", 0), "" if b.get("finished") else " (auto-cut by next trace/end)") for b in blocks)))
            for b in blocks:
                sid = b.get("sid")
                for tn in ("actor:actor", "actor_seated:actor", "camera_seated:cam"):
                    tm = b["tracks"].get(tn)
                    if not tm or tm.get("moving_frames", 0) < 30 or tm.get("zero_step_frac") is None:
                        if tn == "actor:actor":
                            info_check("trace sid=%s %s: n/a (no moving frames above 25 cm/s)" % (sid, tn),
                                       "moving_frames=%s, total rows=%s" % (tm.get("moving_frames") if tm else None, b.get("rows")))
                        continue
                    if tn == "camera_seated:cam":
                        ok = (tm["zero_step_frac"] < 0.05 and tm["zero_run_max_s"] < 0.06 and tm.get("jitter_ratio", 99) < 2.0)
                        label = "in-seat camera (seat=1, moving): no stair-step, low frame jitter"
                    else:
                        ok = (tm["zero_step_frac"] < 0.05 and tm["zero_run_max_s"] < 0.06 and tm.get("jitter_ratio", 99) < 1.5)
                        label = "actor (moving): no stair-step, low frame-to-frame jitter"
                    check("trace sid=%s %s: %s" % (sid, tn, label), ok,
                          "zero_frac=%.3f zero_run_max=%.3fs(%df) jitter_rms=%.3fcm jitter_ratio=%.2f max_jump/median=%s speed=%.0f(max %.0f) cm/s dt=%.4f dv_std=%.2f dv_max=%.2f moving_frames=%d" % (
                              tm["zero_step_frac"], tm["zero_run_max_s"], tm.get("zero_run_max_frames", 0), tm.get("jitter_rms_cm", -1), tm.get("jitter_ratio", -1),
                              tm.get("max_jump_over_median"), tm.get("speed_moving_mean_cms", 0), tm.get("speed_max_cms", 0), tm["dt_mean"], tm.get("dv_std_cms", -1), tm.get("dv_max_abs_cms", -1), tm.get("moving_frames", 0)))
                for tn in ("att:actor_yaw", "att:camera_seated_yaw_moving", "att:actor_pitch", "att:actor_roll"):
                    tm = b["tracks"].get(tn)
                    if tm:
                        info_check("trace sid=%s %s" % (sid, tn), "total=%.1f deg, per-frame step std=%.3f deg, 2nd diff std=%.3f deg, max step=%.2f deg" % (
                            tm["total_deg"], tm["step_std_deg"], tm["dd_std_deg"], tm["step_abs_max_deg"]))
                for lagk, label, kind in (("sim_actor_lag_cm", "actor tracks sim", "time"), ("pred_vs_sim_lag_cm", "prediction target vs sim", "time"), ("cam_vs_actor_lag_cm", "in-seat camera rigidly follows actor", "rigid")):
                    if lagk in b:
                        lag = b[lagk]
                        if kind == "rigid":
                            if b.get("seat_rows", 0) < 30:
                                continue
                            check("trace sid=%s %s (distance std < 5 cm, no camera drift)" % (sid, label), lag["std"] < 5.0,
                                  "mean=%.2f std=%.2f max=%.2f cm over %d seated frames" % (lag["mean"], lag["std"], lag["max"], lag.get("frames", 0)))
                        else:
                            check("trace sid=%s %s: lag bounded (max < 80 cm, <= 0.15 s of travel)" % (sid, label), lag["max"] < 80.0 and lag.get("lag_time_s", 9) <= 0.15,
                                  "mean=%.2f std=%.2f max=%.2f cm = %.3f s of travel" % (lag["mean"], lag["std"], lag["max"], lag.get("lag_time_s", -1)))

    passed = sum(1 for c in CHECKS if c[1] is True)
    failed = sum(1 for c in CHECKS if c[1] is False)
    infos = sum(1 for c in CHECKS if c[1] is None)

    # ---- report file
    lines = []
    lines.append("Stage 5.8 VEHICLE QA report  [%s]" % MODE_LABEL.get(MODE, MODE))
    lines.append("time: %s   log: %s" % (time.strftime("%Y-%m-%d %H:%M:%S"), LOG))
    lines.append("launch_ok=%s  %s%s" % (launch_ok, wait_note, ("  ABORTED: " + aborted) if aborted else ""))
    lines.append("RESULT: %d passed, %d failed, %d info-only%s" % (passed, failed, infos, "" if failed == 0 else "  (not all checks passed)"))
    lines.append("")
    lines.append("---- checks ----")
    for name, ok, detail in CHECKS:
        tag = "INFO" if ok is None else ("PASS" if ok else "FAIL")
        lines.append("[%s] %s%s" % (tag, name, (" :: " + detail) if detail else ""))
    lines.append("")
    lines.append("---- ExoVehInfo segments (QAScript polling; exec delay 0.2 s -> ~0.4 s with input refresh, ~0.2 s info-only) ----")
    for name, sid, label, kind in SEG_SPECS:
        m = SEG.get(name)
        if m:
            lines.append(fmt_row(name, m))
    lines.append("")
    lines.append("---- trace metrics (ExoVehTrace) ----")
    lines.append(json.dumps(trace_res, ensure_ascii=False, indent=1) if trace_res.get("available") else "no ExoVehTrace lines in log")
    lines.append("")
    lines.append("---- spawns / missing commands / commands executed ----")
    lines.append("spawns: " + json.dumps(spawns))
    lines.append("missing commands: %s" % (missing or "none"))
    lines.append("exec counts: " + json.dumps({k.split(" ")[0]: len(v) for k, v in sorted(A["cmd_execs"].items())}))
    lines.append("VehDrive lines: %d" % len(A["vehdrive"]))
    for ln in A["vehdrive"][:60]:
        lines.append("  %.2f %s" % (ln[0], ln[2]))
    lines.append("")
    lines.append("---- marks ----")
    lines.append(" ".join("%s@%.1f" % (k, v[1]) for k, v in sorted(A["marks"].items(), key=lambda kv: kv[1][0])))
    lines.append("")
    lines.append("---- log lines of interest (tail 120) ----")
    ioi = [ln for ln in txt.splitlines() if re.search(r"ExoVehBuildTest|ExoVehTrace|ExoVehSet|VehSettings|ExoVehTeleport|ExoPilotPanel|ExoSitSeat|ExoVehInput: |not recognized|Seated|seat|PilotTest", ln)]
    for ln in ioi[-120:]:
        lines.append(ln[:260])
    with open(REPORT, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    # ---- json
    try:
        with open(METRICS, "w", encoding="utf-8") as f:
            json.dump({"mode": MODE, "time": time.strftime("%Y-%m-%d %H:%M:%S"), "aborted": aborted, "checks": [{"name": n, "ok": o, "detail": d} for n, o, d in CHECKS],
                       "segments": SEG, "trace": trace_res, "spawns": spawns, "missing_commands": missing,
                       "marks": {k: {"t": v[1], "frame": v[2]} for k, v in A["marks"].items()}}, f, ensure_ascii=False, indent=1)
    except Exception as e:
        say("metrics.json failed: %s" % e)
    say("SUMMARY: %d passed, %d failed, %d info" % (passed, failed, infos))
    say("report: %s" % REPORT)
    # ---- raw sample dump for key segments (before the Editor is terminated so the log on disk stays final)
    try:
        with open(os.path.join(OUT, "samples_%s.txt" % MODE), "w", encoding="utf-8") as f:
            for name in ("rover_rest", "rover_fwd", "rover_coast", "rover_steer", "rover_brake", "tracked_rest", "tracked_fwd", "tracked_pivot", "tracked_fwdsteer", "tracked_brake", "rb_fwd", "rb_brake", "seat_spawn_rest", "seat_after", "bumpy_settle", "bumpy_drive", "water_settle", "water_drive", "stone_settle", "stone_drive", "slope_settle", "slope_drive"):
                sm = seg_samples(A, name, None)
                if not sm:
                    continue
                f.write("== %s ==\n" % name)
                for s in sm:
                    fm = s["f"]
                    f.write("t=%.3f fr=%d sid=%d speed=%.2f km/h power=%s avg=%s origin=%s yaw=%s upZ=%s in=%s contacts=%s travels=%s\n" % (
                        s["t"], s["frame"], s["sid"], fm.get("speed", 0), fm.get("power"), fm.get("avg"), fm.get("origin"), fm.get("fwdYaw", fm.get("yaw")),
                        fm.get("upZ"), fm.get("in"), [u.get("contact") for u in s["units"]], [u.get("travel") for u in s["units"]]))
    except Exception as e:
        say("sample dump failed: %s" % e)
    # ---- editor cleanup first (frees the Editor for VEH-CORE/VEH-UI builds), then publish screenshots
    terminate_editor(proc)
    if PUBLISH[0]:
        publish_shots(ARGS.max_kb if ARGS else 420)
    return failed == 0


# ============================================================================ main
def main():
    global PID, HWND, ARGS, MODE, TAG, PREFIX, LOG, REPORT, METRICS
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", choices=["baseline", "final"], default="final")
    ap.add_argument("--tag", default=None, help="output tag override (default: base for baseline, '' for final)")
    ap.add_argument("--skip-terrain", action="store_true")
    ap.add_argument("--skip-panel", action="store_true")
    ap.add_argument("--skip-seat", action="store_true")
    ap.add_argument("--ui-run", action="store_true", help="short Movement-tab interaction pass (brake test B + real clicks on chips/presets/sliders + scroll)")
    ap.add_argument("--water-shot", action="store_true", help="short pass: teleport the player next to the deep water body, spawn the floating wooden rover, look around and capture water screenshots")
    ap.add_argument("--slope-run", action="store_true", help="short pass: only ExoVehBuildTest slope (sid 1) with a long ~16 s throttle run + 20 s trace to characterise hillside climbing")
    ap.add_argument("--res", default="1600x900", help="window client resolution WxH (default 1600x900; UI pass uses 1920x1080)")
    ap.add_argument("--log", default=None, help="override log path for --analyze-only (e.g. Saved/Logs/qa58_vehicle_ui.log)")
    ap.add_argument("--dry-run", action="store_true", help="print the QAScript + duration estimate and exit")
    ap.add_argument("--analyze-only", action="store_true", help="re-run the log analysis on the existing Saved/Logs/qa58_vehicle.log without launching")
    ap.add_argument("--no-publish", action="store_true", help="do not copy curated screenshots into Docs/Screenshots")
    ap.add_argument("--exo-wait", type=float, default=240.0, help="max seconds to wait for a running ExoWorld.exe (user playing)")
    ap.add_argument("--editor-wait", type=float, default=480.0, help="max seconds to wait for another UnrealEditor.exe")
    ap.add_argument("--tag-suffix", default="", help="suffix for OUT files/log when running a partial pass (e.g. _t)")
    ap.add_argument("--max-kb", type=int, default=420, help="curated screenshot size target (PNG re-encode/quantize)")
    ARGS = ap.parse_args()
    MODE = ARGS.mode
    try:
        _rx, _ry = ARGS.res.lower().split("x")
        RESX, RESY = int(_rx), int(_ry)
    except Exception as e:
        say("bad --res %r: %s" % (ARGS.res, e))
    TAG = ARGS.tag if ARGS.tag is not None else ("base" if MODE == "baseline" else "")
    PREFIX = "stage58_veh_" + (TAG + "_" if TAG else "")
    if ARGS.tag_suffix:
        LOG = os.path.join(ROOT, "Saved", "Logs", "qa58_vehicle%s.log" % ARGS.tag_suffix)
        REPORT = os.path.join(OUT, "qa58_vehicle_report%s.txt" % ARGS.tag_suffix)
        METRICS = os.path.join(OUT, "metrics%s.json" % ARGS.tag_suffix)
    if ARGS.log:
        LOG = ARGS.log if os.path.isabs(ARGS.log) else os.path.join(ROOT, ARGS.log)
    os.makedirs(OUT, exist_ok=True)
    os.makedirs(SHOTS_DIR, exist_ok=True)

    sc = build_steps()
    SEG_SPECS[:] = seg_specs()
    qa = sc.text()
    est = sc.est_seconds()
    say("mode=%s prefix=%s steps=%d qa_chars=%d est_duration=%.1fs (QAScript hard limit 300 s)" % (MODE, PREFIX, len(sc.steps), len(qa), est))
    if est > 275.0:
        say("WARNING: estimated QAScript duration %.1fs is close to the 300 s ExoUIQA_ScriptTick limit!" % est)
    if ARGS.dry_run:
        print("---- QAScript (%d steps, est %.1f s) ----" % (len(sc.steps), est))
        print(qa)
        print("---- plan marks ----")
        print(", ".join(m for m, _ in build_plan()))
        return 0
    if ARGS.analyze_only:
        return finalize(None, launch_ok=False, wait_note="analyze-only (existing log)", aborted="")
    if ARGS.no_publish:
        PUBLISH[0] = False

    if os.path.exists(LOG):
        try:
            os.remove(LOG)
        except Exception as e:
            say("cannot remove old log (is an Editor still writing it?): %s" % e)
            return 2

    ok, note = wait_for_clear(ARGS.exo_wait, ARGS.editor_wait)
    say("pre-launch check: %s (%s)" % ("OK" if ok else "BLOCKED", note))
    if not ok:
        say("NOT LAUNCHING: " + note)
        return 3

    cmdline = '"%s" "%s" "/Game/Maps/ExoWorld?SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=Medium" -game -windowed -ResX=%d -ResY=%d -WinX=%d -WinY=%d -nosplash -abslog="%s" -ExecCmds="Exo.UI.QAScript \'%s\'"' % (
        EDITOR, PROJECT, SLOT, RESX, RESY, WINX, WINY, LOG, qa)
    say("launching Editor -game (%dx%d, slot %s)..." % (RESX, RESY, SLOT))
    t_launch = time.time()
    proc = subprocess.Popen(cmdline, cwd=ROOT)
    PID = proc.pid
    say("editor pid=%d" % PID)
    try:
        # wait for the window
        t0 = time.time()
        while time.time() - t0 < 150:
            if proc.poll() is not None:
                say("Editor exited early with code %s" % proc.returncode)
                return finalize(proc, launch_ok=False, aborted="editor exited during warmup")
            HWND = cap.find_window(PID)
            if HWND:
                break
            time.sleep(0.5)
        say("hwnd=%s window_found_after=%.1fs" % (HWND, time.time() - t0))
        if not HWND:
            return finalize(proc, launch_ok=False, aborted="no window after 150 s")
        # bounce: a running user game appeared after our pre-launch check?
        if find_procs({"exoworld.exe"}):
            say("WARNING: ExoWorld.exe started while the QA Editor was launching")
        w = MarkWatcher()
        plan = build_plan()
        aborted = ""
        first = True
        for name, action in plan:
            timeout = 220.0 if first else 75.0
            first = False
            if not w.wait(name, timeout):
                aborted = "timeout waiting for mark '%s'" % name
                say("log tail:\n" + "\n".join(log_text().splitlines()[-20:]))
                break
            if action:
                try:
                    action()
                except Exception as e:
                    say("action for %s failed: %s" % (name, e))
            if proc.poll() is not None:
                aborted = "editor exited (code %s) before mark '%s'" % (proc.returncode, name)
                break
        say("run loop done after %.1fs (launch->now %.1fs) %s" % (time.time() - t_launch, time.time() - t_launch, aborted))
    finally:
        pass
    return finalize(proc, launch_ok=True, aborted=aborted)


if __name__ == "__main__":
    ok = main()
    sys.exit(0 if ok else 1)
