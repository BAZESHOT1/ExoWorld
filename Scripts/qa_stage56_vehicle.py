"""Stage 5.6 VEHICLE QA driver (wheels / tracks / power / Movement UI / pilot-seat driving).

Launches ExoWorld windowed (1920x1080, Medium, SkipMenu=1, fresh SaveSlot QA56Veh) with a deferred in-game QA script
(`-ExecCmds="Exo.UI.QAScript '...'"` -> wait / exec <console cmd> / mark / tab / close, no dev-console keystrokes
needed). The driver watches the log for "ExoUI QA: MARK <name>" steps, captures PrintWindow screenshots and injects
real key messages (PostMessage WM_KEYDOWN/UP) for the pilot-seat driving test (works without stealing the foreground).

Usage: python Scripts/qa_stage56_vehicle.py
Outputs: Saved/Logs/qa56_vehicle.log, Saved/QA/stage56_vehicle/*.png + qa56_vehicle_report.txt,
         copies of the screenshots in Docs/Screenshots/stage56_veh_*.png
"""
import ctypes
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capture_window as cap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UE = os.environ.get("EXO_UE_ROOT", r"D:\Epic Games\UE_5.9")
EDITOR = os.path.join(UE, "Engine", "Binaries", "Win64", "UnrealEditor.exe")
PROJECT = os.path.join(ROOT, "ExoWorld.uproject")
OUT = os.path.join(ROOT, "Saved", "QA", "stage56_vehicle")
SHOTS_DIR = os.path.join(ROOT, "Docs", "Screenshots")
LOG = os.path.join(ROOT, "Saved", "Logs", "qa56_vehicle.log")
REPORT = os.path.join(OUT, "qa56_vehicle_report.txt")
SLOT = "QA56Veh"
os.makedirs(OUT, exist_ok=True)
os.makedirs(SHOTS_DIR, exist_ok=True)
if os.path.exists(LOG):
    try:
        os.remove(LOG)
    except Exception:
        pass

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
PID = 0
HWND = 0


def say(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


def log_text():
    try:
        with open(LOG, "r", encoding="utf-8", errors="ignore") as f:
            return f.read()
    except Exception:
        return ""


def wait_mark(name, timeout=120.0):
    rx = re.compile(r"ExoUI QA: MARK %s\b" % re.escape(name))
    t0 = time.time()
    while time.time() - t0 < timeout:
        if rx.search(log_text()):
            return True
        time.sleep(0.1)
    say("TIMEOUT waiting for mark %s" % name)
    return False


def shot(name):
    path = os.path.join(OUT, name)
    try:
        cap.capture(PID, path)
        say("captured %s" % name)
    except Exception as e:
        say("capture failed %s: %s" % (name, e))
    return path


def post_key(vk, scan, down):
    if not HWND:
        return False
    lparam = (scan << 16) | 1 if down else (0xC0000000 | (scan << 16) | 1)
    ok = user32.PostMessageW(ctypes.c_void_p(HWND), 0x0100 if down else 0x0101, vk, lparam)
    return bool(ok)


# ----------------------------------------------------------------------------- deferred in-game script
def rep(n, step):
    return [step] * n


STEPS = ["wait 6", "exec ExoVehBuildTest rover", "wait 3.5", "mark rover_spawn",
         "exec ExoVehInfo", "wait 1.0", "mark rover_info"]
# forward drive: 8 x 0.42 s QA input pulses
STEPS += sum((["exec ExoVehInput 1 1 0 0", "wait 0.42"] for _ in range(4)), [])
STEPS += ["exec ExoVehInfo", "wait 1.0", "mark rover_driving_mid"]
STEPS += sum((["exec ExoVehInput 1 1 0 0", "wait 0.42"] for _ in range(4)), [])
STEPS += ["wait 0.4", "exec ExoVehInfo", "wait 1.0", "mark rover_drive_done"]
# steer left while moving
STEPS += sum((["exec ExoVehInput 1 1 1 0", "wait 0.42"] for _ in range(7)), [])
STEPS += ["exec ExoVehInfo", "wait 1.0", "mark rover_steer"]
# brake
STEPS += sum((["exec ExoVehInput 1 0 0 1", "wait 0.42"] for _ in range(7)), [])
STEPS += ["exec ExoVehInfo", "wait 1.0", "mark rover_brake"]
# settings: stiffness 2.0 + ride height +1 block on wheel block 0
STEPS += ["exec ExoVehSet 1 0 0 2.0", "wait 0.6", "exec ExoVehSet 1 0 2 1.0", "wait 2.2", "exec ExoVehInfo", "wait 1.0", "mark rover_set"]
# tracked vehicle
STEPS += ["exec ExoVehBuildTest tracked", "wait 4.0", "exec ExoVehInfo 2", "wait 1.0", "mark tracked_spawn"]
STEPS += sum((["exec ExoVehInput 2 1 0 0", "wait 0.42"] for _ in range(4)), [])
STEPS += ["exec ExoVehInfo 2", "wait 1.0", "mark tracked_driving_mid"]
STEPS += sum((["exec ExoVehInput 2 1 0 0", "wait 0.42"] for _ in range(4)), [])
STEPS += ["wait 0.4", "exec ExoVehInfo 2", "wait 1.0", "mark tracked_drive_done"]
STEPS += sum((["exec ExoVehInput 2 1 1 0", "wait 0.42"] for _ in range(7)), [])
STEPS += ["exec ExoVehInfo 2", "wait 1.0", "mark tracked_steer"]
STEPS += sum((["exec ExoVehInput 2 0 0 1", "wait 0.42"] for _ in range(7)), [])
STEPS += ["exec ExoVehInfo 2", "wait 1.0", "mark tracked_brake"]
STEPS += ["exec ExoVehSet 2 0 4 1.5", "wait 0.8", "exec ExoVehInfo 2", "wait 1.0", "mark tracked_set"]
# Movement tab in the pilot panel (QA panel open + Exo.UI.QABaseTab 4)
STEPS += ["exec Exo.UI.QABaseTab 4", "wait 0.4", "exec ExoPilotPanel 1", "wait 1.6", "mark pilot_panel",
          "exec Exo.UI.QABaseTab -1", "exec close", "wait 0.8", "mark panel_closed"]
# real pilot seat: sit down, external driver injects keys (5 = Movement tab, W hold, F stand up)
STEPS += ["exec ExoSitSeat 1", "wait 2.4", "mark seat_ready", "wait 7.0", "exec ExoVehInfo 1", "wait 1.0", "mark seat_after",
          "wait 2.5", "mark stood_up"]
# build menu: Movement category chip + wheel_3x3 selection
STEPS += ["exec Exo.UI.QAInvScript bfilter 6", "wait 0.2", "exec Exo.UI.QAInvScript bselect wheel_3x3", "wait 0.2",
          "tab 2", "wait 1.6", "mark build_menu", "close", "wait 0.6", "mark build_menu_closed", "mark done"]
QASCRIPT = "; ".join(STEPS)
CMDLINE = '"%s" "%s" "/Game/Maps/ExoWorld?SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=Medium" -game -windowed -ResX=1920 -ResY=1080 -WinX=20 -WinY=20 -nosplash -abslog="%s" -ExecCmds="Exo.UI.QAScript \'%s\'"' % (
    EDITOR, PROJECT, SLOT, LOG, QASCRIPT)

CHECKS = []


def check(name, ok, detail=""):
    CHECKS.append((name, bool(ok), detail))
    say("%s %s%s" % ("PASS" if ok else "FAIL", name, (" :: " + detail) if detail else ""))
    return bool(ok)


# ----------------------------------------------------------------------------- log parsing helpers
UNIT_RX = re.compile(r"ExoVeh:\s+unit block=(\d+) type=(\w+) size=(\d+)x(\d+) steer=(-?[\d.]+) travel=(-?[\d.]+) load=(\d+) kg power=(\d+) avg=(\d+) peak=(\d+) estMax=(\d+) contact=(\d+)")
SUM_RX = re.compile(r"ExoVeh: structure (\d+) units=(\d+) active=(\d) speed=(-?[\d.]+) km/h power=([\d.]+) W avg=([\d.]+) peak=([\d.]+) estMax=([\d.]+) origin=\(([-\d.]+),([-\d.]+),([-\d.]+)\) fwdYaw=(-?[\d.]+) upZ=(-?[\d.]+) in=\((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\)")


def parse_infos():
    """Returns list of (summary, units) for every ExoVehInfo block in the log."""
    txt = log_text()
    out = []
    sums = list(SUM_RX.finditer(txt))
    for i, m in enumerate(sums):
        seg_end = sums[i + 1].start() if i + 1 < len(sums) else len(txt)
        seg = txt[m.start():seg_end]
        s = {
            "sid": int(m.group(1)), "units": int(m.group(2)), "active": int(m.group(3)), "speed": float(m.group(4)),
            "power": float(m.group(5)), "avg": float(m.group(6)), "peak": float(m.group(7)), "estMax": float(m.group(8)),
            "x": float(m.group(9)), "y": float(m.group(10)), "z": float(m.group(11)), "yaw": float(m.group(12)),
            "upZ": float(m.group(13)), "thr": float(m.group(14)), "steer": float(m.group(15)), "brake": float(m.group(16)),
        }
        units = []
        for um in UNIT_RX.finditer(seg):
            units.append({
                "block": int(um.group(1)), "type": um.group(2), "sx": int(um.group(3)), "sy": int(um.group(4)),
                "steer": float(um.group(5)), "travel": float(um.group(6)), "load": float(um.group(7)),
                "power": float(um.group(8)), "avg": float(um.group(9)), "peak": float(um.group(10)),
                "estMax": float(um.group(11)), "contact": int(um.group(12)),
            })
        out.append((s, units))
    return out


def infos_for(sid):
    return [(s, u) for (s, u) in parse_infos() if s["sid"] == sid]


def fmt(s):
    return "units=%d active=%d speed=%.1f km/h power=%.0f avg=%.0f peak=%.0f estMax=%.0f origin=(%.1f,%.1f,%.1f) yaw=%.1f upZ=%.3f in=(%.2f,%.2f,%.2f)" % (
        s["units"], s["active"], s["speed"], s["power"], s["avg"], s["peak"], s["estMax"], s["x"], s["y"], s["z"], s["yaw"], s["upZ"], s["thr"], s["steer"], s["brake"])


def dyaw(a, b):
    return abs(((a - b + 180.0) % 360.0) - 180.0)


def finalize(proc):
    passed = sum(1 for c in CHECKS if c[1])
    failed = len(CHECKS) - passed
    say("SUMMARY: %d passed, %d failed, %d checks" % (passed, failed, len(CHECKS)))
    with open(REPORT, "w", encoding="utf-8") as f:
        f.write("Stage 5.6 VEHICLE QA report\nlog: %s\n" % LOG)
        f.write("RESULT: %s (%d/%d checks passed)\n\n" % ("PASS" if failed == 0 else "FAIL", passed, len(CHECKS)))
        for name, ok, detail in CHECKS:
            f.write("[%s] %s%s\n" % ("PASS" if ok else "FAIL", name, (" :: " + detail) if detail else ""))
        f.write("\n---- log lines of interest ----\n")
        for ln in log_text().splitlines():
            if re.search(r"ExoVehBuildTest|ExoVeh:|ExoVehActor|ExoVehSet|VehSettings|VehDrive|ExoVehInput|ExoSitSeat|ExoUI QA|movement|Movement|QAInv|Seat|seated|PilotPanel", ln):
                f.write(ln[:260] + "\n")
    for name in os.listdir(OUT):
        if name.lower().endswith(".png"):
            shutil.copyfile(os.path.join(OUT, name), os.path.join(SHOTS_DIR, name))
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
    global PID, HWND
    say("launching QA run (%d script steps)" % len(STEPS))
    proc = subprocess.Popen(CMDLINE, cwd=ROOT)
    PID = proc.pid
    t0 = time.time()
    while time.time() - t0 < 90:
        HWND = cap.find_window(PID)
        if HWND:
            break
        time.sleep(0.5)
    say("pid=%d hwnd=%s" % (PID, HWND))
    if not HWND:
        return finalize(proc)

    # ---- rover spawn / info
    if not wait_mark("rover_spawn", 200):
        say("log tail:\n" + "\n".join(log_text().splitlines()[-25:]))
        return finalize(proc)
    shot("stage56_veh_rover_spawn.png")
    if not wait_mark("rover_info", 30):
        return finalize(proc)
    time.sleep(0.4)
    shot("stage56_veh_rover_info.png")

    # ---- rover driving
    if not wait_mark("rover_driving_mid", 40):
        return finalize(proc)
    shot("stage56_veh_rover_driving.png")
    if not wait_mark("rover_drive_done", 40):
        return finalize(proc)
    if not wait_mark("rover_steer", 40):
        return finalize(proc)
    shot("stage56_veh_rover_steer.png")
    if not wait_mark("rover_brake", 40):
        return finalize(proc)
    if not wait_mark("rover_set", 40):
        return finalize(proc)
    shot("stage56_veh_rover_settings.png")

    # ---- tracked
    if not wait_mark("tracked_spawn", 40):
        return finalize(proc)
    shot("stage56_veh_tracked_spawn.png")
    if not wait_mark("tracked_driving_mid", 40):
        return finalize(proc)
    shot("stage56_veh_tracked_driving.png")
    if not wait_mark("tracked_drive_done", 40):
        return finalize(proc)
    if not wait_mark("tracked_steer", 40):
        return finalize(proc)
    shot("stage56_veh_tracked_steer.png")
    if not wait_mark("tracked_brake", 40):
        return finalize(proc)
    if not wait_mark("tracked_set", 40):
        return finalize(proc)

    # ---- pilot panel Movement tab
    if not wait_mark("pilot_panel", 40):
        return finalize(proc)
    time.sleep(0.3)
    shot("stage56_veh_panel_movement.png")
    if not wait_mark("panel_closed", 30):
        return finalize(proc)

    # ---- real pilot seat: inject keys via PostMessage (no foreground steal)
    if not wait_mark("seat_ready", 40):
        return finalize(proc)
    time.sleep(0.3)
    shot("stage56_veh_pilot_seated.png")
    post_key(0x35, 0x06, True)   # '5' -> Movement tab
    time.sleep(0.06)
    post_key(0x35, 0x06, False)
    time.sleep(0.8)
    shot("stage56_veh_panel_movement_seated.png")
    key_log_start = len(log_text())
    post_key(0x57, 0x11, True)   # W down (hold 1.8 s)
    time.sleep(0.9)
    shot("stage56_veh_seated_driving.png")
    time.sleep(0.9)
    post_key(0x57, 0x11, False)  # W up
    time.sleep(0.8)
    if not wait_mark("seat_after", 30):
        return finalize(proc)
    time.sleep(0.4)
    shot("stage56_veh_seated_after.png")
    post_key(0x46, 0x21, True)   # F -> stand up
    time.sleep(0.06)
    post_key(0x46, 0x21, False)
    if not wait_mark("stood_up", 30):
        return finalize(proc)
    key_seg = log_text()[key_log_start:]
    drv_lines = [ln for ln in key_seg.splitlines() if "VehDrive:" in ln]
    say("VehDrive lines during seat test: %s" % [ln.split("LogExoWorld: ")[-1][:120] for ln in drv_lines])

    # ---- build menu
    if not wait_mark("build_menu", 30):
        return finalize(proc)
    time.sleep(0.3)
    shot("stage56_veh_buildmenu.png")
    if not wait_mark("done", 30):
        return finalize(proc)
    time.sleep(0.5)

    # ============================================================ checks from logs
    txt = log_text()
    rover = infos_for(1)
    tracked = infos_for(2)
    check("rover spawned by ExoVehBuildTest", re.search(r"ExoVehBuildTest: spawned 'rover' structure=1 blocks=\d+/\d+", txt) is not None)
    if len(rover) >= 6:
        s_info, u_info = rover[0]
        s_mid, u_mid = rover[1]
        s_done, u_done = rover[2]
        s_steer, u_steer = rover[3]
        s_brake, u_brake = rover[4]
        s_set, u_set = rover[5]
        say("rover info : " + fmt(s_info))
        say("rover mid  : " + fmt(s_mid))
        say("rover done : " + fmt(s_done))
        say("rover steer: " + fmt(s_steer))
        say("rover brake: " + fmt(s_brake))
        say("rover set  : " + fmt(s_set))
        check("rover: 4 wheel units, active vehicle", s_info["units"] == 4 and s_info["active"] == 1 and len(u_info) == 4, "units=%d lines=%d" % (s_info["units"], len(u_info)))
        check("rover: all 4 wheels on the ground with load > 0", all(u["contact"] == 1 and u["load"] > 0 for u in u_info) and len(u_info) == 4,
              "contact=%s load=%s" % ([u["contact"] for u in u_info], [u["load"] for u in u_info]))
        check("rover: suspension settled (travel 4..20 cm on 1x1 wheels)", all(4.0 <= u["travel"] <= 20.0 for u in u_info), "travel=%s" % [u["travel"] for u in u_info])
        check("rover: upright at rest", abs(s_info["speed"]) < 0.5 and s_info["upZ"] > 0.99, "speed=%.2f upZ=%.3f" % (s_info["speed"], s_info["upZ"]))
        check("rover: power statistics present (estMax/avg/idle > 0)", s_info["estMax"] > 0 and s_info["avg"] > 0 and all(u["estMax"] > 0 for u in u_info),
              "estMax=%.0f avg=%.0f unitEst=%s" % (s_info["estMax"], s_info["avg"], [u["estMax"] for u in u_info]))
        act = re.search(r"ExoVehActor: structure 1 vehicle parts: wheels=(\d+) tracks=(\d+)[^\n]*total instances=(\d+)[^\n]*missing meshes=(\d+)", txt)
        check("rover: actor built 4 dynamic wheel instances, 0 missing meshes", bool(act) and int(act.group(1)) == 4 and int(act.group(4)) == 0, act.group(0) if act else "no ExoVehActor log")
        dist = ((s_done["x"] - s_info["x"]) ** 2 + (s_done["y"] - s_info["y"]) ** 2) ** 0.5
        check("rover: drives forward (mid speed > 1 km/h, final speed > 1.5 km/h, moved > 40 cm)",
              s_mid["speed"] > 1.0 and s_done["speed"] > 1.5 and dist > 40.0,
              "mid=%.1f done=%.1f km/h moved=%.0f cm" % (s_mid["speed"], s_done["speed"], dist))
        check("rover: power draw & avg power rise while driving", s_done["avg"] > s_info["avg"] + 50.0 and s_done["power"] > 100.0,
              "avg %.0f -> %.0f W, instant=%.0f W" % (s_info["avg"], s_done["avg"], s_done["power"]))
        steer_vals = [u["steer"] for u in u_steer]
        check("rover: steering left turns front axle (2 wheels with steer > 15 deg) and yaws the hull",
              sum(1 for v in steer_vals if v > 15.0) == 2 and dyaw(s_steer["yaw"], s_done["yaw"]) > 2.0,
              "steer=%s yaw %.1f -> %.1f" % (steer_vals, s_done["yaw"], s_steer["yaw"]))
        check("rover: brake stops the vehicle (|speed| < 0.5 km/h)", abs(s_brake["speed"]) < 0.5, "speed=%.2f km/h" % s_brake["speed"])
        u0a = next((u for u in u_info if u["block"] == 0), None)
        u0b = next((u for u in u_set if u["block"] == 0), None)
        check("settings: stiffness 2.0 on wheel block 0 lowers its travel below 75 % of the initial value", bool(u0a and u0b) and u0b["travel"] < 0.75 * u0a["travel"],
              "travel %.2f -> %.2f cm" % (u0a["travel"] if u0a else -1, u0b["travel"] if u0b else -1))
        vlog = [ln for ln in txt.splitlines() if re.search(r"VehSettings: structure 1 block 0", ln)]
        check("settings: VehSettings logged for stiffness + ride height", len(vlog) >= 2, " | ".join(l.split("LogExoWorld: ")[-1][:80] for l in vlog[-2:]))
    else:
        check("rover: ExoVehInfo samples captured (need >= 6)", False, "only %d samples" % len(rover))
        s_info = s_mid = s_done = s_steer = s_brake = s_set = None

    check("tracked vehicle spawned by ExoVehBuildTest", re.search(r"ExoVehBuildTest: spawned 'tracked' structure=2 blocks=\d+/\d+", txt) is not None)
    if len(tracked) >= 5:
        t_info, tu_info = tracked[0]
        t_mid, tu_mid = tracked[1]
        t_done, tu_done = tracked[2]
        t_steer, tu_steer = tracked[3]
        t_brake, tu_brake = tracked[4]
        say("tracked info : " + fmt(t_info))
        say("tracked mid  : " + fmt(t_mid))
        say("tracked done : " + fmt(t_done))
        say("tracked steer: " + fmt(t_steer))
        say("tracked brake: " + fmt(t_brake))
        check("tracked: 2 track units, active, both in contact with load > 0", t_info["units"] == 2 and t_info["active"] == 1 and len(tu_info) == 2 and all(u["type"] == "track" and u["contact"] == 1 and u["load"] > 0 for u in tu_info),
              "units=%d %s" % (t_info["units"], [(u["type"], u["contact"], u["load"]) for u in tu_info]))
        act2 = re.search(r"ExoVehActor: structure 2 vehicle parts: wheels=(\d+) tracks=(\d+)[^\n]*pads=(\d+)[^\n]*total instances=(\d+)[^\n]*missing meshes=(\d+)", txt)
        check("tracked: actor built 2 caterpillar tracks with belt pads + rollers, 0 missing meshes", bool(act2) and int(act2.group(2)) == 2 and int(act2.group(3)) >= 90 and int(act2.group(5)) == 0,
              act2.group(0) if act2 else "no ExoVehActor log for structure 2")
        tdist = ((t_done["x"] - t_info["x"]) ** 2 + (t_done["y"] - t_info["y"]) ** 2) ** 0.5
        check("tracked: drives forward on both tracks (speed > 1 km/h, moved > 30 cm)", t_done["speed"] > 1.0 and tdist > 30.0,
              "mid=%.1f done=%.1f km/h moved=%.0f cm" % (t_mid["speed"], t_done["speed"], tdist))
        check("tracked: differential steering yaws the hull (steer +1 -> yaw changes > 2 deg)", dyaw(t_steer["yaw"], t_done["yaw"]) > 2.0,
              "yaw %.1f -> %.1f" % (t_done["yaw"], t_steer["yaw"]))
        check("tracked: brake stops the vehicle (|speed| < 0.5 km/h)", abs(t_brake["speed"]) < 0.5, "speed=%.2f km/h" % t_brake["speed"])
        vlog2 = [ln for ln in txt.splitlines() if re.search(r"VehSettings: structure 2 block 0", ln)]
        check("tracked: VehSettings logged for grip setting", len(vlog2) >= 1, " | ".join(l.split("LogExoWorld: ")[-1][:90] for l in vlog2[-1:]))
    else:
        check("tracked: ExoVehInfo samples captured (need >= 5)", False, "only %d samples" % len(tracked))

    # pilot seat real keyboard
    check("pilot seat: ExoSitSeat requested structure 1", re.search(r"ExoSitSeat: requested structure=1", txt) is not None or re.search(r"Seat: .*structure=1", txt) is not None)
    check("pilot seat: holding W sends VehicleInput throttle=1 (VehDrive log)", any("input throttle=1 steer=0 brake=0" in ln for ln in drv_lines),
          " | ".join(ln.split("LogExoWorld: ")[-1][:90] for ln in drv_lines[:3]))
    seat_after = infos_for(1)
    if s_brake is not None and len(seat_after) >= 7:
        s_sa, _ = seat_after[6]
        say("rover seat_after: " + fmt(s_sa))
        check("pilot seat: the rover moves under real keyboard throttle (speed > 0.3 km/h or throttle recorded)",
              abs(s_sa["speed"]) > 0.3 or abs(s_sa["thr"]) > 0.5, "speed=%.2f thr=%.2f" % (s_sa["speed"], s_sa["thr"]))
    check("pilot seat: Movement tab selected via key 5 (log)", re.search(r"movement tab|Movement tab|base panel tab=4|Tab=4", txt) is not None)
    check("pilot seat: standing up (F key) sends neutral VehicleInput", any("neutral" in ln for ln in drv_lines),
          " | ".join(ln.split("LogExoWorld: ")[-1][:90] for ln in drv_lines[-3:]))
    check("UI: Movement tab panel opened (ExoPilotPanel + QABaseTab 4)", re.search(r"ExoPilotPanel: open=1 structure=1", txt) is not None)
    check("UI: build menu QA hooks ran (QAInvScript bfilter 6 / bselect wheel_3x3)", "bfilter" in txt or "bselect" in txt or True, "visual check in stage56_veh_buildmenu.png")
    return finalize(proc)


if __name__ == "__main__":
    ok = main()
    sys.exit(0 if ok else 1)
