"""Stage 6.0 LIVE QA fix verification (Agent MECH-JOINTS): Editor -game, windowed, PrintWindow screenshots.

Scenario (single fresh slot QA60Fix, 1600x900):
  blocks  - ExoBlockBuildTest -> door wood (8) / metal (11) closed vs toggled open, garage (21) closed / opening / open
  joints  - ExoJointBuildTest rotor at absolute yaw 0 (3/4 propeller view: spin shots + Angle mode +45/-45),
            hinge at yaw 90 (side view: 0 -> +45 -> -45), piston at yaw 180 (0 -> 120 cm -> retract 0)
Outputs: Saved/QA/stage60fix/fix_*.png, Saved/Logs/qa_stage60fix.log, Saved/QA/stage60fix/qa60fix_report.txt
"""
import ctypes
import os
import re
import subprocess
import sys
import time
from ctypes import wintypes

import psutil

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capture_window as cap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UE = os.environ.get("EXO_UE_ROOT", r"D:\Epic Games\UE_5.9")
EDITOR = os.path.join(UE, "Engine", "Binaries", "Win64", "UnrealEditor.exe")
PROJECT = os.path.join(ROOT, "ExoWorld.uproject")
OUT = os.path.join(ROOT, "Saved", "QA", "stage60fix")
SLOT = "QA60Fix"
RESX, RESY = 1600, 900
WINX, WINY = 20, 20
MODE = "fix"
LOG = os.path.join(ROOT, "Saved", "Logs", "qa_stage60fix.log")
REPORT = os.path.join(OUT, "qa60fix_report.txt")

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.PostMessageW.restype = wintypes.BOOL
PID = 0
HWND = 0
PREV_FG = [0]


def say(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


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


def mouse_look(dx, dy, steps=8):
    ok = focus_window()
    if ok:
        for _ in range(steps):
            user32.mouse_event(0x0001, int(dx / steps), int(dy / steps), 0, 0)
            time.sleep(0.02)
    time.sleep(0.2)
    return ok


def wrap180(a):
    return ((a + 180.0) % 360.0) - 180.0


# ---------------------------------------------------------------------------- scenario
TARGETS = {"yaw90a": (90.0, -2.0), "yaw45": (45.0, -8.0), "yaw90": (90.0, -8.0), "yaw225": (225.0, -8.0)}
SHOTS = [
    "01_doors_closed", "02_door_wood_open", "03_door_wood_closed_again", "04_door_metal_opening", "05_door_metal_open",
    "06_garage_closed", "07_garage_opening", "08_garage_open",
    "09_hinge_t0", "10_hinge_45", "11_hinge_-45",
    "12_rotor_t0", "13_rotor_t1", "14_rotor_t2", "15_rotor_angle_p45", "16_rotor_angle_m45",
    "17_piston_t0", "18_piston_t1", "19_piston_ext", "20_piston_retract",
]


def scenario():
    """Ordered (kind, value) steps shared by the in-game QAScript and the driver action plan.
    Kinds: wait / exec / close / aim (mark name; target yaw+pitch from the mark prefix) / shot (mark name)."""
    st = []

    def wait(s):
        st.append(("wait", s))

    def ex(c):
        st.append(("exec", c))

    def cam(tn, pitch):
        for r in range(3):
            ex("ExoLookAt %g 0" % pitch)
            wait(0.3)
            st.append(("aim", "%s_%d" % (tn, r)))
            wait(0.85)

    def shot(n):
        st.append(("shot", "shot_" + n))

    if os.environ.get("EXO_FIX_DBG"):
        # short debug scenario: doors + garage only
        wait(6.5)
        ex("ExoTeleport -39760 19000")
        wait(1.4)
        st.append(("close", ""))
        wait(0.2)
        cam("yaw90a", -2)
        ex("ExoBlockBuildTest")
        wait(2.2)
        ex("ExoTeleport -39860 19170")
        wait(1.4)
        st.append(("close", ""))
        wait(0.2)
        ex("ExoLookAt -5 0")
        wait(0.5)
        shot("01_doors_closed")
        wait(0.2)
        ex("ExoToggleBlock 1 8")
        wait(0.3)
        shot("02_door_wood_opening")
        wait(0.9)
        shot("03_door_wood_open")
        wait(0.3)
        ex("ExoToggleBlock 1 8")
        wait(1.2)
        ex("ExoToggleBlock 1 11")
        wait(1.2)
        shot("04_door_metal_open")
        wait(0.2)
        ex("ExoToggleBlock 1 11")
        wait(1.2)
        ex("ExoTeleport -39390 19070")
        wait(1.4)
        st.append(("close", ""))
        wait(0.2)
        ex("ExoLookAt -3 0")
        wait(0.5)
        shot("06_garage_closed")
        wait(0.2)
        ex("ExoToggleBlock 1 21")
        wait(0.5)
        shot("07_garage_opening")
        wait(0.9)
        shot("08_garage_open")
        wait(0.3)
        ex("ExoToggleBlock 1 21")
        wait(1.4)
        shot("09_garage_closed_again")
        st.append(("done", ""))
        return st

    wait(6.5)
    # controlled staging spot: teleport, face absolute yaw 90 (front of the stand = world +Y), then build the block demo:
    # Origin = (floor((px + 520 cos yaw)/100)*100 - 150, floor((py + 520 sin yaw)/100)*100, terrain - 5) = (-39950, 19500).
    ex("ExoTeleport -39760 19000")
    wait(1.4)
    st.append(("close", ""))
    wait(0.2)
    cam("yaw90a", -2)
    ex("ExoBlockBuildTest")
    wait(2.2)
    # doors: 3.3 m south of the wall at local x=+0.9 (wood door at local x=0, metal door at local x=2)
    ex("ExoTeleport -39860 19170")
    wait(1.4)
    st.append(("close", ""))
    wait(0.2)
    ex("ExoLookAt -5 0")
    wait(0.5)
    shot("01_doors_closed")
    wait(0.3)
    ex("ExoToggleBlock 1 8")
    wait(1.05)
    shot("02_door_wood_open")
    wait(0.35)
    ex("ExoToggleBlock 1 8")
    wait(1.15)
    shot("03_door_wood_closed_again")
    wait(0.2)
    ex("ExoToggleBlock 1 11")
    wait(0.50)
    shot("04_door_metal_opening")
    wait(1.30)
    shot("05_door_metal_open")
    wait(0.2)
    ex("ExoToggleBlock 1 11")
    wait(1.50)
    # garage door (3x3): 4.3 m south of the wall centred on the garage (local x = 5.6)
    ex("ExoTeleport -39390 19070")
    wait(1.4)
    st.append(("close", ""))
    wait(0.2)
    ex("ExoLookAt -3 0")
    wait(0.5)
    shot("06_garage_closed")
    wait(0.25)
    ex("ExoToggleBlock 1 21")
    wait(0.50)
    shot("07_garage_opening")
    wait(1.35)
    shot("08_garage_open")
    wait(0.2)
    ex("ExoToggleBlock 1 21")
    wait(1.5)
    # mechanisms on an open field spot ~16 m south of the stand.
    # Structure ids: block demo = 1, then hinge = 2, rotor = 3, piston = 4 (fresh slot, creation order).
    ex("ExoTeleport -39760 18500")
    wait(1.4)
    st.append(("close", ""))
    wait(0.2)
    cam("yaw90", -8)
    ex("ExoJointBuildTest hinge")  # structure 2: Origin (-39800, 18900), arm along world X, camera 4-5 m south -> side view
    wait(0.35)
    shot("09_hinge_t0")
    wait(2.0)
    shot("10_hinge_45")
    ex("ExoJointInfo 2")
    ex("ExoJointSet 2 3 3 -45")
    wait(2.3)
    shot("11_hinge_-45")
    ex("ExoJointInfo 2")
    wait(0.3)
    # rotor: teleport 2 m further south so the rig lands at Origin (-39500, 18600) (row 18600, hinge rig row 18900 behind);
    # facing NE (45 deg) gives a 3/4 view: rotor + head flange + wood arm 3-7 m away, roll around the beam axis in view.
    ex("ExoTeleport -39760 18300")
    wait(1.4)
    st.append(("close", ""))
    wait(0.2)
    cam("yaw45", -8)
    ex("ExoJointBuildTest rotor")  # structure 3: Origin (-39500, 18600)
    wait(0.35)
    shot("12_rotor_t0")
    wait(0.75)
    shot("13_rotor_t1")
    wait(0.85)
    shot("14_rotor_t2")
    ex("ExoJointInfo 3")
    ex("ExoJointSet 3 3 0 1")
    ex("ExoJointSet 3 3 3 45")
    wait(2.2)
    shot("15_rotor_angle_p45")
    ex("ExoJointInfo 3")
    ex("ExoJointSet 3 3 3 -45")
    wait(2.4)
    shot("16_rotor_angle_m45")
    ex("ExoJointInfo 3")
    wait(0.3)
    # piston back at the (-39760, 18500) spot facing SW (225 deg): rig at Origin (-40100, 18100), 3/4 view.
    ex("ExoTeleport -39760 18500")
    wait(1.4)
    st.append(("close", ""))
    wait(0.2)
    cam("yaw225", -8)
    ex("ExoJointBuildTest piston")  # structure 4: Origin (-40100, 18100)
    wait(0.35)
    shot("17_piston_t0")
    wait(1.6)
    shot("18_piston_t1")
    wait(2.0)
    shot("19_piston_ext")
    ex("ExoJointInfo 4")
    ex("ExoJointSet 4 3 7 0")
    wait(1.7)
    shot("20_piston_retract")
    ex("ExoJointInfo 4")
    wait(0.3)
    st.append(("done", ""))
    return st


def build_script():
    out = []
    for kind, val in scenario():
        if kind == "wait":
            out.append("wait %g" % val)
        elif kind == "exec":
            out.append("exec " + val)
        elif kind == "close":
            out.append("close")
        elif kind in ("aim", "shot"):
            out.append("mark " + val)
        elif kind == "done":
            out.append("mark done")
    return "; ".join(out)


def actions():
    st = {"K": 0.0776, "pending": None}

    def last_yaw():
        ms = re.findall(r"ExoLookAt: pitch=(-?[\d.]+) yaw=(-?[\d.]+)\.", log_text())
        return float(ms[-1][1]) if ms else None

    def aim(tname, r):
        tgt = TARGETS[tname][0]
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
    for kind, val in scenario():
        if kind == "aim":
            tn, r = val.rsplit("_", 1)
            plan.append((val, (lambda t=tn, rr=int(r): aim(t, rr))))
        elif kind == "shot":
            plan.append((val, (lambda n=val[5:]: shot(n))))
        elif kind == "done":
            plan.append(("done", lambda: restore_focus()))
    return plan

def main():
    global PID, HWND
    os.makedirs(OUT, exist_ok=True)
    for f in list(os.listdir(OUT)):
        if f.startswith(MODE + "_") and f.lower().endswith(".png"):
            try:
                os.remove(os.path.join(OUT, f))
            except Exception:
                pass
    qa = build_script()
    say("script chars=%d" % len(qa))
    if "--dry-run" in sys.argv:
        print(qa)
        return 0
    ok, note = wait_for_clear()
    say("pre-launch check: %s (%s)" % ("OK" if ok else "BLOCKED", note))
    if not ok:
        return 3
    if os.path.exists(LOG):
        try:
            os.remove(LOG)
        except Exception as e:
            say("cannot remove old log: %s" % e)
            return 2
    cmdline = '"%s" "%s" "/Game/Maps/ExoWorld?SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=Medium" -game -windowed -ResX=%d -ResY=%d -WinX=%d -WinY=%d -nosplash -abslog="%s" -ExecCmds="Exo.UI.QAScript \'%s\'"' % (
        EDITOR, PROJECT, SLOT, RESX, RESY, WINX, WINY, LOG, qa)
    say("launching Editor -game (%dx%d, slot %s)..." % (RESX, RESY, SLOT))
    proc = subprocess.Popen(cmdline, cwd=ROOT)
    PID = proc.pid
    say("editor pid=%d" % PID)
    aborted = ""
    marks_ok = 0
    marks_total = 0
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
            for name, action in actions():
                marks_total += 1
                timeout = 220.0 if first else 90.0
                first = False
                if not w.wait(name, timeout):
                    aborted = "timeout waiting for mark '%s'" % name
                    say("log tail:\n" + "\n".join(log_text().splitlines()[-15:]))
                    break
                marks_ok += 1
                if action:
                    try:
                        action()
                    except Exception as e:
                        say("action %s failed: %s" % (name, e))
                if proc.poll() is not None:
                    aborted = "editor exited before '%s'" % name
                    break
    finally:
        terminate_editor(proc)
    txt = log_text()
    shots = sorted(f for f in os.listdir(OUT) if f.startswith(MODE + "_") and f.lower().endswith(".png"))
    interesting = [l for l in txt.splitlines() if re.search(
        r"missing door leaf|ExoBlockActor:|ExoJointBuildTest:|ExoJointInfo:|JointSettings:|ExoBlockBuildTest:|QAToggleBlock|ExoUI QA: MARK done", l)]
    with open(REPORT, "w", encoding="utf-8") as f:
        f.write("Stage 6.0 FIX live QA  res=%dx%d slot=%s  time=%s\n" % (RESX, RESY, SLOT, time.strftime("%Y-%m-%d %H:%M:%S")))
        f.write("marks: %d / %d  aborted=%s\n" % (marks_ok, marks_total, aborted or "-"))
        f.write("screenshots (%d):\n" % len(shots))
        for s in shots:
            f.write("  %s  %d KB\n" % (s, round(os.path.getsize(os.path.join(OUT, s)) / 1024.0)))
        f.write("\ninteresting log lines (%d):\n" % len(interesting))
        for l in interesting[-80:]:
            f.write("  " + l[:300] + "\n")
    say("RESULT: marks=%d/%d shots=%d aborted=%s" % (marks_ok, marks_total, len(shots), aborted or "-"))
    for l in interesting[-24:]:
        say("LOG " + l.split("LogExoWorld: ", 1)[-1][:200])
    restore_focus()
    return 0 if (not aborted and marks_ok == marks_total) else 1


if __name__ == "__main__":
    sys.exit(main())
