"""Stage 5.4 build QA (BUILDSNAP): magnetic stacking, side-face snap, air projection + projection distance.

Launch the game with:
  UnrealEditor.exe ExoWorld.uproject "/Game/Maps/ExoWorld?SaveSlot=QA54BuildSnap&ResetSave=1&SkipMenu=1&Quality=Medium"
    -game -windowed -ResX=1920 -ResY=1080 -WinX=20 -WinY=20 -nosplash -abslog=<log>
    -ExecCmds="Exo.UI.QAScript 'wait 8; exec ExoConBuild wood_block; wait 6; exec ExoBuildSnapInfo; wait 61; exec ExoBuildDist 800; wait 12; exec ExoBuildDist 1200; wait 12; exec ExoBuildDist 500; wait 13; exec ExoBuildSnapInfo; wait 4; mark end'"
and pass: <pid> <out_dir> <log_path> <docs_out_dir>.

Timeline (QAScript time, relative to Gameplay): +8 build mode on, +14 snap info, +75 dist 800, +87 dist 1200,
+99 dist 500, +112 snap info, +116 end. The driver does the real mouse aiming/clicks in between and reacts to the log:
  real Ctrl+wheel probe -> aim at the ground -> LMB place -> stack +1 (cell 0,0,1) -> stack +1 (cell 0,0,2) ->
  aim at the front face (cell -1,0,0) -> LMB place -> aim up into the air (air=1 dist=600) -> wait for the projection
  distance steps (800 far, 1200 too far, 500 placeable) -> LMB place the floating block.
"""
import ctypes
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import game_input as gi
import capture_window as cap

user32 = ctypes.windll.user32
pid = int(sys.argv[1])
OUT = sys.argv[2]
LOG = sys.argv[3]
DOCS_OUT = sys.argv[4] if len(sys.argv) > 4 else OUT
os.makedirs(OUT, exist_ok=True)
os.makedirs(DOCS_OUT, exist_ok=True)

REPORT = []
PREVIEW_RE = re.compile(
    r"Con: preview block='([^']*)' target=(-?\d+) cell=\((-?\d+),(-?\d+),(-?\d+)\) snap=(-?\d+) face=(-?\d+) grid=(-?\d+) "
    r"valid=(\d) air=(\d) dist=(\d+) reason='([^']*)' loc=\((-?\d+),(-?\d+),(-?\d+)\)")
PLACE_CREATED_RE = re.compile(r"Con: PlaceBlock created structure=(\d+) '([^']*)' grid=(\d+) align=(\d+) owner=(\d+) at \((-?\d+),(-?\d+),(-?\d+)\)")
PLACE_ADD_RE = re.compile(r"Con: PlaceBlock structure=(\d+) \+ '([^']*)' block=(\d+) cell=\((-?\d+),(-?\d+),(-?\d+)\) blocks=(\d+)")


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


def wait_log(pattern, timeout, label="", start=0):
    """Waits until the log text after `start` matches the regular expression `pattern`."""
    t0 = time.time()
    try:
        rx = re.compile(pattern)
    except re.error:
        rx = re.compile(re.escape(pattern))
    while time.time() - t0 < timeout:
        if rx.search(log_text()[start:]):
            say("log seen (%s): %s  [%.1fs]" % (label, pattern, time.time() - t0))
            return True
        time.sleep(0.2)
    say("TIMEOUT waiting for log: %s (%s)" % (pattern, label))
    return False


def last_preview():
    ms = list(PREVIEW_RE.finditer(log_text()))
    if not ms:
        return None
    m = ms[-1]
    return {
        "raw": m.group(0),
        "block": m.group(1), "target": int(m.group(2)),
        "cell": (int(m.group(3)), int(m.group(4)), int(m.group(5))),
        "snap": int(m.group(6)), "face": int(m.group(7)), "grid": int(m.group(8)),
        "valid": int(m.group(9)) == 1, "air": int(m.group(10)) == 1, "dist": int(m.group(11)),
        "reason": m.group(12), "loc": (int(m.group(13)), int(m.group(14)), int(m.group(15))),
    }


def summarize(p):
    if not p:
        return "no preview yet"
    return "target=%d cell=%s snap=%d face=%d grid=%d valid=%d air=%d dist=%d reason='%s' loc=%s" % (
        p["target"], p["cell"], p["snap"], p["face"], p["grid"], 1 if p["valid"] else 0, 1 if p["air"] else 0, p["dist"], p["reason"], p["loc"])


def shot(name, docs=False):
    p = os.path.join(DOCS_OUT if docs else OUT, name)
    try:
        cap.capture(pid, p)
        say("captured " + p)
    except Exception as e:
        say("capture failed: %s" % e)
    return p


def focus(attempts=8):
    """Brings our game window to the foreground; retries when another window briefly steals the focus."""
    for i in range(attempts):
        try:
            gi.focus_or_die(hwnd)
            return True
        except SystemExit:
            time.sleep(0.35)
    say("focus failed after %d attempts (another window keeps the foreground)" % attempts)
    return False


def look(dx, dy):
    if not focus():
        return
    user32.mouse_event(0x0001, int(dx), int(dy), 0, 0)
    time.sleep(0.2)


def lmb():
    if not focus():
        return
    r = gi.wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    user32.SetCursorPos((r.left + r.right) // 2, (r.top + r.bottom) // 2)
    time.sleep(0.1)
    user32.mouse_event(0x0002, 0, 0, 0, 0)
    try:
        time.sleep(0.09)
    finally:
        user32.mouse_event(0x0004, 0, 0, 0, 0)
    time.sleep(0.25)


def wait_preview(pred, timeout, label, poll=0.12):
    t0 = time.time()
    p = None
    while time.time() - t0 < timeout:
        p = last_preview()
        if p and pred(p):
            return p
        time.sleep(poll)
    say("wait_preview TIMEOUT (%s): %s" % (label, summarize(last_preview())))
    return None


hwnd = None
for _ in range(480):
    hwnd = cap.find_window(pid)
    if hwnd:
        break
    time.sleep(0.5)
if not hwnd:
    raise SystemExit("window not found")

result = {
    "build_mode": False, "real_ctrl_wheel_changed_projection": False,
    "ground_created": None, "stack1": None, "stack2": None, "side": None, "air_created": None,
    "dist_800": False, "dist_1200_too_far": False, "dist_500": False,
}

ok_world = wait_log("world ready -> Gameplay", 240, "world")
wait_log("build mode on, selected 'wood_block'", 120, "build mode on")
p = wait_preview(lambda q: q["block"] == "wood_block", 15, "first preview")
time.sleep(0.6)
p = last_preview()
say("after entering build mode: %s" % summarize(p))
result["build_mode"] = bool(p and p["block"] == "wood_block")
shot("00_build_enter.png")

# ------------------------------------------------------------------ 1) real Ctrl + wheel (honest check of the live input path)
p0 = last_preview()
log_pos = len(log_text())
if focus():
    user32.keybd_event(0x11, 0, 0, 0)  # VK_CONTROL down
    time.sleep(0.15)
    for _ in range(2):
        user32.mouse_event(0x0800, 0, 0, 120, 0)  # wheel up
        time.sleep(0.15)
    time.sleep(0.2)
    user32.keybd_event(0x11, 0, 2, 0)  # VK_CONTROL up
time.sleep(0.9)
after = log_text()[log_pos:]
real_ctrl_ok = "Con: projection distance" in after
result["real_ctrl_wheel_changed_projection"] = real_ctrl_ok
p1 = last_preview()
say("real Ctrl+wheel x2 (wheel up): projection_changed=%s | before: %s | after: %s" % (real_ctrl_ok, summarize(p0), summarize(p1)))
shot("01_after_real_ctrl_wheel.png")

# ------------------------------------------------------------------ 2) aim at the ground -> surface placement (pitch <= -10 deg, ground within projection)
p = None
for i in range(24):
    look(0, 34)
    time.sleep(0.08)
    p = last_preview()
    if p and (not p["air"]) and p["valid"] and p["target"] == 0:
        break
say("ground aim: %s" % summarize(p))
time.sleep(0.35)
shot("02_ground_preview.png")
p = last_preview()
if p and p["valid"] and (not p["air"]) and p["target"] == 0:
    log_pos = len(log_text())
    lmb()
    if wait_log("Con: PlaceBlock created structure=", 6, "ground placement", log_pos):
        m = PLACE_CREATED_RE.search(log_text()[log_pos:])
        if m:
            result["ground_created"] = {"sid": int(m.group(1)), "loc": (int(m.group(6)), int(m.group(7)), int(m.group(8)))}
            say("ground block created: %s" % result["ground_created"])
else:
    say("ground aim did not reach a valid surface preview: %s" % summarize(p))
time.sleep(0.55)
say("after ground placement preview: %s" % summarize(last_preview()))

sid = result["ground_created"]["sid"] if result["ground_created"] else None


# ------------------------------------------------------------------ 3) stack two more blocks on TOP of the created structure (magnetic face snap)
def place_on(pred, label, expect_regex, out_key, max_tries=16, step_y=-14):
    global sid
    for i in range(max_tries):
        p = last_preview()
        if p and p["valid"] and pred(p):
            say("%s: preview OK (%s)" % (label, summarize(p)))
            time.sleep(0.2)
            log_pos = len(log_text())
            lmb()
            if wait_log(expect_regex, 5, label, log_pos):
                m = PLACE_ADD_RE.search(log_text()[log_pos:])
                if m:
                    result[out_key] = {"sid": int(m.group(1)), "block": int(m.group(3)), "cell": (int(m.group(4)), int(m.group(5)), int(m.group(6)))}
                    sid = int(m.group(1))
                    say("%s placed: %s" % (label, result[out_key]))
                    time.sleep(0.5)
                    return True
            time.sleep(0.3)
        look(0, step_y)
    say("%s FAILED: %s" % (label, summarize(last_preview())))
    return False


if sid is not None:
    ok1 = place_on(lambda q: q["target"] == sid and q["cell"] == (0, 0, 1) and q["grid"] == 0,
                   "stack block2 (cell 0,0,1)", r"Con: PlaceBlock structure=\d+ \+ 'wood_block' block=1 cell=\(0,0,1\)", "stack1")
    if not ok1:
        ok1 = place_on(lambda q: q["target"] == sid and q["cell"] == (0, 0, 1), "stack block2 retry (+y)",
                       r"Con: PlaceBlock structure=\d+ \+ 'wood_block' block=1 cell=\(0,0,1\)", "stack1", max_tries=26, step_y=12)
    if ok1:
        ok2 = place_on(lambda q: q["target"] == sid and q["cell"] == (0, 0, 2), "stack block3 (cell 0,0,2)",
                       r"Con: PlaceBlock structure=\d+ \+ 'wood_block' block=2 cell=\(0,0,2\)", "stack2")
        if not ok2:
            ok2 = place_on(lambda q: q["target"] == sid and q["cell"] == (0, 0, 2), "stack block3 retry (+y)",
                           r"Con: PlaceBlock structure=\d+ \+ 'wood_block' block=2 cell=\(0,0,2\)", "stack2", max_tries=26, step_y=12)
        if ok2:
            shot("stage54_build_snap_stack3.png", docs=True)
            shot("03_stack3_preview.png")
say("after stack preview: %s" % summarize(last_preview()))

# ------------------------------------------------------------------ 4) side face: aim at the front (-X local) face of the tower
if sid is not None:
    p = last_preview()
    for i in range(24):
        p = last_preview()
        if p and p["valid"] and p["target"] == sid and p["cell"][0] == -1:
            break
        look(0, -10)
        time.sleep(0.06)
    say("side aim: %s" % summarize(p))
    if p and p["valid"] and p["target"] == sid and p["cell"][0] == -1:
        shot("04_side_preview.png")
        log_pos = len(log_text())
        lmb()
        if wait_log("Con: PlaceBlock structure=", 5, "side placement", log_pos):
            m = PLACE_ADD_RE.search(log_text()[log_pos:])
            if m:
                result["side"] = {"sid": int(m.group(1)), "block": int(m.group(3)), "cell": (int(m.group(4)), int(m.group(5)), int(m.group(6)))}
                sid = int(m.group(1))
                say("side block placed: %s" % result["side"])
                time.sleep(0.4)
                shot("stage54_build_snap_side.png", docs=True)
                shot("05_side_placed.png")

# ------------------------------------------------------------------ 5) air projection: aim horizontally/up so the ghost floats along the view ray
p = None
for i in range(40):
    look(0, -14)
    time.sleep(0.08)
    p = last_preview()
    ground_z = result["ground_created"]["loc"][2] if result["ground_created"] else 0
    if p and p["air"] and p["dist"] == 600 and p["valid"] and p["loc"][2] >= ground_z + 500:
        break
say("air aim (pitch above -10 deg, valid air ghost, high enough for dist 500): %s" % summarize(p))
time.sleep(0.35)
shot("06_air_preview_600.png")

# QAScript `exec ExoBuildDist 800` / 1200 / 500 fire at fixed offsets after Gameplay; wait for the log lines.
log_pos = len(log_text())
if wait_log("Con: projection distance 800 cm", 120, "ExoBuildDist 800 (QAScript)", log_pos):
    p = wait_preview(lambda q: q["air"] and q["dist"] == 800, 4, "air dist 800")
    time.sleep(0.3)
    shot("stage54_build_projection_far.png", docs=True)
    shot("07_air_dist_800.png")
    result["dist_800"] = bool(p and p["dist"] == 800 and p["air"])
    say("air dist 800 preview: %s" % summarize(last_preview()))

log_pos = len(log_text())
if wait_log("Con: projection distance 1200 cm", 40, "ExoBuildDist 1200 (QAScript)", log_pos):
    p = wait_preview(lambda q: q["dist"] == 1200, 4, "air dist 1200")
    time.sleep(0.3)
    shot("08_air_dist_1200.png")
    result["dist_1200_too_far"] = bool(p and (not p["valid"]))
    say("air dist 1200 preview: %s" % summarize(last_preview()))

log_pos = len(log_text())
if wait_log("Con: projection distance 500 cm", 40, "ExoBuildDist 500 (QAScript)", log_pos):
    p = wait_preview(lambda q: q["air"] and q["dist"] == 500, 4, "air dist 500")
    time.sleep(0.3)
    shot("09_air_dist_500.png")
    result["dist_500"] = bool(p and p["dist"] == 500 and p["air"])
    say("air dist 500 preview: %s" % summarize(last_preview()))
    if p and p["valid"] and p["air"]:
        log_pos = len(log_text())
        lmb()
        if wait_log("Con: PlaceBlock created structure=", 5, "air placement", log_pos):
            m = PLACE_CREATED_RE.search(log_text()[log_pos:])
            if m:
                result["air_created"] = {"sid": int(m.group(1)), "loc": (int(m.group(6)), int(m.group(7)), int(m.group(8)))}
                say("air block created: %s" % result["air_created"])
        time.sleep(0.5)
        shot("stage54_build_air_block.png", docs=True)
        shot("10_air_placed.png")
        say("after air placement preview: %s" % summarize(last_preview()))
    else:
        say("air dist 500 preview not valid/air: %s" % summarize(p))

wait_log("ExoBuildSnapInfo:", 30, "final snap info", 0)

# ------------------------------------------------------------------ checks
txt = log_text()
checks = {
    "build_mode_on": result["build_mode"],
    "real_ctrl_wheel_projection": result["real_ctrl_wheel_changed_projection"],
    "ground_created": result["ground_created"],
    "stack1_cell_001": result["stack1"],
    "stack2_cell_002": result["stack2"],
    "side_cell": result["side"],
    "dist_800": result["dist_800"],
    "dist_1200_too_far": result["dist_1200_too_far"],
    "dist_500": result["dist_500"],
    "air_created": result["air_created"],
    "air_above_ground": (result["air_created"] is not None and result["ground_created"] is not None
                         and result["air_created"]["loc"][2] >= result["ground_created"]["loc"][2] + 100),
}
say("checks: %s" % checks)
say("PlaceBlock created lines: %d, PlaceBlock + lines: %d" % (len(re.findall(r"Con: PlaceBlock created", txt)), len(re.findall(r"Con: PlaceBlock structure=", txt))))
with open(os.path.join(OUT, "qa_report.txt"), "w", encoding="utf-8") as f:
    f.write("\n".join(REPORT) + "\n")
say("done")
