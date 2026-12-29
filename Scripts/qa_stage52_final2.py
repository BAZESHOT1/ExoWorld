"""Stage 5.2 final QA #2: mallet-only building, hold-LMB continuous build, hold-RMB dismantle.

Launch the game with:
  -ExecCmds="Exo.UI.QAScript 'wait 6; exec ExoConBuild wood_wall; wait 120; mark end'"
and pass: <pid> <out_dir> <abs_log_path>. The script waits for the build mode log line, then uses
focus-verified synthetic mouse/keyboard input only (no console typing):
  place frame -> RMB exits build -> walk up to the frame -> PICKAXE hold LMB (must not upgrade) ->
  MALLET hold LMB 2.7 s (continuous build 0->100%) -> MALLET hold RMB 0.9 s (dismantle + refund).
"""
import ctypes
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game_input as gi
import capture_window as cap

user32 = ctypes.windll.user32
pid = int(sys.argv[1])
OUT = sys.argv[2]
LOG = sys.argv[3]
os.makedirs(OUT, exist_ok=True)
hwnd = cap.find_window(pid)
if not hwnd:
    raise SystemExit("window not found")

REPORT = []


def say(s):
    line = "[%s] %s" % (time.strftime("%H:%M:%S"), s)
    REPORT.append(line)
    print(line, flush=True)


def log_text():
    try:
        with open(LOG, "r", encoding="utf-8", errors="ignore") as f:
            return f.read()
    except Exception:
        return ""


def wait_log(substr, timeout, label=""):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if substr in log_text():
            say("log seen (%s): %s  [%.1fs]" % (label, substr, time.time() - t0))
            return True
        time.sleep(0.25)
    say("TIMEOUT waiting for log: %s (%s)" % (substr, label))
    return False


def tap_key(vk):
    gi.focus_or_die(hwnd)
    gi.tap_vk(vk, 55)
    time.sleep(0.25)


def right_click(ms=70):
    gi.focus_or_die(hwnd)
    r = gi.wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    user32.SetCursorPos((r.left + r.right) // 2, (r.top + r.bottom) // 2 - 30)
    time.sleep(0.15)
    user32.mouse_event(0x0008, 0, 0, 0, 0)
    try:
        time.sleep(ms / 1000.0)
    finally:
        user32.mouse_event(0x0010, 0, 0, 0, 0)
    time.sleep(0.25)


def shot(name):
    p = os.path.join(OUT, name)
    try:
        cap.capture(pid, p)
        say("captured " + p)
    except Exception as e:
        say("capture failed: %s" % e)


ok_world = wait_log("world ready -> Gameplay", 70, "world")
time.sleep(1.5)
say("select pickaxe (key 2)")
tap_key(0x32)
# Turn away from the tree in front of the spawn and look slightly down so the ghost lands on open ground.
gi.focus_or_die(hwnd)
gi.move(hwnd, 720, 330)
time.sleep(0.5)
wait_log("build mode on, selected 'wood_block'", 40, "build mode on")
time.sleep(1.2)
say("LMB click -> place frame")
gi.click(hwnd, 120)
wait_log("PlaceBlock created", 6, "place")
time.sleep(1.0)
shot("01_placed_frame.png")
say("RMB tap -> exit build mode")
right_click(80)
time.sleep(0.9)
say("stay in place (frame is ~2 m ahead, within mallet reach)")
time.sleep(0.5)
tap_key(0x32)  # pickaxe
time.sleep(0.4)
say("PICKAXE: hold LMB 1.7 s (must NOT upgrade the block)")
gi.click(hwnd, 1700)
time.sleep(0.6)
shot("02_pickaxe_no_build.png")
tap_key(0x33)  # mallet
time.sleep(0.5)
say("MALLET: hold LMB 2.7 s (continuous build expected)")
gi.click(hwnd, 2700)
time.sleep(0.7)
shot("03_mallet_hold_build.png")
say("MALLET: hold RMB 0.9 s (continuous dismantle expected)")
right_click(900)
time.sleep(0.9)
shot("04_after_hold_dismantle.png")

txt = log_text()
checks = {
    "place_ok": "PlaceBlock created" in txt,
    "upgrade_hits": txt.count("Con: UpgradeBlock "),
    "completed": "progress 75->100" in txt or "->100" in txt,
    "dismantle_request": txt.count("Mallet dismantle request"),
    "remove_block": txt.count("Con: RemoveBlock "),
    "refund": txt.count("RemoveBlock refund"),
}
say("checks: %s" % checks)
with open(os.path.join(OUT, "qa_report.txt"), "w", encoding="utf-8") as f:
    f.write("\n".join(REPORT) + "\n")
say("done")
