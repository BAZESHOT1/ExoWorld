"""QA Stage 5.5: scripted forward walk (windowed game) with optional frame captures and simple obstacle avoidance.

Usage:
  python qa_stage55_walk.py <pid> <log> <outdir> <walk_sec> [--shots ms] [--settle sec]
                            [--sprint] [--wait-marker text] [--shot-prefix stage55_grass_grow_]
                            [--stop-after] [--csv path] [--unstuck] [--no-walk]

The script focuses the game window, holds W (and Shift for --sprint) for <walk_sec> real seconds.
With --unstuck it reads the pawn position from Saved/Profiling/ExoStreamLog.csv (written by the chunk
subsystem when -ExoStreamLog / Exo.Stream.Log is on) and, whenever the pawn makes < 250 cm progress in
1.5 s, taps Space and strafes (A/D alternating) for 0.4 s to walk around the obstacle, then resumes.
When --shots is given the window is captured every <shots> ms as <outdir>/<shot-prefix>NNN.png and
timestamps are written to <outdir>/<shot-prefix>timestamps.csv.
"""
import ctypes
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game_input as gi
import capture_window as cap

user32 = ctypes.windll.user32
VK_W = 0x57
VK_A = 0x41
VK_D = 0x44
VK_SPACE = 0x20
VK_SHIFT = 0x10


def log_text(path):
    try:
        with open(path, "r", encoding="utf-8", errors="ignore") as f:
            return f.read()
    except Exception:
        return ""


def read_last_csv_row(path):
    try:
        with open(path, "r", encoding="utf-8", errors="ignore") as f:
            lines = f.read().splitlines()
        for ln in reversed(lines):
            if ln and not ln.startswith("worldTime") and "," in ln:
                p = ln.split(",")
                if len(p) >= 28:
                    return float(p[0]), float(p[18]), float(p[19]), float(p[20]), float(p[17])
    except Exception:
        pass
    return None


def main():
    args = list(sys.argv[1:])
    flags = {}
    pos = []
    i = 0
    while i < len(args):
        a = args[i]
        if a.startswith("--"):
            if a in ("--sprint", "--stop-after", "--unstuck", "--no-walk"):
                flags[a] = True
                i += 1
            else:
                flags[a] = args[i + 1] if i + 1 < len(args) else ""
                i += 2
        else:
            pos.append(a)
            i += 1
    if len(pos) < 4:
        raise SystemExit(__doc__)
    pid = int(pos[0])
    log = pos[1]
    outdir = pos[2]
    walk_sec = float(pos[3])
    shots_ms = float(flags.get("--shots", "0"))
    settle = float(flags.get("--settle", "2.0"))
    marker = flags.get("--wait-marker", "ExoStreamGate: ready=1")
    prefix = flags.get("--shot-prefix", "stage55_grass_grow_")
    csv_path = flags.get("--csv", os.path.join(os.path.dirname(os.path.abspath(log)), "..", "Profiling", "ExoStreamLog.csv"))
    csv_path = os.path.normpath(csv_path)
    unstuck = bool(flags.get("--unstuck"))
    os.makedirs(outdir, exist_ok=True)

    hwnd = None
    t0 = time.time()
    while time.time() - t0 < 120:
        hwnd = cap.find_window(pid)
        if hwnd and marker in log_text(log):
            break
        time.sleep(0.25)
    if not hwnd:
        raise SystemExit("window not found")
    print("marker seen:", marker in log_text(log), "after %.1fs" % (time.time() - t0))
    time.sleep(settle)
    hwnd = cap.find_window(pid)
    if not hwnd:
        raise SystemExit("window vanished")
    if os.path.exists(csv_path):
        # Remember the world time at the start of the walk so the analyzer can cut the idle prefix (never delete
        # the CSV while the game is writing it: the game appends buffered rows without a header).
        start_row = read_last_csv_row(csv_path)
        if start_row is not None:
            with open(os.path.join(outdir, "csv_walk_start.txt"), "w", encoding="utf-8") as f:
                f.write("%.3f\n" % start_row[0])
            print("csv walk start worldTime = %.3f" % start_row[0])
        else:
            print("WARN: CSV not found/readable at walk start:", csv_path)

    gi.focus_or_die(hwnd)
    t_walk0 = time.time()
    if not flags.get("--no-walk"):
        user32.keybd_event(VK_W, 0, 0, 0)
    if flags.get("--sprint"):
        user32.keybd_event(VK_SHIFT, 0, 0, 0)
    start = time.time()
    next_shot = start
    shot_idx = 0
    ts_file = None
    if shots_ms > 0:
        ts_file = open(os.path.join(outdir, prefix + "timestamps.csv"), "w", encoding="utf-8")
        ts_file.write("file,real_time,wall_clock\n")
        ts_file.flush()

    # unstuck bookkeeping: only when the pawn really stops (blocked by a trunk / steep step) - one jump + strafe
    # to the side per attempt, trying the other side next time; never interrupts normal walking.
    last_check = start + 3.0
    anchor_xy = None
    strafe_key = VK_D
    strafe_until = 0.0
    unstuck_count = 0
    unstuck_cooldown_until = 0.0
    last_row = None

    keep_focus_every = 0.25
    next_focus = start
    try:
        while time.time() - start < walk_sec:
            now = time.time()
            # another editor/game window may steal the foreground mid-walk: re-focus and re-assert held keys
            if now >= next_focus:
                next_focus = now + keep_focus_every
                if user32.GetForegroundWindow() != hwnd:
                    try:
                        gi.focus_or_die(hwnd)
                        if not flags.get("--no-walk"):
                            user32.keybd_event(VK_W, 0, 0, 0)
                        if flags.get("--sprint"):
                            user32.keybd_event(VK_SHIFT, 0, 0, 0)
                        if strafe_until > now:
                            user32.keybd_event(strafe_key, 0, 0, 0)
                    except SystemExit:
                        pass
            # obstacle avoidance
            if unstuck and now - last_check >= 2.0:
                row = read_last_csv_row(csv_path)
                if row is not None:
                    last_row = row
                    x, y = row[1], row[2]
                    if anchor_xy is not None and now >= unstuck_cooldown_until:
                        dist = ((x - anchor_xy[0]) ** 2 + (y - anchor_xy[1]) ** 2) ** 0.5
                        if dist < 120.0:
                            # blocked: jump and step sideways for 0.45 s, then try walking straight again
                            unstuck_count += 1
                            print("unstuck #%d at (%.0f, %.0f) moved %.0f cm in 2.0 s" % (unstuck_count, x, y, dist))
                            user32.keybd_event(VK_SPACE, 0, 0, 0)
                            time.sleep(0.05)
                            user32.keybd_event(VK_SPACE, 0, 2, 0)
                            user32.keybd_event(strafe_key, 0, 0, 0)
                            strafe_until = now + 0.45
                            strafe_key = VK_A if strafe_key == VK_D else VK_D
                            unstuck_cooldown_until = now + 2.5
                            anchor_xy = None
                    if anchor_xy is None:
                        anchor_xy = (x, y)
                elif anchor_xy is None:
                    row = read_last_csv_row(csv_path)
                    if row is not None:
                        anchor_xy = (row[1], row[2])
                last_check = now
            if strafe_until > 0.0 and now >= strafe_until:
                user32.keybd_event(VK_A, 0, 2, 0)
                user32.keybd_event(VK_D, 0, 2, 0)
                strafe_until = 0.0
            if shots_ms > 0 and now >= next_shot:
                path = os.path.join(outdir, "%s%03d.png" % (prefix, shot_idx))
                try:
                    cap.capture(pid, path)
                    ts_file.write("%s,%.3f,%s\n" % (os.path.basename(path), time.time() - start, time.strftime("%H:%M:%S")))
                    ts_file.flush()
                    shot_idx += 1
                except Exception as e:
                    print("capture failed:", e)
                next_shot = time.time() + shots_ms / 1000.0
            else:
                time.sleep(0.02)
    finally:
        user32.keybd_event(VK_W, 0, 2, 0)
        user32.keybd_event(VK_A, 0, 2, 0)
        user32.keybd_event(VK_D, 0, 2, 0)
        if flags.get("--sprint"):
            user32.keybd_event(VK_SHIFT, 0, 2, 0)
        if ts_file:
            ts_file.close()
    print("walk done: %.1fs, %d capture(s), %d unstuck event(s)" % (time.time() - start, shot_idx, unstuck_count))
    time.sleep(1.5)
    if flags.get("--stop-after"):
        try:
            import subprocess
            subprocess.run(["taskkill", "/PID", str(pid), "/T", "/F"], capture_output=True)
        except Exception as e:
            print("stop failed:", e)


if __name__ == "__main__":
    main()
