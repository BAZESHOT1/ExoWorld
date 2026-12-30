"""Stage 6.0 LIVE QA driver (Editor -game, windowed, PrintWindow screenshots, deferred Exo.UI.QAScript).

Modes (one short run each, <= ~1.5 min script + warmup):
  blocks  - ExoBlockBuildTest demo wall/doors/garage/window/plates/floors + ExoToggleBlock door states
  joints  - ExoJointBuildTest rotor|hinge|piston before/after shots, ExoJointSet/Info, Mechanisms tab (tab 5)
  panel   - pilot panel Movement tab (3D + params), Mechanisms tab, seated HUD, hands hidden, camera look, K toggle
  panel3d - 3D projection interaction pass (drag-rotate + click), coordinates from --ui-drag / --ui-clicks
  wheels  - SE wheels close-up, tracked + RideHeight (ExoVehSet field 2), seated HUD at 1600x900
  water   - teleport to the deep lake, floating wooden rover, lake views day/morning/evening (mist), ExoSetTime

Usage: python Scripts/qa_stage60.py --mode blocks [--res 1600x900|1920x1080] [--dry-run]
Outputs: Saved/Logs/qa_stage60_<mode>.log, Saved/QA/stage60/<mode>_*.png, qa60_report_<mode>.txt, qa60_<mode>.json
"""
import argparse
import ctypes
import io
import json
import os
import re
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
OUT = os.path.join(ROOT, "Saved", "QA", "stage60")
SLOT = "QA60"
RESX, RESY = 1920, 1080
WINX, WINY = 20, 20
user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.PostMessageW.restype = wintypes.BOOL
PID = 0
HWND = 0
PREV_FG = [0]
ARGS = None
MODE = "blocks"
LOG = ""
REPORT = ""
METRICS = ""
MODE_RES = {"blocks": (1600, 900), "joints": (1600, 900), "panel": (1920, 1080), "panel3d": (1920, 1080), "wheels": (1600, 900), "water": (1920, 1080)}


def say(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


# ---------------------------------------------------------------------------- process helpers
def find_procs(names):
    out = []
    for p in psutil.process_iter(["pid", "name"]):
        try:
            if (p.info.get("name") or "").lower() in names:
                out.append(p)
        except Exception:
            pass
    return out


def wait_for_clear(exo_wait=240.0, ed_wait=420.0):
    t0 = time.time()
    last = -30.0
    while True:
        exo = find_procs({"exoworld.exe"})
        ed = find_procs({"unrealeditor.exe"})
        el = time.time() - t0
        if not exo and not ed:
            return True, "clear after %.0fs" % el
        if el - last >= 30.0:
            last = el
            if exo:
                say("WAIT: ExoWorld.exe running (pid %s) - user is playing; not launching (%.0fs)" % ([p.pid for p in exo], el))
            if ed:
                say("WAIT: UnrealEditor.exe already running (pid %s); not starting a second Editor (%.0fs)" % ([p.pid for p in ed], el))
        if (not exo or el > exo_wait) and (not ed or el > ed_wait):
            return False, "ExoWorld=%s UnrealEditor=%s still running" % ([p.pid for p in exo], [p.pid for p in ed])
        time.sleep(5.0)


def kill_pid_tree(pid):
    try:
        root = psutil.Process(pid)
    except psutil.NoSuchProcess:
        return
    try:
        kids = root.children(recursive=True)
    except Exception:
        kids = []
    for k in kids:
        try:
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
            k.kill()
        except Exception:
            pass


def terminate_editor(proc):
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


# ---------------------------------------------------------------------------- log / window helpers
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
                self.pos = max(self.pos, len(txt) - 64)
            time.sleep(0.05)
        say("TIMEOUT waiting for mark %s (%.0fs)" % (name, timeout))
        return False


def shot(name):
    path = os.path.join(OUT, "%s_%s.png" % (MODE, name))
    try:
        cap.capture(PID, path)
        say("captured %s" % os.path.basename(path))
    except Exception as e:
        say("capture failed %s: %s" % (name, e))
    return path


def post_key(vk, scan, down):
    if not HWND:
        return False
    lparam = ((scan << 16) | 1) if down else (0xC0000000 | (scan << 16) | 1)
    return bool(user32.PostMessageW(HWND, 0x0100 if down else 0x0101, vk, lparam))


def tap_key(vk, scan, hold=0.06):
    post_key(vk, scan, True)
    time.sleep(hold)
    post_key(vk, scan, False)


def focus_window():
    if not HWND:
        return False
    if user32.GetForegroundWindow() == HWND:
        return True
    if not PREV_FG[0]:
        PREV_FG[0] = user32.GetForegroundWindow()
    user32.keybd_event(0x12, 0, 0, 0)
    user32.keybd_event(0x12, 0, 2, 0)
    user32.ShowWindow(HWND, 5)
    user32.SetForegroundWindow(HWND)
    time.sleep(0.35)
    if user32.GetForegroundWindow() != HWND:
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


def _client_point(fx, fy):
    rc = wintypes.RECT()
    user32.GetClientRect(HWND, ctypes.byref(rc))
    pt = wintypes.POINT(int(rc.right * fx), int(rc.bottom * fy))
    user32.ClientToScreen(HWND, ctypes.byref(pt))
    return pt


def mouse_look(dx, dy, steps=12, restore=False):
    ok = focus_window()
    if ok:
        for _ in range(steps):
            user32.mouse_event(0x0001, int(dx / steps), int(dy / steps), 0, 0)
            time.sleep(0.02)
    time.sleep(0.25)
    if restore:
        restore_focus()
    return ok


def real_click(fx, fy):
    pt = _client_point(fx, fy)
    user32.SetCursorPos(pt.x, pt.y)
    time.sleep(0.15)
    user32.mouse_event(0x0001, 1, 0, 0, 0)
    user32.mouse_event(0x0001, -1, 0, 0, 0)
    time.sleep(0.08)
    user32.mouse_event(0x0002, 0, 0, 0, 0)
    time.sleep(0.07)
    user32.mouse_event(0x0004, 0, 0, 0, 0)
    time.sleep(0.35)


def real_drag(fx1, fy1, fx2, fy2, steps=10):
    p1 = _client_point(fx1, fy1)
    p2 = _client_point(fx2, fy2)
    user32.SetCursorPos(p1.x, p1.y)
    time.sleep(0.15)
    user32.mouse_event(0x0001, 1, 0, 0, 0)
    user32.mouse_event(0x0001, -1, 0, 0, 0)
    time.sleep(0.08)
    user32.mouse_event(0x0002, 0, 0, 0, 0)
    time.sleep(0.08)
    for i in range(1, steps + 1):
        user32.SetCursorPos(int(p1.x + (p2.x - p1.x) * i / steps), int(p1.y + (p2.y - p1.y) * i / steps))
        time.sleep(0.025)
    time.sleep(0.1)
    user32.mouse_event(0x0004, 0, 0, 0, 0)
    time.sleep(0.35)


def real_wheel(fx, fy, notches):
    pt = _client_point(fx, fy)
    user32.SetCursorPos(pt.x, pt.y)
    time.sleep(0.12)
    step = 120 if notches > 0 else -120
    for _ in range(abs(notches)):
        user32.mouse_event(0x0800, 0, 0, step, 0)
        time.sleep(0.045)


# ---------------------------------------------------------------------------- QAScript builder
class Script:
    def __init__(self):
        self.steps = []

    def wait(self, s):
        self.steps.append("wait %g" % s)

    def exec(self, cmd):
        self.steps.append("exec " + cmd)

    def mark(self, name):
        self.steps.append("mark " + name)

    def close(self):
        self.steps.append("close")

    def text(self):
        return "; ".join(self.steps)

    def est(self):
        t = 0.0
        for st in self.steps:
            c = st.split(" ", 1)[0].lower()
            a = st.split(" ", 1)[1] if " " in st else ""
            if c == "wait":
                try:
                    t += max(0.0, min(60.0, float(a)))
                except Exception:
                    pass
            elif c == "exec":
                t += 0.2
            elif c == "mark":
                t += 0.05
            else:
                t += 0.25
        return t


# ---------------------------------------------------------------------------- scenario definitions
def wrap180(a):
    return ((a + 180.0) % 360.0) - 180.0


# Blocks demo vantage points.  World reference: structure origin O ~ (-39850, 19800, 1900) (spawned 4.2 m in front
# of the random-yaw player; world X = O.x + local_x*100, wall plane at Y = O.y, stone+wood wall on local x=-4..-1
# (X O.x-400..O.x), door_wood x=0, wood x=1, door_metal x=2, stone x=3, garage x=5..7, top row z=2 (plates/windows)).
# The camera yaw is NOT relative to the random spawn yaw: the harness reads the logged ExoLookAt yaw and turns the
# camera with real mouse motion until the absolute target yaw is reached (3 correction rounds per target).
BLOCK_TARGETS = [
    # NB: the terrain rises steeply to the north (+Y): the wall plane is at Y=19800, the only sane vantage side is
    # south (Y 19280..19600); vantage points further north end up on the hill behind/above the structure.
    {"name": "overview", "tp": (-39700, 19280), "yaw": 90.0, "pitch": -1.0, "subs": [("01_overview", [], 0.25)]},
    {"name": "doors", "tp": (-39760, 19470), "yaw": 90.0, "pitch": -6.0, "subs": [
        ("02_doors_closed", [], 0.25),
        ("03_door_wood_open", ["ExoToggleBlock 1 8"], 1.05),
        ("04_door_wood_closed_again", ["ExoToggleBlock 1 8"], 1.15),
        ("05_door_metal_opening", ["ExoToggleBlock 1 11"], 0.5),
        ("06_door_metal_open", [], 1.3),
        ("07_doors_closed_final", ["ExoToggleBlock 1 11"], 1.5)]},
    {"name": "wallwin", "tp": (-40040, 19460), "yaw": 90.0, "pitch": -4.0, "subs": [("08_wall_plates_windows_front", [], 0.25)]},
    {"name": "wallclose", "tp": (-39960, 19520), "yaw": 90.0, "pitch": -7.0, "subs": [("09_wall_merge_closeup", [], 0.25)]},
    {"name": "garage", "tp": (-39290, 19370), "yaw": 90.0, "pitch": -3.0, "subs": [
        ("10_garage_closed", [], 0.25),
        ("11_garage_opening", ["ExoToggleBlock 1 21"], 0.5),
        ("12_garage_open", [], 1.35),
        ("13_garage_closed_again", ["ExoToggleBlock 1 21"], 1.5)]},
    {"name": "side", "tp": (-40460, 19860), "yaw": 0.0, "pitch": -12.0, "subs": [("14_side_floors_cubes_plates", [], 0.25)]},
]


def steps_blocks():
    sc = Script()
    sc.wait(6.5)
    sc.exec("ExoBlockBuildTest")
    sc.wait(2.2)
    for t in BLOCK_TARGETS:
        if t.get("tp"):
            sc.exec("ExoTeleport %g %g" % t["tp"])
            sc.wait(1.4)
        sc.close()  # safety: close inventory / any panel that might be open (stray key, leftover UI state)
        sc.wait(0.2)
        for r in range(3):
            sc.exec("ExoLookAt %g 0" % t["pitch"])
            sc.wait(0.3)
            sc.mark("aim_%s_%d" % (t["name"], r))
            sc.wait(0.85)
        sc.wait(0.25)
        for (shotname, cmds, delay) in t["subs"]:
            for c in cmds:
                sc.exec(c)
            if delay:
                sc.wait(delay)
            sc.mark("shot_" + shotname)
            sc.wait(0.95)
    sc.mark("done")
    return sc


def steps_joints():
    sc = Script()
    sc.wait(6.5)
    sc.exec("ExoJointBuildTest rotor")
    sc.wait(0.35)
    sc.exec("ExoLookAt -8 0")
    sc.wait(0.25)
    sc.mark("j_rotor_t0")
    sc.exec("ExoJointInfo 1")
    sc.wait(0.3)
    sc.mark("j_rotor_t1")
    sc.wait(1.6)
    sc.mark("j_rotor_t2")
    sc.exec("ExoJointInfo 1")
    sc.wait(0.4)
    sc.exec("ExoLookAt -8 90")
    sc.wait(0.5)
    sc.exec("ExoJointBuildTest hinge")
    sc.wait(0.35)
    sc.mark("j_hinge_t0")
    sc.wait(2.0)
    sc.mark("j_hinge_t1")
    sc.exec("ExoJointInfo 2")
    sc.exec("ExoJointSet 2 3 3 -45")
    sc.wait(2.2)
    sc.mark("j_hinge_neg")
    sc.exec("ExoJointInfo 2")
    sc.wait(0.4)
    sc.exec("ExoLookAt -8 90")
    sc.wait(0.5)
    sc.exec("ExoJointBuildTest piston")
    sc.wait(0.35)
    sc.mark("j_piston_t0")
    sc.wait(1.6)
    sc.mark("j_piston_t1")
    sc.wait(2.0)
    sc.mark("j_piston_t2")
    sc.exec("ExoJointInfo 3")
    sc.exec("ExoJointSet 3 3 7 0")
    sc.wait(1.9)
    sc.mark("j_piston_retract")
    sc.exec("ExoJointInfo 3")
    sc.wait(0.4)
    # Mechanisms tab for each rig (ExoPilotPanel opens for any existing structure)
    sc.exec("ExoLookAt -8 0")
    sc.exec("ExoPilotPanel 1")
    sc.wait(1.2)
    sc.exec("Exo.UI.QABaseTab 5")
    sc.wait(1.0)
    sc.mark("j_panel_rotor")
    sc.wait(2.6)
    sc.exec("Exo.UI.QABaseTab -1")
    sc.close()
    sc.wait(0.6)
    sc.exec("ExoPilotPanel 2")
    sc.wait(1.2)
    sc.exec("Exo.UI.QABaseTab 5")
    sc.wait(1.0)
    sc.mark("j_panel_hinge")
    sc.wait(2.6)
    sc.exec("Exo.UI.QABaseTab -1")
    sc.close()
    sc.wait(0.6)
    sc.exec("ExoPilotPanel 3")
    sc.wait(1.2)
    sc.exec("Exo.UI.QABaseTab 5")
    sc.wait(1.0)
    sc.mark("j_panel_piston")
    sc.wait(2.6)
    sc.exec("Exo.UI.QABaseTab -1")
    sc.close()
    sc.wait(0.6)
    sc.mark("done")
    return sc


def steps_panel():
    sc = Script()
    sc.wait(6.5)
    sc.exec("ExoVehBuildTest rover")
    sc.wait(3.2)
    sc.exec("ExoPilotPanel 1")
    sc.wait(1.2)
    sc.exec("Exo.UI.QABaseTab 4")
    sc.wait(1.0)
    sc.mark("p_movement_top")
    sc.wait(1.6)
    sc.exec("Exo.UI.QABaseTab 5")
    sc.wait(0.9)
    sc.mark("p_tab5_rover")
    sc.wait(1.6)
    sc.exec("Exo.UI.QABaseTab 4")
    sc.wait(0.9)
    sc.mark("p_movement_again")
    sc.wait(1.2)
    sc.close()
    sc.wait(0.9)
    sc.mark("p_panel_closed")
    sc.wait(1.0)
    sc.exec("ExoSitSeat 1 13")
    sc.wait(2.8)
    sc.mark("p_seated")
    sc.wait(5.2)
    sc.mark("p_hud_done")
    sc.wait(0.5)
    sc.exec("ExoVehInfo 1")
    sc.wait(0.5)
    sc.mark("p_after_drive")
    sc.wait(5.4)
    sc.mark("p_look_done")
    sc.wait(3.6)
    sc.mark("p_k_done")
    sc.wait(2.0)
    sc.mark("p_stood")
    sc.wait(0.8)
    sc.mark("done")
    return sc


def steps_panel3d():
    sc = Script()
    sc.wait(6.5)
    sc.exec("ExoVehBuildTest rover")
    sc.wait(3.2)
    sc.exec("ExoPilotPanel 1")
    sc.wait(1.2)
    sc.exec("Exo.UI.QABaseTab 4")
    sc.wait(1.0)
    sc.mark("u_start")
    sc.wait(2.2)
    sc.mark("u_after_drag")
    sc.wait(1.6)
    sc.mark("u_after_click1")
    sc.wait(1.6)
    sc.mark("u_after_click2")
    sc.wait(1.6)
    sc.mark("u_after_click3")
    sc.wait(1.2)
    sc.close()
    sc.wait(0.8)
    sc.mark("done")
    return sc


def steps_wheels():
    sc = Script()
    sc.wait(6.5)
    sc.exec("ExoVehBuildTest rover")
    sc.wait(3.2)
    sc.exec("ExoLookAt -6 0")
    sc.wait(0.4)
    sc.mark("w_rover")
    sc.wait(2.6)
    sc.exec("ExoLookAt -14 0")
    sc.wait(0.4)
    sc.mark("w_rover_low")
    sc.wait(1.4)
    sc.exec("ExoVehTeleport 1 0 -1100 0")
    sc.wait(0.8)
    sc.exec("ExoVehBuildTest tracked")
    sc.wait(3.0)
    sc.exec("ExoLookAt -6 0")
    sc.wait(0.4)
    sc.mark("w_tracked")
    sc.wait(1.0)
    sc.exec("ExoVehInfo 2")
    sc.wait(0.5)
    sc.mark("s_w_rh0")
    sc.exec("ExoVehSet 2 0 2 1.0")
    sc.wait(1.4)
    sc.exec("ExoVehInfo 2")
    sc.wait(0.5)
    sc.mark("e_w_rh0")
    sc.mark("w_tracked_rh_left")
    sc.wait(1.0)
    sc.exec("ExoVehSet 2 1 2 1.0")
    sc.wait(1.4)
    sc.exec("ExoVehInfo 2")
    sc.wait(0.5)
    sc.mark("w_tracked_rh_both")
    sc.wait(1.0)
    sc.exec("ExoSitSeat 2 17")
    sc.wait(2.8)
    sc.mark("w_seated")
    sc.wait(4.0)
    sc.mark("w_stood")
    sc.wait(0.8)
    sc.mark("done")
    return sc


def steps_water():
    sc = Script()
    sc.wait(6.5)
    sc.exec("ExoTeleport -47000 500")
    sc.wait(4.0)
    sc.exec("ExoSetTime 12")
    sc.wait(1.0)
    sc.exec("ExoVehBuildTest water")
    sc.wait(4.5)
    sc.exec("ExoVehInfo 1")
    sc.wait(0.3)
    sc.mark("wv_view_0")
    sc.wait(1.2)
    sc.exec("ExoLookAt -10 90")
    sc.wait(0.8)
    sc.mark("wv_view_90")
    sc.wait(1.4)
    sc.exec("ExoSetTime 7.0")
    sc.wait(2.4)
    sc.mark("wv_view_90_morning")
    sc.wait(1.4)
    sc.exec("ExoSetTime 17.6")
    sc.wait(2.4)
    sc.mark("wv_view_90_evening")
    sc.wait(1.4)
    sc.exec("ExoSetTime 12.0")
    sc.wait(2.0)
    sc.exec("ExoLookAt -10 90")
    sc.wait(0.8)
    sc.mark("wv_view_180")
    sc.wait(1.4)
    sc.exec("ExoLookAt -10 90")
    sc.wait(0.8)
    sc.mark("wv_view_270")
    sc.wait(1.4)
    sc.exec("ExoLookAt 0 45")
    sc.wait(0.8)
    sc.mark("wv_view_315")
    sc.wait(1.2)
    sc.mark("done")
    return sc


STEPS_FN = {"blocks": steps_blocks, "joints": steps_joints, "panel": steps_panel, "panel3d": steps_panel3d, "wheels": steps_wheels, "water": steps_water}


# ---------------------------------------------------------------------------- harness actions per mode
def act_blocks():
    st = {"K": 0.0776, "pending": None}

    def last_yaw():
        ms = re.findall(r"ExoLookAt: pitch=(-?[\d.]+) yaw=(-?[\d.]+)\.", log_text())
        return float(ms[-1][1]) if ms else None

    def aim(tname, r):
        tgt = next(t for t in BLOCK_TARGETS if t["name"] == tname)["yaw"]
        y = last_yaw()
        if y is None:
            return
        if st["pending"] is not None:
            dx, y0 = st["pending"]
            if abs(dx) >= 25:
                obs = wrap180(y - y0) / dx
                if 0.02 < obs < 0.25:
                    st["K"] = obs
            st["pending"] = None
        err = wrap180(tgt - y)
        say("aim %s.%d: yaw=%.1f target=%.1f err=%.1f K=%.4f" % (tname, r, y, tgt, err, st["K"]))
        if abs(err) > 1.0:
            dx = int(max(-1100, min(1100, round(err / st["K"]))))
            if dx != 0 and focus_window():
                mouse_look(dx, 0, steps=8)
                st["pending"] = (dx, y)

    plan = []
    for t in BLOCK_TARGETS:
        for r in range(3):
            plan.append(("aim_%s_%d" % (t["name"], r), (lambda tn=t["name"], rr=r: aim(tn, rr))))
        for (shotname, cmds, delay) in t["subs"]:
            plan.append(("shot_" + shotname, (lambda sn=shotname: shot(sn))))
    plan.append(("done", lambda: restore_focus()))
    return plan


def act_joints():
    return [
        ("j_rotor_t0", lambda: shot("01_rotor_t0")),
        ("j_rotor_t1", lambda: shot("02_rotor_t1")),
        ("j_rotor_t2", lambda: shot("03_rotor_t2")),
        ("j_hinge_t0", lambda: shot("04_hinge_t0")),
        ("j_hinge_t1", lambda: shot("05_hinge_45")),
        ("j_hinge_neg", lambda: shot("06_hinge_-45")),
        ("j_piston_t0", lambda: shot("07_piston_t0")),
        ("j_piston_t1", lambda: shot("08_piston_t1")),
        ("j_piston_t2", lambda: shot("09_piston_ext")),
        ("j_piston_retract", lambda: shot("10_piston_retract")),
        ("j_panel_rotor", lambda: shot("11_panel_mechanisms_rotor")),
        ("j_panel_hinge", lambda: shot("12_panel_mechanisms_hinge")),
        ("j_panel_piston", lambda: shot("13_panel_mechanisms_piston")),
        ("done", lambda: None),
    ]


def act_panel():
    def seated():
        ok = focus_window()
        say("panel: QA window foreground=%s" % ok)
        time.sleep(0.25)
        shot("01_seated_panel_auto")
        tap_key(0x4B, 0x25)        # K -> close pilot panel -> HUD visible
        time.sleep(0.85)
        shot("02_seated_hud_closed")
        post_key(0x57, 0x11, True)  # W hold
        time.sleep(1.15)
        shot("03_seated_hud_driving")
        post_key(0x57, 0x11, False)
        time.sleep(0.35)

    def looks():
        mouse_look(340, 0)          # right
        time.sleep(0.35)
        shot("04_look_right")
        mouse_look(0, -240)         # up
        time.sleep(0.35)
        shot("05_look_up")
        mouse_look(0, 360)          # down
        time.sleep(0.35)
        shot("06_look_down")
        mouse_look(-360, -120)      # back to center

    def ktest():
        tap_key(0x4B, 0x25)        # K -> open panel (HUD should hide)
        time.sleep(0.95)
        shot("07_panel_open_hud_hidden")
        tap_key(0x4B, 0x25)        # K -> close
        time.sleep(0.95)
        shot("08_panel_closed_hud_back")

    def standup():
        tap_key(0x46, 0x21)        # F -> stand up
        time.sleep(0.55)
        shot("09_stood_up")
        restore_focus()

    return [
        ("p_movement_top", lambda: shot("00_panel_movement_top")),
        ("p_tab5_rover", lambda: shot("00b_panel_mechanisms_tab_rover")),
        ("p_movement_again", lambda: None),
        ("p_panel_closed", lambda: None),
        ("p_seated", seated),
        ("p_hud_done", lambda: None),
        ("p_after_drive", looks),
        ("p_look_done", ktest),
        ("p_k_done", standup),
        ("p_stood", lambda: None),
        ("done", lambda: None),
    ]


def act_panel3d():
    drag = None
    clicks = []
    if ARGS.ui_drag:
        drag = [float(v) for v in ARGS.ui_drag.split(",")]
    if ARGS.ui_clicks:
        clicks = [tuple(float(v) for v in c.split(",")) for c in ARGS.ui_clicks.split(";") if "," in c]
    state = {"i": 0, "focused": False}

    def start():
        ok = focus_window()
        state["focused"] = ok
        say("panel3d: focus=%s drag=%s clicks=%s" % (ok, drag, clicks))
        time.sleep(0.25)
        shot("01_before")

    def after_drag():
        if state["focused"] and drag:
            real_drag(*drag)
        shot("02_after_drag")

    def click(i):
        def fn():
            if state["focused"] and i < len(clicks):
                real_click(*clicks[i])
            shot("%02d_after_click%d" % (3 + i, i + 1))
        return fn

    return [
        ("u_start", start),
        ("u_after_drag", after_drag),
        ("u_after_click1", click(0)),
        ("u_after_click2", click(1)),
        ("u_after_click3", click(2)),
        ("done", lambda: restore_focus()),
    ]


def act_wheels():
    def rover():
        shot("01_rover_front")
        ok = focus_window()
        say("wheels: focus=%s" % ok)
        if ok:
            post_key(0x57, 0x11, True)
            time.sleep(0.5)
            post_key(0x57, 0x11, False)
            time.sleep(0.35)

    def seated():
        tap_key(0x4B, 0x25)        # K -> close panel -> HUD
        time.sleep(0.9)
        shot("06_hud_seated_1600")
        time.sleep(0.3)
        tap_key(0x46, 0x21)        # F -> stand up
        time.sleep(0.5)
        shot("07_stood_up")
        restore_focus()

    return [
        ("w_rover", rover),
        ("w_rover_low", lambda: shot("02_rover_wheels_close")),
        ("w_tracked", lambda: shot("03_tracked")),
        ("s_w_rh0", lambda: None),
        ("e_w_rh0", lambda: None),
        ("w_tracked_rh_left", lambda: shot("04_tracked_rh_left")),
        ("w_tracked_rh_both", lambda: shot("05_tracked_rh_both")),
        ("w_seated", seated),
        ("w_stood", lambda: None),
        ("done", lambda: None),
    ]


def act_water():
    return [
        ("wv_view_0", lambda: shot("01_view0")),
        ("wv_view_90", lambda: shot("02_lake_noon")),
        ("wv_view_90_morning", lambda: shot("03_lake_morning")),
        ("wv_view_90_evening", lambda: shot("04_lake_evening")),
        ("wv_view_180", lambda: shot("05_view180")),
        ("wv_view_270", lambda: shot("06_lake_270")),
        ("wv_view_315", lambda: shot("07_water_rover")),
        ("done", lambda: None),
    ]


ACT_FN = {"blocks": act_blocks, "joints": act_joints, "panel": act_panel, "panel3d": act_panel3d, "wheels": act_wheels, "water": act_water}


# ---------------------------------------------------------------------------- log analysis
LINE_RX = re.compile(r"^\[(\d{4})\.(\d{2})\.(\d{2})-(\d{2})\.(\d{2})\.(\d{2}):(\d{3})\]\[\s*(\d+)\](.*)$")
WARN_NOISE = re.compile(r"r\.VSync|LogConsoleManager: Warning: Setting the console variable|LogStreaming|LogAudio|LogShader|LogTexture|LogCascade|LogD3D12|LogRHI|LogWindows: Failed to load '.*\.dll'|LogPluginManager|LogEOSSDK|LogOnline|LogHttp|LogSlate|Unable to register widget factory|bEnableMotionControls|Data transmitted via this plugin|LogEnhancedInput: Error: \[(Remove|Append)TagsFromInputMode\]")


def analyze_log(txt, marks_seen, shots):
    recs = []
    for raw in txt.splitlines():
        m = LINE_RX.match(raw)
        if m:
            recs.append((m.group(9), raw))
    warns, errs = {}, {}
    for msg, raw in recs:
        if WARN_NOISE.search(raw):
            continue
        if re.search(r"\bWarning:", msg) or re.search(r"missing mesh|Failed to load|not recognized|Ensure condition|Assertion failed", msg, re.I):
            key = re.sub(r"0x[0-9A-Fa-f]+|\d+\.\d+|\b\d{2,}\b", "#", msg.split(": ", 1)[-1])[:110]
            warns[key] = warns.get(key, 0) + 1
        if (re.search(r"\bError:", msg) or "Fatal error" in msg or "LogOutputDevice: Error" in msg) and "LogEnhancedInput: Error:" not in raw:
            key = msg[:140]
            errs[key] = errs.get(key, 0) + 1
    lines = [raw for msg, raw in recs]
    res = {"marks_seen": marks_seen, "shots": shots, "warnings": warns, "errors": errs, "n_lines": len(recs)}
    checks = []

    def ck(name, ok, detail=""):
        checks.append({"name": name, "ok": bool(ok), "detail": detail})

    ck("no Error:/Fatal lines in the log", len(errs) == 0, "; ".join("%s x%d" % (k[:90], v) for k, v in list(errs.items())[:4]))
    ck("no missing-mesh / failed-load / not-recognized warnings", not any(re.search(r"missing mesh|Failed to load|not recognized", k, re.I) for k in warns),
       "; ".join("%s x%d" % (k[:80], v) for k, v in warns.items() if re.search(r"missing mesh|Failed to load|not recognized", k, re.I))[:300])
    ck("all marks reached", all(v for v in marks_seen.values()), "missing: %s" % [k for k, v in marks_seen.items() if not v])
    ck("screenshots captured (> 20 KB each)", len(shots) >= 3 and all(sz > 20 for _, sz in shots), "%d shots, sizes(KB)=%s" % (len(shots), [sz for _, sz in shots]))

    def grab(pat, flags=0):
        return [ln.split("LogExoWorld: ", 1)[-1] for ln in lines if re.search(pat, ln, flags)]

    if MODE == "blocks":
        sp = grab(r"ExoBlockBuildTest: spawned")
        ck("ExoBlockBuildTest spawned the demo structure (structure=1)", bool(sp) and "structure=1" in sp[0] and "blocks=39" in sp[0], sp[0][:150] if sp else "no spawn log")
        tg = grab(r"QAToggleBlock")
        ck("wood door toggled open then closed (block 8 enabled=0 then 1)", sum(1 for l in tg if "block=8 " in l and "enabled=0" in l) >= 1 and sum(1 for l in tg if "block=8 " in l and "enabled=1" in l) >= 1, " | ".join(l[:90] for l in tg))
        ck("metal door toggled open then closed (block 11)", sum(1 for l in tg if "block=11 " in l and "enabled=0" in l) >= 1 and sum(1 for l in tg if "block=11 " in l and "enabled=1" in l) >= 1, "")
        ck("garage door toggled open then closed (block 21)", sum(1 for l in tg if "block=21 " in l and "enabled=0" in l) >= 1 and sum(1 for l in tg if "block=21 " in l and "enabled=1" in l) >= 1, "")
        res["toggle_lines"] = tg
        res["spawn_lines"] = sp
    if MODE == "joints":
        sp = grab(r"ExoJointBuildTest: spawned")
        ck("3 joint rigs spawned (rotor=1, hinge=2, piston=3, joint block=3)", len(sp) == 3 and all(("structure=%d" % (i + 1)) in sp[i] and "joint block=3" in sp[i] for i in range(3)), " | ".join(l[:90] for l in sp))
        ji = grab(r"JointInfo: sid=")
        parsed = []
        for l in ji:
            d = {"sid": int(re.search(r"sid=(\d+)", l).group(1)), "block": int(re.search(r"block=(\d+)", l).group(1)),
                 "def": re.search(r"def=(\w+)", l).group(1), "kind": int(re.search(r"kind=(\d+)", l).group(1)),
                 "angle": float(re.search(r"angle=(-?[\d.]+)/", l).group(1)), "angle_t": float(re.search(r"angle=-?[\d.]+/(-?[\d.]+)", l).group(1)),
                 "ext": float(re.search(r"ext=(-?[\d.]+)/", l).group(1)), "ext_t": float(re.search(r"ext=-?[\d.]+/(-?[\d.]+)", l).group(1)),
                 "axis": int(re.search(r"axis=(\d+)", l).group(1)), "moving": float(re.search(r"mass=[\d.]+/([\d.]+)", l).group(1))}
            parsed.append(d)
        res["jointinfo"] = parsed
        rot = [d for d in parsed if d["sid"] == 1]
        ck("rotor: ExoJointInfo shows the head spinning (angle changes between two samples)", len(rot) >= 2 and abs(rot[0]["angle"] - rot[1]["angle"]) > 5.0,
           "angles=%s" % [round(d["angle"], 1) for d in rot])
        hn = [d for d in parsed if d["sid"] == 2]
        ck("hinge: angle reached ~45 deg (default target) and moved to ~-45 deg after ExoJointSet field 3 -45",
           len(hn) >= 2 and abs(hn[0]["angle"] - 45.0) < 6.0 and abs(hn[-1]["angle"] + 45.0) < 8.0 and abs(hn[-1]["angle_t"] + 45.0) < 1.0,
           "angles=%s targets=%s axis=%s" % ([round(d["angle"], 1) for d in hn], [d["angle_t"] for d in hn], [d["axis"] for d in hn]))
        ps = [d for d in parsed if d["sid"] == 3]
        ck("piston: extension reached ~120 cm (default target) and retracts after ExoJointSet field 7 0 (target 0, moving back)",
           len(ps) >= 2 and abs(ps[0]["ext"] - 120.0) < 10.0 and abs(ps[-1]["ext_t"]) < 1.0 and ps[-1]["ext"] < ps[0]["ext"] - 30.0,
           "ext=%s targets=%s" % ([round(d["ext"], 1) for d in ps], [d["ext_t"] for d in ps]))
        js = grab(r"JointSettings: structure")
        ck("ExoJointSet applied for hinge (field 3) and piston (field 7)", any("structure 2 block 3" in l for l in js) and any("structure 3 block 3" in l for l in js), " | ".join(l[:100] for l in js))
        pp = grab(r"ExoPilotPanel: open=")
        ck("ExoPilotPanel opened the panel for the three rigs (open=1 structure=1/2/3)", len(pp) == 3 and all("open=1 structure=%d" % (i + 1) in pp[i] for i in range(3)), " | ".join(l[:80] for l in pp))
        res["jointsettings"] = js
    if MODE == "panel":
        pp = grab(r"ExoPilotPanel: open=1 structure=1")
        ck("pilot panel opened on rover structure 1", bool(pp), pp[0][:120] if pp else "no log")
        sd = grab(r"Client_OnPilotSeatChanged: .*seated=1 structure=1 block=13")
        ck("ExoSitSeat 1 13 seated the player in the rover pilot seat", bool(sd), sd[0][:120] if sd else "not seated")
        drv = grab(r"VehDrive:")
        ck("seated driving: VehDrive logs throttle=1 (W) and neutral (release)", any("throttle=1" in l for l in drv) and any("neutral" in l for l in drv), " | ".join(l[:70] for l in drv[:5]))
        pc = grab(r"ExoUI: pilot panel (opened|closed)")
        ck("K toggled the pilot panel (open/close events >= 4 incl. auto-open on sit)", len(pc) >= 4, " | ".join(l[:70] for l in pc))
        vi = grab(r"ExoVeh: structure 1 units=")
        ck("ExoVehInfo logged after the seated drive (speed / power)", len(vi) >= 1, vi[-1][:150] if vi else "")
        res["vehdrive"] = drv
    if MODE == "wheels":
        vi = [ln.split("LogExoWorld: Display: ", 1)[-1] for ln in lines if "ExoVeh: structure 2 " in ln and "units=" in ln]
        res["veh2"] = vi
        tr = re.findall(r"ExoVeh:   unit block=(\d+) type=track size=(\d+)x(\d+) steer=(-?[\d.]+) travel=(-?[\d.]+) load=(\d+) kg.*contact=(\d+)", txt)
        # per sample: track block 0 / 1 travel
        trav = []
        cur = None
        for ln in lines:
            if "ExoVeh: structure 2 " in ln and "units=" in ln:
                cur = {}
                trav.append(cur)
            m = re.search(r"ExoVeh:   unit block=(\d+) type=track .*travel=(-?[\d.]+) .*contact=(\d+)", ln)
            if m and cur is not None:
                cur[int(m.group(1))] = (float(m.group(2)), int(m.group(3)))
        res["track_travel"] = trav
        ck("tracked spawned as structure 2 + 3 ExoVehInfo samples (before / after left RideHeight / after both)", len(trav) >= 3, "samples=%s" % trav)
        if len(trav) >= 3:
            t0 = trav[0].get(0, (None, 0))[0]; t1 = trav[1].get(0, (None, 0))[0]; t2 = trav[2].get(1, (None, 0))[0]; t2b = trav[2].get(0, (None, 0))[0]
            ck("RideHeight +1.0 on track block 0 changed its travel / contact (ExoVehInfo)", t0 is not None and t1 is not None and abs(t1 - t0) > 0.5, "block0 travel %.1f -> %.1f cm; block1 after both: %s -> %s cm" % (t0 or -1, t1 or -1, trav[1].get(1, (None, 0))[0], t2))
            ck("RideHeight +1.0 on track block 1 changed its travel too", t2 is not None and trav[1].get(1, (None, 0))[0] is not None and abs(t2 - trav[1].get(1, (None, 0))[0]) > 0.5, "block1 %s -> %s" % (trav[1].get(1, (None, 0))[0], t2))
        vs = grab(r"VehSettings:")
        ck("VehSettings logged for both RideHeight changes", len(vs) >= 2, " | ".join(l[:90] for l in vs[:4]))
        sd = grab(r"Client_OnPilotSeatChanged: .*seated=1 structure=2 block=17")
        ck("ExoSitSeat 2 17 seated the player in the tracked seat (HUD shot)", bool(sd), sd[0][:110] if sd else "not seated")
    if MODE == "water":
        sp = grab(r"ExoVehBuildTest: .*water scenario in water at")
        ck("water rover spawned in the deep lake (scenario log)", bool(sp), sp[0][:130] if sp else "no scenario log")
        st = grab(r"ExoSetTime:")
        ck("ExoSetTime applied (12 / 7.0 / 17.6 / 12.0)", len(st) >= 3, " | ".join(l[:70] for l in st[:5]))
        wf = [ln for ln in lines if re.search(r"ExoWaterRender:|ExoWaterRenderStats|ExoWaterAtmosphereStats|ExoWaterMist", ln)]
        res["water_lines"] = [l.split("LogExo", 1)[-1][:160] for l in wf[-12:]]
    res["checks"] = checks
    res["interesting"] = {
        "spawns": grab(r"ExoBlockBuildTest:|ExoJointBuildTest:|ExoVehBuildTest: spawned|ExoVehTeleport:|ExoVehSet|SetVehicleSettings request|vehicle preset|selected unit|movement slider|JointSettings:|ExoPilotPanel:|Client_OnPilotSeatChanged|ExoSitSeat:|VehDrive:|ExoSetTime:|QAToggleBlock|ExoVehActor: .*missing|moving tab|tab ->|base panel tab"),
    }
    return res


# ---------------------------------------------------------------------------- main
def main():
    global PID, HWND, ARGS, MODE, LOG, REPORT, METRICS, RESX, RESY
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", choices=list(STEPS_FN.keys()), required=True)
    ap.add_argument("--res", default=None, help="override WxH (default: 1600x900 for world modes, 1920x1080 for panel/water)")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--ui-drag", default=None, help="panel3d: fx1,fy1,fx2,fy2 client fractions for a left-button drag in the 3D area")
    ap.add_argument("--ui-clicks", default=None, help="panel3d: 'fx,fy;fx,fy;fx,fy' client fractions for up to 3 clicks")
    ap.add_argument("--analyze-only", action="store_true")
    ARGS = ap.parse_args()
    MODE = ARGS.mode
    RESX, RESY = MODE_RES[MODE]
    if ARGS.res:
        try:
            RESX, RESY = [int(v) for v in ARGS.res.lower().split("x")]
        except Exception as e:
            say("bad --res: %s" % e)
    os.makedirs(OUT, exist_ok=True)
    LOG = os.path.join(ROOT, "Saved", "Logs", "qa_stage60_%s.log" % MODE)
    REPORT = os.path.join(OUT, "qa60_report_%s.txt" % MODE)
    METRICS = os.path.join(OUT, "qa60_%s.json" % MODE)
    sc = STEPS_FN[MODE]()
    qa = sc.text()
    est = sc.est()
    say("mode=%s res=%dx%d steps=%d qa_chars=%d est_script=%.1fs" % (MODE, RESX, RESY, len(sc.steps), len(qa), est))
    if est > 270:
        say("WARNING: estimated QAScript %.1fs close to the 300 s limit" % est)
    if ARGS.dry_run:
        print(qa)
        print("marks: " + ", ".join(m for m, _ in ACT_FN[MODE]()))
        return 0

    marks_seen = {}
    shots = []
    proc = None
    aborted = ""
    if not ARGS.analyze_only:
        if os.path.exists(LOG):
            try:
                os.remove(LOG)
            except Exception as e:
                say("cannot remove old log: %s" % e)
                return 2
        ok, note = wait_for_clear()
        say("pre-launch check: %s (%s)" % ("OK" if ok else "BLOCKED", note))
        if not ok:
            return 3
        cmdline = '"%s" "%s" "/Game/Maps/ExoWorld?SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=Medium" -game -windowed -ResX=%d -ResY=%d -WinX=%d -WinY=%d -nosplash -abslog="%s" -ExecCmds="Exo.UI.QAScript \'%s\'"' % (
            EDITOR, PROJECT, SLOT, RESX, RESY, WINX, WINY, LOG, qa)
        say("launching Editor -game (%dx%d, slot %s)..." % (RESX, RESY, SLOT))
        proc = subprocess.Popen(cmdline, cwd=ROOT)
        PID = proc.pid
        say("editor pid=%d" % PID)
        try:
            t0 = time.time()
            while time.time() - t0 < 150:
                if proc.poll() is not None:
                    aborted = "editor exited during warmup (code %s)" % proc.returncode
                    break
                HWND = cap.find_window(PID)
                if HWND:
                    break
                time.sleep(0.5)
            say("hwnd=%s window_after=%.1fs" % (HWND, time.time() - t0))
            if not HWND:
                aborted = aborted or "no window after 150 s"
            else:
                w = MarkWatcher()
                first = True
                for name, action in ACT_FN[MODE]():
                    timeout = 200.0 if first else 75.0
                    first = False
                    okm = w.wait(name, timeout)
                    marks_seen[name] = okm
                    if not okm:
                        aborted = "timeout waiting for mark '%s'" % name
                        say("log tail:\n" + "\n".join(log_text().splitlines()[-15:]))
                        break
                    if action:
                        try:
                            action()
                        except Exception as e:
                            say("action %s failed: %s" % (name, e))
                    if proc.poll() is not None:
                        aborted = "editor exited before '%s'" % name
                        break
        finally:
            pass
    # collect screenshots
    for f in sorted(os.listdir(OUT)):
        if f.startswith(MODE + "_") and f.lower().endswith(".png"):
            shots.append((f, round(os.path.getsize(os.path.join(OUT, f)) / 1024.0)))
    txt = log_text()
    res = analyze_log(txt, marks_seen, shots)
    res["aborted"] = aborted
    passed = sum(1 for c in res["checks"] if c["ok"])
    failed = len(res["checks"]) - passed
    say("SUMMARY [%s]: %d passed, %d failed%s" % (MODE, passed, failed, ("  ABORTED: " + aborted) if aborted else ""))
    for c in res["checks"]:
        say("%s %s%s" % ("PASS" if c["ok"] else "FAIL", c["name"], (" :: " + c["detail"][:220]) if c["detail"] else ""))
    if res["warnings"]:
        say("WARNINGS (filtered, top 8): " + " | ".join("%s x%d" % (k[:70], v) for k, v in list(res["warnings"].items())[:8]))
    # report
    with open(REPORT, "w", encoding="utf-8") as f:
        f.write("Stage 6.0 LIVE QA [%s]  res=%dx%d  time=%s\n" % (MODE, RESX, RESY, time.strftime("%Y-%m-%d %H:%M:%S")))
        f.write("log: %s\n" % LOG)
        f.write("RESULT: %d passed, %d failed%s\n\n" % (passed, failed, ("  ABORTED: " + aborted) if aborted else ""))
        for c in res["checks"]:
            f.write("[%s] %s%s\n" % ("PASS" if c["ok"] else "FAIL", c["name"], (" :: " + c["detail"]) if c["detail"] else ""))
        f.write("\n---- screenshots (%d) ----\n" % len(shots))
        for n, kb in shots:
            f.write("  %s  %d KB\n" % (n, kb))
        f.write("\n---- warnings (filtered unique, count) ----\n")
        for k, v in sorted(res["warnings"].items(), key=lambda kv: -kv[1]):
            f.write("  x%d  %s\n" % (v, k))
        if res["errors"]:
            f.write("\n---- errors ----\n")
            for k, v in res["errors"].items():
                f.write("  x%d  %s\n" % (v, k))
        for key in ("toggle_lines", "jointinfo", "jointsettings", "veh2", "track_travel", "water_lines", "vehdrive"):
            if key in res:
                f.write("\n---- %s ----\n" % key)
                val = res[key]
                if isinstance(val, list):
                    for it in val:
                        f.write("  %s\n" % (json.dumps(it, ensure_ascii=False) if isinstance(it, dict) else str(it)[:220]))
        f.write("\n---- interesting log lines ----\n")
        for ln in res["interesting"]["spawns"][-120:]:
            f.write("  " + ln[:240] + "\n")
    with open(METRICS, "w", encoding="utf-8") as f:
        json.dump(res, f, ensure_ascii=False, indent=1)
    say("report: %s" % REPORT)
    terminate_editor(proc)
    return 0 if failed == 0 and not aborted else 1


if __name__ == "__main__":
    sys.exit(main())
