"""QA Stage 5.5: capture the spawn-in growth animation sequence.

The game is started with -ExoGrowTest=<grow_delay> (seconds after vegetation world init). At that moment the
vegetation/tree/rock visuals around the local player are cleared and rebuilt, so the grass/shrubs grow from tiny
start scale to full size in front of the camera. This script waits for 'Vegetation subsystem initialized' in the
log, then starts capturing the game window shortly before the trigger and keeps capturing every <shots> ms.

Usage:
  python qa_stage55_growth.py <pid> <log> <outdir> <grow_delay_sec> [--shots 120] [--prefix stage55_grass_grow_]
                             [--before 0.35] [--duration 3.0] [--stop-after]

Writes <outdir>/<prefix>NNN.png and <outdir>/<prefix>timestamps.csv (file, real_time relative to trigger, wall_clock).
"""
import ctypes
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import capture_window as cap

user32 = ctypes.windll.user32


def log_text(path):
    try:
        with open(path, "r", encoding="utf-8", errors="ignore") as f:
            return f.read()
    except Exception:
        return ""


def main():
    args = list(sys.argv[1:])
    flags = {}
    pos = []
    i = 0
    while i < len(args):
        a = args[i]
        if a.startswith("--"):
            if a == "--stop-after":
                flags[a] = True; i += 1
            else:
                flags[a] = args[i + 1] if i + 1 < len(args) else ""; i += 2
        else:
            pos.append(a); i += 1
    if len(pos) < 4:
        raise SystemExit(__doc__)
    pid = int(pos[0]); log = pos[1]; outdir = pos[2]; grow_delay = float(pos[3])
    shots_ms = float(flags.get("--shots", "120"))
    prefix = flags.get("--prefix", "stage55_grass_grow_")
    before = float(flags.get("--before", "0.35"))
    duration = float(flags.get("--duration", "3.0"))
    os.makedirs(outdir, exist_ok=True)

    hwnd = None
    t0 = time.time()
    while time.time() - t0 < 180:
        hwnd = cap.find_window(pid)
        if hwnd and "Vegetation subsystem initialized" in log_text(log):
            break
        time.sleep(0.1)
    if not hwnd:
        raise SystemExit("window not found")
    world_t0 = time.time()
    # wait until shortly before the trigger (the trigger is grow_delay after the subsystem's world-time zero;
    # world time starts a moment after InitializeWorld, so aim a bit early and let the log line confirm).
    target = world_t0 + max(0.0, grow_delay - before)
    while time.time() < target:
        time.sleep(0.02)
    # make sure the window is foreground (PrintWindow works without focus, focus keeps the scene active)
    try:
        user32.SetForegroundWindow(hwnd)
    except Exception:
        pass
    ts_file = open(os.path.join(outdir, prefix + "timestamps.csv"), "w", encoding="utf-8")
    ts_file.write("file,trigger_rel_time,wall_clock,trigger_log_seen\n")
    ts_file.flush()
    trigger_time = None
    shot_idx = 0
    start = time.time()
    next_shot = start
    try:
        while time.time() - start < duration + before:
            now = time.time()
            if trigger_time is None and "ExoGrowTest: triggering regrow" in log_text(log):
                trigger_time = time.time()
            if now >= next_shot:
                path = os.path.join(outdir, "%s%03d.png" % (prefix, shot_idx))
                try:
                    cap.capture(pid, path)
                    rel = (time.time() - (trigger_time if trigger_time else start)) if trigger_time else (time.time() - start - before)
                    ts_file.write("%s,%.3f,%s,%d\n" % (os.path.basename(path), rel, time.strftime("%H:%M:%S"), 1 if trigger_time else 0))
                    ts_file.flush()
                    shot_idx += 1
                except Exception as e:
                    print("capture failed:", e)
                next_shot = time.time() + shots_ms / 1000.0
            time.sleep(0.01)
    finally:
        ts_file.close()
    print("captured %d frames, trigger_seen=%s" % (shot_idx, trigger_time is not None))
    if flags.get("--stop-after"):
        try:
            import subprocess
            subprocess.run(["taskkill", "/PID", str(pid), "/T", "/F"], capture_output=True)
        except Exception as e:
            print("stop failed:", e)


if __name__ == "__main__":
    main()
