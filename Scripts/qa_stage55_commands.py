"""Stage 5.5 COMMANDS QA: chat slash commands (/help, /time, /gamemode, /seed, /tp, /kill, /heal) and the gamemode
system (Creative free instant building + double-tap Space flight, Adventure build/dig denial + gamemode kept across
death/respawn, Spectator noclip flight, Survival cost deducted).

Self-contained: launches the game windowed (1920x1080, Medium, SkipMenu=1, fresh SaveSlot QA55Cmds) with an in-game
-ExoQAScript (SExoHud chat-input automation: open/type/enter/close/mark/wait, 0.62 s per step so the 0.45 s server
rate limit is respected) and drives the real LMB / Space / dev-console input from this process when the script
reaches its markers. Screenshots are captured with PrintWindow (works without focus).

Usage: python qa_stage55_commands.py
Outputs: Saved/Logs/qa55_commands.log, Saved/QA/stage55_commands/*.png + qa55_commands_report.txt,
         copies of the screenshots in Saved/Screenshots/stage55_cmd_*.png
"""
import ctypes
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game_input as gi
import capture_window as cap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UE = os.environ.get("EXO_UE_ROOT", r"D:\Epic Games\UE_5.9")
EDITOR = os.path.join(UE, "Engine", "Binaries", "Win64", "UnrealEditor.exe")
PROJECT = os.path.join(ROOT, "ExoWorld.uproject")
OUT = os.path.join(ROOT, "Saved", "QA", "stage55_commands")
SHOTS_DIR = os.path.join(ROOT, "Saved", "Screenshots")
STAGE55_DIR = os.path.join(ROOT, "Saved", "QA", "stage55")
LOG = os.path.join(ROOT, "Saved", "Logs", "qa55_commands.log")
REPORT = os.path.join(OUT, "qa55_commands_report.txt")
SLOT = "QA55Cmds"
os.makedirs(OUT, exist_ok=True)
os.makedirs(SHOTS_DIR, exist_ok=True)
os.makedirs(STAGE55_DIR, exist_ok=True)
if os.path.exists(LOG):
    try:
        os.remove(LOG)
    except Exception:
        pass

# ----------------------------------------------------------------------------- in-game chat script (SExoHud ops, '|' separated, '~' = space)
OPS = [
    # ---- Phase 1: /help + /time family
    "open",
    "type:/help", "enter", "wait:1.5", "mark:help_ready", "wait:5",
    "type:/time~set~noon", "enter", "wait:1.5", "mark:noon_ready", "wait:5",
    "type:/time~set~night", "enter", "wait:1.5", "mark:night_ready", "wait:5",
    "type:/time", "enter", "wait:1.3",
    "type:/time~get", "enter", "wait:1.3",
    "type:/time~add~2", "enter", "wait:1.3",
    "type:/time~add~-9.5", "enter", "wait:1.3",
    "type:/time~set~06:30", "enter", "wait:1.3",
    "type:/time~set~18.25", "enter", "wait:1.3",
    "type:/time~set~midnight", "enter", "wait:1.3",
    "type:/time~cycle~off", "enter", "wait:1.3",
    "type:/time~get", "enter", "wait:1.3",
    "type:/time~cycle~on", "enter", "wait:1.3",
    "type:/time~set~25", "enter", "wait:1.3",
    "type:/time~set~abc", "enter", "wait:1.3",
    "type:/time~bogus", "enter", "wait:1.3",
    "type:/day", "enter", "wait:1.3",
    "type:/night", "enter", "wait:1.3",
    "type:/unknowncmd", "enter", "wait:1.3",
    "mark:time_done", "wait:2",
    # ---- /seed, /gamemode status + errors, switch to creative (1)
    "type:/seed", "enter", "wait:1.3",
    "type:/gamemode", "enter", "wait:1.3",
    "type:/gm~bogus", "enter", "wait:1.3",
    "type:/gm~creative", "enter", "wait:1.6", "mark:creative_ready", "close", "wait:46",
    # ---- Phase 2 window (driver): creative place (LMB), inventory counts, double-tap Space flight, ascend, land
    "open", "type:/gamemode~2", "enter", "wait:1.6", "mark:adventure_ready", "close", "wait:55",
    # ---- Phase 3 window (driver): adventure LMB place denied, ExoDigRequest denied, /kill + respawn keeps gamemode
    "open", "type:/gamemode~0", "enter", "wait:1.6", "mark:survival_ready", "close", "mark:survival_window", "wait:42",
    # ---- Phase 4 window (driver): ExoGive planks, survival place (cost deducted, frame), ExoConInfo, capture position
    "open",
    "type:/seed", "enter", "wait:1.3",
    "type:/tp~Nobody", "enter", "wait:1.3",
    "type:/heal", "enter", "wait:1.3", "mark:misc_ready", "wait:3",
    # ---- Phase 5: dynamic /tp <x> <y> <z> (clipboard paste by the driver) and back
    "close", "open", "mark:tp1_open", "wait:6", "enter", "wait:1.6", "mark:tp1_done", "wait:2",
    "close", "open", "mark:tp2_open", "wait:6", "enter", "wait:1.6", "mark:tp2_done", "wait:2",
    "close", "wait:1",
    # ---- Phase 6: spectator noclip flight, /gamemode status, back to survival
    "open", "type:/gamemode~3", "enter", "wait:1.6", "close", "wait:1", "mark:spectator_ready", "wait:11",
    "open", "type:/gamemode", "enter", "wait:1.3", "mark:spectator_status", "wait:3",
    "close", "open", "type:/gamemode~0", "enter", "wait:1.6", "close", "mark:final_ready", "wait:11",
    "open", "type:/help", "enter", "wait:1.2", "mark:end", "wait:2", "close",
]
SCRIPT_ARG = "|".join(OPS)

URL = "/Game/Maps/ExoWorld?SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=Medium" % SLOT
ARGS = [
    EDITOR, PROJECT, URL, "-game", "-windowed", "-ResX=1920", "-ResY=1080", "-WinX=30", "-WinY=30", "-nosplash",
    "-abslog=" + LOG, "-ExoQADelay=14", "-ExoQAScript=" + SCRIPT_ARG,
]

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
kernel32 = ctypes.windll.kernel32
kernel32.GlobalAlloc.restype = ctypes.c_void_p
kernel32.GlobalAlloc.argtypes = [ctypes.c_uint, ctypes.c_size_t]
kernel32.GlobalLock.restype = ctypes.c_void_p
kernel32.GlobalLock.argtypes = [ctypes.c_void_p]
kernel32.GlobalUnlock.argtypes = [ctypes.c_void_p]
user32.OpenClipboard.argtypes = [ctypes.c_void_p]
user32.SetClipboardData.restype = ctypes.c_void_p
user32.SetClipboardData.argtypes = [ctypes.c_uint, ctypes.c_void_p]

REPORT_LINES = []
CHECKS = []
PID = 0
HWND = 0
PROC = None


def say(msg):
    line = "[%s] %s" % (time.strftime("%H:%M:%S"), msg)
    REPORT_LINES.append(line)
    print(line, flush=True)


def check(name, ok, detail=""):
    CHECKS.append((name, bool(ok), detail))
    say("%s %s%s" % ("PASS" if ok else "FAIL", name, (" :: " + detail) if detail else ""))
    return bool(ok)


def log_text():
    try:
        with open(LOG, "r", encoding="utf-8", errors="ignore") as f:
            return f.read()
    except Exception:
        return ""


def log_len():
    return len(log_text())


def wait_log(pattern, timeout, start=0, label=""):
    rx = re.compile(pattern)
    t0 = time.time()
    while time.time() - t0 < timeout:
        seg = log_text()[start:]
        m = rx.search(seg)
        if m:
            return m
        time.sleep(0.1)
    say("TIMEOUT waiting for log: %s (%s) after %.1fs" % (pattern, label, time.time() - t0))
    return None


def wait_mark(name, timeout=120):
    m = wait_log(r"QA op 'mark:%s'" % re.escape(name), timeout, 0, "mark " + name)
    if m:
        say("mark:%s seen" % name)
    return bool(m)


def find_all(pattern, text=None):
    return re.findall(pattern, log_text() if text is None else text, flags=re.MULTILINE)


def shot(name):
    path = os.path.join(OUT, name)
    try:
        cap.capture(PID, path)
        say("captured %s" % name)
    except Exception as e:
        say("capture failed %s: %s" % (name, e))
    return path


def ensure_focus(timeout=25.0):
    """Brings the QA window to the foreground; retries while another process briefly owns the foreground."""
    t0 = time.time()
    while time.time() - t0 < timeout:
        if user32.GetForegroundWindow() == HWND:
            return True
        user32.keybd_event(0x12, 0, 0, 0)  # ALT tap lets this process call SetForegroundWindow
        user32.keybd_event(0x12, 0, 2, 0)
        user32.ShowWindow(HWND, 9)
        user32.SetForegroundWindow(HWND)
        time.sleep(0.25)
        if user32.GetForegroundWindow() == HWND:
            time.sleep(0.15)
            return True
        time.sleep(0.4)
    raise RuntimeError("could not bring QA window to the foreground")


def set_clipboard(text):
    data = ctypes.create_unicode_buffer(text)
    size = ctypes.sizeof(data)
    h = kernel32.GlobalAlloc(0x0002, size)
    ptr = kernel32.GlobalLock(h)
    ctypes.memmove(ptr, data, size)
    kernel32.GlobalUnlock(h)
    for _ in range(30):
        if user32.OpenClipboard(None):
            break
        time.sleep(0.05)
    user32.EmptyClipboard()
    user32.SetClipboardData(13, h)
    user32.CloseClipboard()


def tap_vk(vk, ms=40):
    user32.keybd_event(vk, 0, 0, 0)
    time.sleep(ms / 1000.0)
    user32.keybd_event(vk, 0, 2, 0)


def wheel_center():
    r = gi.wintypes.RECT()
    user32.GetWindowRect(HWND, ctypes.byref(r))
    user32.SetCursorPos((r.left + r.right) // 2, (r.top + r.bottom) // 2 - 30)
    time.sleep(0.12)


def click_lmb(ms=110):
    ensure_focus()
    wheel_center()
    user32.mouse_event(0x0001, 1, 0, 0, 0)
    user32.mouse_event(0x0001, -1, 0, 0, 0)
    time.sleep(0.1)
    user32.mouse_event(0x0002, 0, 0, 0, 0)
    try:
        time.sleep(ms / 1000.0)
    finally:
        user32.mouse_event(0x0004, 0, 0, 0, 0)
    time.sleep(0.15)


def tap_space(ms=45):
    tap_vk(0x20, ms)


def hold_space(ms):
    user32.keybd_event(0x20, 0, 0, 0)
    try:
        time.sleep(ms / 1000.0)
    finally:
        user32.keybd_event(0x20, 0, 2, 0)


def ctrl_key(vk, ms=50):
    user32.keybd_event(0x11, 0, 0, 0)
    time.sleep(0.08)
    tap_vk(vk, ms)
    user32.keybd_event(0x11, 0, 2, 0)
    time.sleep(0.1)


def console(cmd):
    """Dev console command via clipboard paste (layout independent); closes with Esc (proven pattern from Stage 5.2 QA)."""
    ensure_focus()
    set_clipboard(cmd)
    time.sleep(0.1)
    tap_vk(0xC0, 45)
    time.sleep(0.5)
    ctrl_key(0x56, 45)
    time.sleep(0.3)
    tap_vk(0x0D, 45)
    time.sleep(0.4)
    tap_vk(0x1B, 45)
    time.sleep(0.45)
    say("console: %s" % cmd)


def finalize(proc):
    passed = sum(1 for c in CHECKS if c[1])
    failed = len(CHECKS) - passed
    say("SUMMARY: %d passed, %d failed, %d checks" % (passed, failed, len(CHECKS)))
    with open(REPORT, "w", encoding="utf-8") as f:
        f.write("Stage 5.5 COMMANDS QA report\n")
        f.write("log: %s\n" % LOG)
        f.write("RESULT: %s (%d/%d checks passed)\n\n" % ("PASS" if failed == 0 else "FAIL", passed, len(CHECKS)))
        for name, ok, detail in CHECKS:
            f.write("[%s] %s%s\n" % ("PASS" if ok else "FAIL", name, (" :: " + detail) if detail else ""))
        f.write("\n---- driver log ----\n")
        for line in REPORT_LINES:
            f.write(line + "\n")
    # Copy the screenshots next to the other Stage 5.5 evidence.
    for name in os.listdir(OUT):
        if name.lower().endswith(".png"):
            src = os.path.join(OUT, name)
            shutil.copyfile(src, os.path.join(SHOTS_DIR, name))
            shutil.copyfile(src, os.path.join(STAGE55_DIR, name))
    try:
        if proc and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=15)
            except Exception:
                proc.kill()
    except Exception as e:
        say("terminate failed: %s" % e)
    return failed == 0


def main():
    global PID, HWND, PROC
    say("launching: %s" % " ".join(ARGS[:9]))
    proc = subprocess.Popen(ARGS, cwd=ROOT)
    PROC = proc
    PID = proc.pid
    say("pid=%d" % PID)
    t0 = time.time()
    while time.time() - t0 < 60:
        HWND = cap.find_window(PID)
        if HWND:
            break
        time.sleep(0.5)
    if not HWND:
        say("window not found")
        return finalize(proc)
    say("window hwnd=%s" % HWND)

    if not wait_mark("help_ready", 180):
        say("startup script never reached help_ready; log tail:")
        for ln in log_text().splitlines()[-25:]:
            say("  " + ln[:220])
        return finalize(proc)
    time.sleep(0.4)
    shot("stage55_cmd_help.png")
    help_block = log_text()

    # ---- Phase 1: /help + /time
    if wait_mark("noon_ready", 30):
        time.sleep(0.4)
        shot("stage55_cmd_time_noon.png")
    if wait_mark("night_ready", 30):
        time.sleep(0.4)
        shot("stage55_cmd_time_night.png")
    if not wait_mark("time_done", 80):
        return finalize(proc)
    if not wait_mark("creative_ready", 20):
        return finalize(proc)
    time.sleep(0.8)
    text = log_text()

    check("chat UI: /help delivered server reply lines", "Команды ExoWorld" in text and "/time set <day|noon|evening|night|midnight|sunrise|sunset|0-24|HH:MM>" in text)
    check("ChatCmd log format /help", re.search(r"LogExoWorld: ChatCmd: player .+ \(id=\d+\) /help -> help shown \(12 lines\)", text) is not None)
    help_visible = len(re.findall(r"\[Server -> .+\]: ", text))
    check("/help replies visible in chat log (server notice lines)", help_visible >= 12, "%d [Server ->] lines" % help_visible)
    check("/help is not broadcast as chat", "Chat: .*Global.*:/help" not in text and re.search(r"\[Global\] .+:/help", text) is None)

    check("/time set noon -> 12:00 (Day)", re.search(r"ChatCmd: player .+ /time set noon -> time set to 12:00 \(Day\) via UExoTimeSubsystem", text) is not None)
    check("UExoTimeSubsystem hour 12 after /time set noon", re.search(r"ExoTime: time set to 12\.000 h", text) is not None)
    check("/time set night -> 22:00 (Night)", re.search(r"ChatCmd: player .+ /time set night -> time set to 22:00 \(Night\) via UExoTimeSubsystem", text) is not None)
    check("UExoTimeSubsystem hour 22 after /time set night", re.search(r"ExoTime: time set to 22\.000 h", text) is not None)
    check("/time -> 22:0x Night cycle on", re.search(r"ChatCmd: player .+ /time -> time=22:0\d \(Night\) cycle=on", text) is not None)
    check("/time get -> 22:0x Night", re.search(r"ChatCmd: player .+ /time get -> time=22:0\d \(Night\) cycle=on", text) is not None)
    check("/time add 2 wraps 22 -> 00 h", re.search(r"ChatCmd: player .+ /time add 2 -> time add \+2\.00 h: 22:0\d \(Night\) -> 00:0\d \(Night\)", text) is not None)
    check("/time add -9.5 (negative)", re.search(r"ChatCmd: player .+ /time add -9\.5 -> time add -9\.50 h: 00:0\d \(Night\) -> 14:\d\d \(Day\)", text) is not None)
    check("/time set 06:30 -> 06:30 Morning", re.search(r"ChatCmd: player .+ /time set 06:30 -> time set to 06:30 \(Morning\)", text) is not None)
    check("/time set 18.25 -> 18:15 Evening", re.search(r"ChatCmd: player .+ /time set 18\.25 -> time set to 18:15 \(Evening\)", text) is not None)
    check("/time set midnight -> 00:00 Night", re.search(r"ChatCmd: player .+ /time set midnight -> time set to 00:00 \(Night\)", text) is not None)
    check("/time cycle off", re.search(r"ChatCmd: player .+ /time cycle off -> time cycle OFF", text) is not None and re.search(r"ExoTime: cycle disabled", text) is not None)
    check("/time get shows cycle=off", re.search(r"ChatCmd: player .+ /time get -> time=\d\d:\d\d \(\w+\) cycle=off", text) is not None)
    check("/time cycle on", re.search(r"ChatCmd: player .+ /time cycle on -> time cycle ON", text) is not None and re.search(r"ExoTime: cycle enabled", text) is not None)
    check("/time set 25 rejected", re.search(r"ChatCmd: player .+ /time set 25 -> error: invalid time value '25'", text) is not None)
    check("/time set abc rejected", re.search(r"ChatCmd: player .+ /time set abc -> error: invalid time value 'abc'", text) is not None)
    check("/time bogus rejected", re.search(r"ChatCmd: player .+ /time bogus -> error: unknown /time subcommand 'bogus'", text) is not None)
    check("/day alias -> 09:00 (Day)", re.search(r"ChatCmd: player .+ /day -> time set to 09:00 \(Day\)", text) is not None)
    check("/night alias -> 22:00 (Night)", re.search(r"ChatCmd: player .+ /night -> time set to 22:00 \(Night\)", text) is not None)
    check("/unknowncmd -> unknown command reply", re.search(r"ChatCmd: player .+ /unknowncmd -> error: unknown command '/unknowncmd'", text) is not None)
    check("/seed reply", re.search(r"ChatCmd: player .+ /seed -> seed=\d+", text) is not None)
    check("/gamemode (no args) -> survival (0)", re.search(r"ChatCmd: player .+ /gamemode -> gamemode=survival \(0\)", text) is not None)
    check("/gm bogus rejected", re.search(r"ChatCmd: player .+ /gm bogus -> error: unknown gamemode 'bogus'", text) is not None)
    check("/gm creative -> creative (1)", re.search(r"ChatCmd: player .+ /gm creative -> gamemode set to creative \(1\)", text) is not None)
    check("Gamemode replicated state log survival -> creative", re.search(r"Gamemode: .+ survival \(0\) -> creative \(1\)", text) is not None)

    # ---- Phase 2: creative place + flight
    if not wait_mark("adventure_ready", 40):
        return finalize(proc)
    time.sleep(0.5)
    text = log_text()
    check("/gamemode 2 -> adventure (2)", re.search(r"ChatCmd: player .+ /gamemode 2 -> gamemode set to adventure \(2\)", text) is not None)

    say("creative window: counts before")
    mark = log_len()
    console("ExoCount plank")
    wait_log(r"ExoCount: inventory holds plank x(\d+)", 5, mark, "count before")
    counts_before = [int(x) for x in find_all(r"ExoCount: inventory holds plank x(\d+)", log_text()[mark:])]
    mark = log_len()
    console("ExoGamemodeStatus")
    wait_log(r"ExoGamemodeStatus: .+ gamemode=1 \(creative\)", 5, mark, "status creative")

    # Creative: LMB place in build mode -> free + Progress 100 immediately
    mark = log_len()
    console("ExoConBuild wood_block")
    if not wait_log(r"ExoConBuild: build mode on, selected 'wood_block' \(inBuild=1\)", 6, mark, "build mode on"):
        say("could not enter build mode")
    time.sleep(1.0)
    click_lmb(110)
    placed = wait_log(r"Con: PlaceBlock creative: structure=(\d+) 'wood_block' block=0 progress=100 \(free, instant, no frame cost consumed", 8, mark, "creative place")
    time.sleep(0.6)
    shot("stage55_cmd_gamemode_creative.png")
    log_after_place = log_text()
    check("Creative: one LMB places a finished wood_block (Progress 100, free, instant)", placed is not None)
    check("Creative: PlaceBlock log frameCost=0", re.search(r"Con: PlaceBlock created structure=\d+ 'wood_block' .+ frameCost=0", log_after_place[mark:]) is not None)

    # Second LMB click: placing onto the now existing structure is also free + complete.
    mark2 = log_len()
    click_lmb(110)
    second = wait_log(r"Con: PlaceBlock creative: structure=(\d+) 'wood_block' block=(\d+) progress=100 \(free, instant", 5, mark2, "creative place #2")
    check("Creative: second LMB adds another complete block to the existing structure (free)", second is not None)

    # Inventory unchanged after creative placements
    mark = log_len()
    console("ExoCount plank")
    wait_log(r"ExoCount: inventory holds plank x(\d+)", 5, mark, "count after creative")
    counts_after = [int(x) for x in find_all(r"ExoCount: inventory holds plank x(\d+)", log_text()[mark:])]
    check("Creative: inventory unchanged after free placements", counts_before and counts_after and counts_before[0] == counts_after[0],
          "before=%s after=%s" % (counts_before, counts_after))

    # ExoConInfo: the creative structure records Progress 100 / complete
    mark = log_len()
    console("ExoConInfo")
    wait_log(r"ExoConInfo: \d+ structure\(s\)", 6, mark, "ExoConInfo creative")
    ci = log_text()[mark:]
    cre_blocks = re.findall(r"ExoConInfo: structure #(\d+) .* blocks=(\d+) complete=(\d+)", ci)
    cre_prog = re.findall(r"block #\d+ wood_block .* progress=(\d+) enabled=1", ci)
    check("Creative: ExoConInfo shows complete blocks at progress=100", bool(cre_blocks) and all(b == c for _, b, c in cre_blocks) and cre_prog and all(p == "100" for p in cre_prog),
          "structures=%s progress=%s" % (cre_blocks, cre_prog))

    # Double-tap Space -> creative flight ON; hold Space -> Z rises; double-tap again -> OFF
    mark = log_len()
    ensure_focus()
    wheel_center()
    tap_space(45)
    time.sleep(0.11)
    tap_space(45)
    flying_on = wait_log(r"Creative flight ON \(pawn Z (-?\d+) cm\)|Creative flight ON", 5, mark, "flight ON")
    if not flying_on:
        # retry once (a dropped key press or the first tap landing in a UI-blocked frame)
        tap_space(40)
        time.sleep(0.10)
        tap_space(40)
        flying_on = wait_log(r"Creative flight ON", 4, mark, "flight ON retry")
    check("Creative: double-tap Space toggles flight ON", flying_on is not None)
    time.sleep(0.4)
    mark = log_len()
    ensure_focus()
    user32.keybd_event(0x20, 0, 0, 0)
    time.sleep(1.6)
    user32.keybd_event(0x20, 0, 2, 0)
    time.sleep(0.3)
    ascend = re.findall(r"Creative flight: ascending at Z=(-?\d+) cm", log_text()[mark:])
    zs = [int(z) for z in ascend]
    check("Creative flight: holding Space ascends (Z rises, at least 2 samples)", len(zs) >= 2 and zs[-1] > zs[0] + 20, "Z samples=%s" % zs)
    shot("stage55_cmd_creative_flight.png")
    mark = log_len()
    console("ExoGamemodeStatus")
    m_status = wait_log(r"ExoGamemodeStatus: .+ gamemode=1 \(creative\) flying=1 flyEngaged=1 canFly=1 collision=1", 5, mark, "status flying")
    check("Creative flight: status flying=1, collision stays on (1)", m_status is not None)
    if m_status:
        mm = re.search(r"loc=\((-?[\d.]+), (-?[\d.]+), (-?[\d.]+)\) cm", log_text()[log_text().rfind("ExoGamemodeStatus:"):])
        if mm:
            say("creative flying pawn loc: %s" % (mm.groups(),))

    mark = log_len()
    ensure_focus()
    wheel_center()
    tap_space(45)
    time.sleep(0.11)
    tap_space(45)
    flying_off = wait_log(r"Creative flight OFF", 5, mark, "flight OFF")
    if not flying_off:
        tap_space(40)
        time.sleep(0.10)
        tap_space(40)
        flying_off = wait_log(r"Creative flight OFF", 4, mark, "flight OFF retry")
    check("Creative: double-tap Space toggles flight OFF", flying_off is not None)
    time.sleep(0.5)
    mark = log_len()
    console("ExoGamemodeStatus")
    m_status2 = wait_log(r"ExoGamemodeStatus: .+ gamemode=1 \(creative\) flying=0 flyEngaged=0", 5, mark, "status not flying")
    check("Creative: after flight OFF flying=0 flyEngaged=0, gamemode still creative", m_status2 is not None)
    mark = log_len()
    console("ExoConBuild none")
    wait_log(r"ExoConBuild: build mode off", 5, mark, "build off")

    # ---- Phase 3: adventure - place/dig denied, kill + respawn keeps gamemode
    if not wait_mark("adventure_ready", 30):
        return finalize(proc)
    time.sleep(0.5)
    mark = log_len()
    console("ExoGamemodeStatus")
    wait_log(r"ExoGamemodeStatus: .+ gamemode=2 \(adventure\) flying=0 .* collision=1", 5, mark, "status adventure")
    mark = log_len()
    console("ExoConBuild wood_block")
    wait_log(r"ExoConBuild: build mode on, selected 'wood_block'", 6, mark, "build on adventure")
    time.sleep(1.0)
    click_lmb(110)
    denied_place = wait_log(r"GamemodeDenied: Adventure: building disabled: PlaceBlock blocked", 6, mark, "adventure place denied")
    time.sleep(0.4)
    shot("stage55_cmd_gamemode_adventure.png")
    check("Adventure: LMB place rejected server-side", denied_place is not None)
    check("Adventure: PlaceBlock accepted-log absent", re.search(r"Con: PlaceBlock (created|creative|structure=\d+ \+)", log_text()[mark:]) is None)
    time.sleep(1.2)  # let the 1 s denial throttle expire so the dig denial logs too
    mark = log_len()
    console("ExoDigRequest 150")
    denied_dig = wait_log(r"GamemodeDenied: Adventure: building disabled: Dig blocked", 6, mark, "adventure dig denied")
    check("Adventure: ExoDigRequest (real RequestDig path) rejected server-side", denied_dig is not None)
    check("Adventure: no ExoTime/AuthoritativeApplyDig applied from request", re.search(r"AuthoritativeApplyDig|ApplyDigOp", log_text()[mark:]) is None)
    mark = log_len()
    console("ExoConBuild none")
    wait_log(r"ExoConBuild: build mode off", 5, mark, "build off adventure")

    # /kill -> death screen; respawn; gamemode stays adventure (2)
    mark_kill = log_len()
    # The driver sends the /kill chat command itself via real keyboard typing (chat is closed here).
    ensure_focus()
    wheel_center()
    tap_vk(0x0D, 45)          # Enter opens chat input
    time.sleep(0.6)
    gi.type_ascii("/kill")
    time.sleep(0.25)
    tap_vk(0x0D, 45)          # Enter submits
    killed = wait_log(r"ChatCmd: player .+ /kill -> killed self", 6, mark_kill, "/kill command")
    died = wait_log(r"NotifyPlayerDied: .+ died -> spawn select", 6, mark_kill, "death")
    time.sleep(1.0)
    shot("stage55_cmd_kill.png")
    check("/kill -> killed self + death screen (NotifyPlayerDied)", killed is not None and died is not None)

    mark = log_len()
    console("ExoGamemodeStatus")
    dead_status = wait_log(r"ExoGamemodeStatus: .+ gamemode=2 \(adventure\) .* dead=1", 5, mark, "status dead")
    check("Adventure: /kill works in adventure; dead=1, gamemode kept", dead_status is not None)
    mark = log_len()
    console("ExoRespawn -1")
    respawned = wait_log(r"Client_OnRespawned: .+ is alive again", 10, mark, "respawn")
    check("Respawn after /kill (ExoRespawn -1)", respawned is not None)
    time.sleep(1.2)
    mark = log_len()
    console("ExoGamemodeStatus")
    alive_status = wait_log(r"ExoGamemodeStatus: .+ gamemode=2 \(adventure\) flying=0 .* dead=0", 5, mark, "status alive adventure")
    check("Adventure: gamemode kept across death/respawn (still adventure, dead=0, not flying)", alive_status is not None)
    check("Adventure: no Creative flight logs during adventure phase", re.search(r"Creative flight ON", log_text()[mark_kill:]) is None)
    time.sleep(1.0)

    # ---- Phase 4: survival - cost deducted, frame at 0%
    if not wait_mark("survival_ready", 60):
        return finalize(proc)
    time.sleep(0.5)
    text = log_text()
    check("/gamemode 0 -> survival (0)", re.search(r"ChatCmd: player .+ /gamemode 0 -> gamemode set to survival \(0\)", text) is not None)
    console("ExoGamemodeStatus")
    wait_log(r"ExoGamemodeStatus: .+ gamemode=0 \(survival\) flying=0 flyEngaged=0 canFly=0 collision=1", 5, len(text), "status survival")
    mark = log_len()
    console("ExoGive plank 3")
    give_m = wait_log(r"ExoGive: plank x3 -> inventory plank (\d+) -> (\d+) \(leftover 0\)", 6, mark, "give planks")
    before_planks = int(give_m.group(2)) if give_m else -1
    check("QA setup: ExoGive plank x3", give_m is not None and before_planks >= 3, "inventory before give=%d" % (before_planks))
    mark = log_len()
    console("ExoCount plank")
    wait_log(r"ExoCount: inventory holds plank x\d+", 5, mark, "count after give")
    mark = log_len()
    console("ExoConBuild wood_block")
    wait_log(r"ExoConBuild: build mode on, selected 'wood_block'", 6, mark, "build on survival")
    time.sleep(1.0)
    mark = log_len()
    click_lmb(110)
    placed_surv = wait_log(r"Con: PlaceBlock created structure=(\d+) 'wood_block' .+ frameCost=1", 8, mark, "survival place")
    check("Survival: place with materials -> frame placed, frameCost=1", placed_surv is not None)
    check("Survival: no creative instant-complete log for the survival placement", re.search(r"Con: PlaceBlock creative", log_text()[mark:]) is None)
    time.sleep(0.6)
    shot("stage55_cmd_gamemode_survival.png")
    mark = log_len()
    console("ExoCount plank")
    wait_log(r"ExoCount: inventory holds plank x\d+", 5, mark, "count after survival place")
    after_planks = [int(x) for x in find_all(r"ExoCount: inventory holds plank x(\d+)", log_text()[mark:])]
    check("Survival: frame cost deducted (planks -1)", after_planks and after_planks[0] == before_planks - 1,
          "before=%d after=%s" % (before_planks, after_planks))
    mark = log_len()
    console("ExoConInfo")
    wait_log(r"ExoConInfo: \d+ structure\(s\)", 6, mark, "ExoConInfo survival")
    sinfo = log_text()[mark:]
    surv_structs = re.findall(r"ExoConInfo: structure #(\d+) .* blocks=(\d+) complete=(\d+)", sinfo)
    surv_prog = re.findall(r"block #\d+ wood_block .* progress=(\d+) enabled=1", sinfo)
    last_ok = bool(surv_structs) and surv_structs[-1][1] == "1" and surv_structs[-1][2] == "0" and bool(surv_prog) and surv_prog[-1] == "0"
    check("Survival: newly placed block is a frame at Progress 0 (ExoConInfo blocks=1 complete=0 progress=0)", last_ok,
          "structures=%s progress=%s" % (surv_structs, surv_prog))
    mark = log_len()
    console("ExoConBuild none")
    wait_log(r"ExoConBuild: build mode off", 5, mark, "build off survival")
    # current position (for the dynamic /tp test)
    mark = log_len()
    console("ExoGamemodeStatus")
    st = wait_log(r"ExoGamemodeStatus: .+ pawn=\S+ loc=\((-?[\d.]+), (-?[\d.]+), (-?[\d.]+)\) cm", 5, mark, "status loc")
    pos_m = None
    if st:
        pos_m = (float(st.group(1)) / 100.0, float(st.group(2)) / 100.0, float(st.group(3)) / 100.0)
        say("survival pawn position (m): %s" % (pos_m,))
    else:
        pos_m = (0.0, 0.0, 0.0)
    check("Survival: ExoGamemodeStatus gives pawn position", st is not None)

    # ---- misc commands typed by the script: /seed, /tp Nobody, /heal
    if not wait_mark("misc_ready", 45):
        return finalize(proc)
    time.sleep(0.5)
    text = log_text()
    check("/seed reply (misc phase)", re.search(r"ChatCmd: player .+ /seed -> seed=\d+", text) is not None)
    check("/tp <playerName> with no such player -> not found reply", re.search(r"ChatCmd: player .+ /tp Nobody -> error: player 'Nobody' not found", text) is not None)
    check("/heal -> healed 100/100/100", re.search(r"ChatCmd: player .+ /heal -> healed: health \d+->100, water \d+->100, energy \d+->100", text) is not None and re.search(r"Profile: .+ healed \(health", text) is not None)

    # ---- Phase 5: dynamic /tp <x> <y> <z> x2 via clipboard paste into the open chat input
    tx, ty, tz = pos_m[0] + 3.0, pos_m[1], pos_m[2] + 2.0
    if not wait_mark("tp1_open", 40):
        return finalize(proc)
    time.sleep(0.25)
    cmd1 = "/tp %.2f %.2f %.2f" % (tx, ty, tz)
    ensure_focus()
    set_clipboard(cmd1)
    time.sleep(0.15)
    ctrl_key(0x56, 45)
    say("pasted: %s" % cmd1)
    if not wait_mark("tp1_done", 20):
        return finalize(proc)
    time.sleep(0.5)
    t_cm = (int(round(tx * 100)), int(round(ty * 100)), int(round(tz * 100)))
    tp1_ok = re.search(r"ChatCmd: player .+ /tp %s -> teleported to \(%s, %s, %s\) m" % (re.escape(cmd1[4:]), re.escape("%.2f" % tx), re.escape("%.2f" % ty), re.escape("%.2f" % tz)), log_text()) is not None
    tp1_tele = re.search(r"TeleportPawnServer: .+ -> \(%d, %d, %d\) cm \(moved=1, authority=1\)" % (t_cm[0], t_cm[1], t_cm[2]), log_text()) is not None
    check("/tp <x> <y> <z> teleports the pawn (metres -> cm, TeleportPawnServer moved=1)", tp1_ok and tp1_tele, cmd1)

    if not wait_mark("tp2_open", 20):
        return finalize(proc)
    time.sleep(0.25)
    cmd2 = "/tp %.2f %.2f %.2f" % (pos_m[0], pos_m[1], pos_m[2])
    ensure_focus()
    set_clipboard(cmd2)
    time.sleep(0.15)
    ctrl_key(0x56, 45)
    say("pasted: %s" % cmd2)
    if not wait_mark("tp2_done", 20):
        return finalize(proc)
    time.sleep(0.5)
    o_cm = (int(round(pos_m[0] * 100)), int(round(pos_m[1] * 100)), int(round(pos_m[2] * 100)))
    tp2_ok = re.search(r"ChatCmd: player .+ /tp %s -> teleported to \(%s, %s, %s\) m" % (re.escape(cmd2[4:]), re.escape("%.2f" % pos_m[0]), re.escape("%.2f" % pos_m[1]), re.escape("%.2f" % pos_m[2])), log_text()) is not None
    tp2_tele = re.search(r"TeleportPawnServer: .+ -> \(%d, %d, %d\) cm \(moved=1, authority=1\)" % (o_cm[0], o_cm[1], o_cm[2]), log_text()) is not None
    check("/tp back to the original position", tp2_ok and tp2_tele, cmd2)

    # ---- Phase 6: spectator noclip flight + back to survival
    if not wait_mark("spectator_ready", 40):
        return finalize(proc)
    time.sleep(0.5)
    text = log_text()
    check("/gamemode 3 -> spectator (3)", re.search(r"ChatCmd: player .+ /gamemode 3 -> gamemode set to spectator \(3\)", text) is not None)
    check("Spectator: flying ON + noclip collision OFF", re.search(r"Spectator flight ON", text) is not None and re.search(r"Spectator: noclip collision OFF", text) is not None)
    mark = log_len()
    console("ExoGamemodeStatus")
    spec_status = wait_log(r"ExoGamemodeStatus: .+ gamemode=3 \(spectator\) flying=1 flyEngaged=1 canFly=1 collision=0 dead=0", 5, mark, "status spectator")
    check("Spectator: status flying=1, collision=0 (noclip), canFly=1", spec_status is not None)
    shot("stage55_cmd_spectator.png")
    if not wait_mark("spectator_status", 15):
        return finalize(proc)
    time.sleep(0.4)
    check("Spectator: /gamemode (no args) replies spectator (3)", re.search(r"ChatCmd: player .+ /gamemode -> gamemode=spectator \(3\)", log_text()) is not None)
    if not wait_mark("final_ready", 30):
        return finalize(proc)
    time.sleep(0.5)
    text = log_text()
    check("Leaving spectator -> survival: Spectator flight OFF", re.search(r"Spectator flight OFF", text) is not None)
    check("Spectator noclip restored: collision ON", re.search(r"Spectator: noclip collision ON", text) is not None)
    mark = log_len()
    console("ExoGamemodeStatus")
    fin_status = wait_log(r"ExoGamemodeStatus: .+ gamemode=0 \(survival\) flying=0 flyEngaged=0 canFly=0 collision=1", 5, mark, "status final")
    check("Final: back in survival, flying=0, collision=1", fin_status is not None)
    if wait_mark("end", 20):
        time.sleep(0.5)
        shot("stage55_cmd_final.png")

    # ---- Final transcript stats
    text = log_text()
    cmds = re.findall(r"ChatCmd: player .+? -> .+", text)
    say("ChatCmd lines: %d" % len(cmds))
    say("errors/fatal in log: %d" % len(re.findall(r"LogExoWorld: (Error|Fatal)|Fatal error", text)))
    return finalize(proc)


if __name__ == "__main__":
    try:
        ok = main()
    except Exception as e:
        say("EXCEPTION: %r" % (e,))
        import traceback
        traceback.print_exc()
        ok = False
    # Best-effort cleanup if main() bailed out before finalize().
    if PROC is not None and PROC.poll() is None:
        try:
            PROC.terminate()
            PROC.wait(timeout=15)
        except Exception:
            try:
                PROC.kill()
            except Exception:
                pass
    try:
        sys.exit(0 if ok else 1)
    except SystemExit:
        raise
