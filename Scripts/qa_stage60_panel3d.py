"""Stage 6.0 PANEL-3D live QA (fix verification): 3D projection in the Movement tab and the Mechanisms tab.

Reuses the harness of Scripts/qa_stage60.py (Editor -game windowed, PrintWindow screenshots, deferred Exo.UI.QAScript).
Adds the mode "p3d":
  1. rover (ExoVehBuildTest rover) -> pilot panel -> tab 4 "Movement": screenshot of the 3D scene, LMB drag rotate,
     wheel zoom, click on a projected wheel, click on another part, click on empty canvas, "Reset" button;
  2. tab 5 "Mechanisms" for the rover (empty state);
  3. rotor rig (ExoJointBuildTest rotor) -> pilot panel -> tab 5: 3D scene + rotor card, drag, click on the rotor
     joint in 3D (highlight + card scroll), click on empty canvas.

Input: mouse messages are POSTED directly to the game HWND (WM_MOUSEMOVE / WM_LBUTTONDOWN / WM_LBUTTONUP /
WM_MOUSEWHEEL with client coordinates, cursor positioned with SetCursorPos) - the normal Slate input pipeline without
depending on which window currently owns the foreground (the user's ExoWorld Launcher window sits on the desktop and
real mouse_event clicks were landing on it). Click/drag targets are taken from the widget's own diagnostics:
  "ExoView3D: scene ... canvas=(x,y,w,h) ..." / "ExoView3D: parts b<block>:k<kind>@<x>,<y> ..."
  "ExoView3D: mechanisms scene ..." / "ExoView3D: mechanisms parts ..."

Outputs: Saved/QA/stage60panel/p3d_*.png, Saved/Logs/qa_stage60_p3d.log, qa60_report_p3d.txt, qa60_p3d.json.
"""
import ctypes
import os
import re
import sys
import time
from ctypes import wintypes

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import qa_stage60 as q

MODE = "p3d"
OUT_DIR = os.path.join(q.ROOT, "Saved", "QA", "stage60panel")

WM_MOUSEMOVE = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
WM_MOUSEWHEEL = 0x020A
MK_LBUTTON = 0x0001


def steps_p3d():
    sc = q.Script()
    sc.wait(6.5)
    sc.exec("ExoVehBuildTest rover")
    sc.wait(3.2)
    sc.exec("ExoPilotPanel 1")
    sc.wait(1.2)
    sc.exec("Exo.UI.QABaseTab 4")
    sc.wait(1.5)
    sc.mark("a_start")
    sc.wait(2.6)
    sc.mark("a_drag")
    sc.wait(2.4)
    sc.mark("a_zoom")
    sc.wait(2.4)
    sc.mark("a_click_unit")
    sc.wait(2.4)
    sc.mark("a_click_block")
    sc.wait(2.2)
    sc.mark("a_click_empty")
    sc.wait(2.2)
    sc.mark("a_reset")
    sc.wait(2.4)
    sc.exec("Exo.UI.QABaseTab 5")
    sc.wait(1.4)
    sc.mark("a_tab5_rover")
    sc.wait(2.4)
    sc.exec("Exo.UI.QABaseTab -1")  # reset the QA tab cvar so the next Exo.UI.QABaseTab 5 is applied after ExoPilotPanel 2
    sc.wait(0.4)
    sc.close()
    sc.wait(1.0)
    sc.exec("ExoJointBuildTest rotor")
    sc.wait(3.2)
    sc.exec("ExoPilotPanel 2")
    sc.wait(1.4)
    sc.exec("Exo.UI.QABaseTab 5")
    sc.wait(1.6)
    sc.mark("a_rotor_tab5")
    sc.wait(2.6)
    sc.mark("a_rotor_drag")
    sc.wait(2.4)
    sc.mark("a_rotor_click")
    sc.wait(2.2)
    sc.mark("a_rotor_click_empty")
    sc.wait(1.8)
    sc.mark("done")
    return sc


# ---------------------------------------------------------------------------- log parsing helpers
SCENE_RX = re.compile(r"ExoView3D: (mechanisms )?scene faces=(\d+) verts=(\d+) handle=(\w+) canvas=\((-?\d+),(-?\d+),(-?\d+),(-?\d+)\) focus=(-?\d+) yaw=([-\d.]+) pitch=([-\d.]+) zoom=([-\d.]+)")
PARTS_RX = re.compile(r"ExoView3D: (mechanisms )?parts(.*)$")
PART_RX = re.compile(r"b(-?\d+):k(\d+)@(-?\d+),(-?\d+)")


def parse_scene(txt, mechanisms=None):
    """Latest scene line (optionally filtered to the Movement / Mechanisms tab) + the parts line that follows it."""
    scene = None
    parts = []
    mech_flag = None
    for ln in txt.splitlines():
        m = SCENE_RX.search(ln)
        if m:
            is_mech = bool(m.group(1))
            if mechanisms is not None and is_mech != mechanisms:
                continue
            scene = {
                "mech": is_mech, "faces": int(m.group(2)), "verts": int(m.group(3)), "handle": m.group(4),
                "cx": int(m.group(5)), "cy": int(m.group(6)), "cw": int(m.group(7)), "ch": int(m.group(8)),
                "focus": int(m.group(9)), "yaw": float(m.group(10)), "pitch": float(m.group(11)), "zoom": float(m.group(12)),
            }
            parts = []
            mech_flag = is_mech
            continue
        mp = PARTS_RX.search(ln)
        if mp and (scene is not None) and (bool(mp.group(1)) == mech_flag):
            parts = [(int(a), int(b), int(c), int(d)) for a, b, c, d in PART_RX.findall(mp.group(2))]
    return scene, parts


def restore_window():
    """Un-minimize our Editor window if something minimized it (SW_RESTORE; SW_SHOW does not un-minimize)."""
    if q.HWND and q.user32.IsIconic(q.HWND):
        q.user32.ShowWindow(q.HWND, 9)
        time.sleep(0.5)


def to_screen(x, y):
    pt = wintypes.POINT(int(x), int(y))
    q.user32.ClientToScreen(q.HWND, ctypes.byref(pt))
    return pt.x, pt.y


def lparam(x, y):
    return ((int(y) & 0xFFFF) << 16) | (int(x) & 0xFFFF)


def post_move(x, y, mk=0):
    sx, sy = to_screen(x, y)
    q.user32.SetCursorPos(sx, sy)  # Slate's OnMouseMove resolves the position through the real cursor
    time.sleep(0.02)
    q.user32.PostMessageW(q.HWND, WM_MOUSEMOVE, mk, lparam(x, y))


def post_click(x, y):
    """LMB click at client pixel (x, y) through posted window messages (lParam = client coords)."""
    post_move(x, y, 0)
    time.sleep(0.07)
    q.user32.PostMessageW(q.HWND, WM_LBUTTONDOWN, MK_LBUTTON, lparam(x, y))
    time.sleep(0.09)
    q.user32.PostMessageW(q.HWND, WM_LBUTTONUP, 0, lparam(x, y))
    time.sleep(0.30)


def post_drag(x1, y1, x2, y2, steps=12):
    """LMB drag from (x1, y1) to (x2, y2) in client pixels: down, interpolated moves (real cursor follows), up."""
    post_move(x1, y1, 0)
    time.sleep(0.08)
    q.user32.PostMessageW(q.HWND, WM_LBUTTONDOWN, MK_LBUTTON, lparam(x1, y1))
    time.sleep(0.09)
    for i in range(1, steps + 1):
        xi = int(round(x1 + (x2 - x1) * i / float(steps)))
        yi = int(round(y1 + (y2 - y1) * i / float(steps)))
        post_move(xi, yi, MK_LBUTTON)
        time.sleep(0.035)
    time.sleep(0.06)
    q.user32.PostMessageW(q.HWND, WM_LBUTTONUP, 0, lparam(x2, y2))
    time.sleep(0.30)


def post_wheel(x, y, notches):
    """Mouse wheel at client pixel (x, y); WM_MOUSEWHEEL lParam is in SCREEN coordinates."""
    sx, sy = to_screen(x, y)
    q.user32.SetCursorPos(sx, sy)
    time.sleep(0.08)
    delta = 120 if notches > 0 else -120
    wp = ((delta & 0xFFFF) << 16)
    for _ in range(abs(notches)):
        q.user32.PostMessageW(q.HWND, WM_MOUSEWHEEL, wp, lparam(sx, sy))
        time.sleep(0.07)


def tail_view_lines(txt, n=4):
    lines = [ln.split("LogExoWorld: ", 1)[-1] for ln in txt.splitlines() if "ExoView3D:" in ln and " scene " not in ln and " parts" not in ln]
    return lines[-n:]


def act_p3d():
    state = {"focused": False}

    def refresh(mech=None):
        return parse_scene(q.log_text(), mechanisms=mech)

    def canvas_xy(sc):
        if sc:
            return sc["cx"] + sc["cw"] // 2, sc["cy"] + sc["ch"] // 2
        return 757, 579

    def start():
        restore_window()
        time.sleep(0.3)
        sc, parts = refresh(False)
        q.say("p3d: movement scene=%s parts=%s" % (sc, parts[:8]))
        q.shot("01_movement_initial")

    def drag():
        restore_window()
        sc, _ = refresh(False)
        cx, cy = canvas_xy(sc)
        q.say("p3d: drag in movement 3D canvas centre=(%d,%d) scene=%s" % (cx, cy, sc))
        post_drag(cx - 70, cy + 10, cx + 80, cy - 26, steps=12)
        sc2, _ = refresh(False)
        q.say("p3d: after drag scene=%s | log=%s" % (sc2, tail_view_lines(q.log_text())))
        q.shot("02_movement_rotated")

    def zoom():
        restore_window()
        sc, _ = refresh(False)
        cx, cy = canvas_xy(sc)
        post_wheel(cx, cy, 3)
        time.sleep(0.15)
        sc2, _ = refresh(False)
        q.say("p3d: after zoom scene=%s | log=%s" % (sc2, tail_view_lines(q.log_text())))
        q.shot("03_movement_zoom")

    def click_unit():
        restore_window()
        sc, parts = refresh(False)
        target = None
        for p in parts:
            if p[1] in (1, 2):  # Wheel / Track
                target = p
                break
        if target is None and parts:
            target = parts[0]
        q.say("p3d: click unit target=%s parts=%s" % (target, parts[:8]))
        if target is not None:
            post_click(target[2], target[3])
        time.sleep(0.3)
        q.say("p3d: after unit click log=%s" % (tail_view_lines(q.log_text()),))
        q.shot("04_movement_click_unit")

    def click_block():
        restore_window()
        sc, parts = refresh(False)
        target = None
        for p in parts:
            if p[1] == 0:  # generic block
                target = p
                break
        if target is None and parts:
            target = parts[0]
        q.say("p3d: click block target=%s" % (target,))
        if target is not None:
            post_click(target[2], target[3])
        time.sleep(0.3)
        q.say("p3d: after block click log=%s" % (tail_view_lines(q.log_text()),))
        q.shot("05_movement_click_block")

    def click_empty():
        restore_window()
        sc, _ = refresh(False)
        ex, ey = (sc["cx"] + 16, sc["cy"] + 16) if sc else (534, 376)
        q.say("p3d: click empty canvas point=(%d,%d)" % (ex, ey))
        post_click(ex, ey)
        time.sleep(0.3)
        q.say("p3d: after empty click log=%s" % (tail_view_lines(q.log_text()),))
        q.shot("06_movement_click_empty")

    def reset_view():
        restore_window()
        sc, _ = refresh(False)
        if sc:
            rx, ry = sc["cx"] + sc["cw"] + 10 - 40, sc["cy"] - 17  # ResetViewBtn centre (FVehiclePanel::Build3DLayout)
        else:
            rx, ry = 966, 343
        q.say("p3d: click reset view at (%d,%d)" % (rx, ry))
        post_click(rx, ry)
        time.sleep(0.3)
        sc2, _ = refresh(False)
        q.say("p3d: after reset scene=%s | log=%s" % (sc2, tail_view_lines(q.log_text())))
        q.shot("07_movement_reset")

    def tab5_rover():
        restore_window()
        time.sleep(0.2)
        q.shot("08_mechanisms_rover")

    def rotor_tab5():
        restore_window()
        sc, parts = refresh(True)
        q.say("p3d: rotor tab5 scene=%s parts=%s" % (sc, parts[:8]))
        time.sleep(0.3)
        q.shot("09_mechanisms_rotor")

    def rotor_drag():
        restore_window()
        sc, _ = refresh(True)
        cx, cy = canvas_xy(sc)
        q.say("p3d: drag in mechanisms 3D centre=(%d,%d) scene=%s" % (cx, cy, sc))
        post_drag(cx - 60, cy + 10, cx + 70, cy - 24, steps=12)
        sc2, _ = refresh(True)
        q.say("p3d: after mechanisms drag scene=%s | log=%s" % (sc2, tail_view_lines(q.log_text())))
        q.shot("10_mechanisms_rotor_rotated")

    def rotor_click():
        restore_window()
        sc, parts = refresh(True)
        target = None
        for p in parts:
            if p[1] in (4, 5, 6):  # joint block: Rotor / Piston / Hinge
                target = p
                break
        q.say("p3d: click joint target=%s parts=%s" % (target, parts[:8]))
        if target is not None:
            post_click(target[2], target[3])
        time.sleep(0.35)
        q.say("p3d: after joint click log=%s" % (tail_view_lines(q.log_text()),))
        q.shot("11_mechanisms_rotor_click_joint")

    def rotor_click_empty():
        restore_window()
        sc, _ = refresh(True)
        ex, ey = (sc["cx"] + 16, sc["cy"] + 16) if sc else (534, 376)
        q.say("p3d: click empty mechanisms canvas point=(%d,%d)" % (ex, ey))
        post_click(ex, ey)
        time.sleep(0.3)
        q.say("p3d: after mechanisms empty click log=%s" % (tail_view_lines(q.log_text()),))
        q.shot("12_mechanisms_rotor_click_empty")

    def done():
        restore_window()
        time.sleep(0.3)
        q.shot("13_final")

    return [
        ("a_start", start),
        ("a_drag", drag),
        ("a_zoom", zoom),
        ("a_click_unit", click_unit),
        ("a_click_block", click_block),
        ("a_click_empty", click_empty),
        ("a_reset", reset_view),
        ("a_tab5_rover", tab5_rover),
        ("a_rotor_tab5", rotor_tab5),
        ("a_rotor_drag", rotor_drag),
        ("a_rotor_click", rotor_click),
        ("a_rotor_click_empty", rotor_click_empty),
        ("done", done),
    ]


def main():
    q.OUT = OUT_DIR
    q.SLOT = "QA60Panel"
    q.MODE_RES[MODE] = (1920, 1080)
    q.STEPS_FN[MODE] = steps_p3d
    q.ACT_FN[MODE] = act_p3d
    sys.argv = [sys.argv[0], "--mode", MODE] + [a for a in sys.argv[1:] if a != "--mode"]
    return q.main()


if __name__ == "__main__":
    sys.exit(main())
