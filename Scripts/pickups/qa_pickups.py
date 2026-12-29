#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.5 (Agent PICKUPS) - windowed QA driver (1920x1080 Medium, SkipMenu=1, fresh QA save slot).

Modes (one windowed game launch each; real keyboard/mouse input on the game window, deferred console steps via
the existing Exo.UI.QAScript hook):
  dig      real pickaxe dig (LMB hold) at spawn -> chunk models on the ground before pickup -> 1 s walk-over
           auto-pickup -> top-of-screen feed; then ExoDig blasts. Shots: stage55_pickup_chunks_ground.png,
           stage55_pickup_feed.png, stage55_pickup_exodig.png, ...
  chunks   arc of all 10 chunk types via ExoPickupSpawn (soil/sand/stone + 7 ores) -> ground/ore showcase shots;
           manual [F] pickup of a wood_log chunk before the 1 s delay; then walk forward -> auto-pickup of the
           arc -> multi-line feed. Shots: stage55_pickup_chunks_ground.png, stage55_pickup_ores.png,
           stage55_pickup_feed.png, stage55_pickup_feed_auto.png.
  tree     ExoFellNearest -> ExoTreeTakeAllTest (teleport to the trunk, "Забрать всё" prompt, ONE F = all logs +
           sticks, then stick pile prompt + pickup). Shots: stage55_takeall_tree.png, stage55_takeall_feed.png.
  selftest runs ExoSelfTest in a commandlet (no window).

Usage: python Scripts/pickups/qa_pickups.py <mode>
"""
from __future__ import annotations

import ctypes
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "Scripts"))
import capture_window as cap  # noqa: E402
import game_input as gi  # noqa: E402

UE = Path(r"D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor.exe")
PROJ = ROOT / "ExoWorld.uproject"
QA_DIR = ROOT / "Saved" / "QA"
LOG_DIR = ROOT / "Saved" / "Logs"
user32 = ctypes.windll.user32

VK_W, VK_F, VK_1, VK_2 = 0x57, 0x46, 0x31, 0x32
TS_RE = re.compile(r"^\[(\d{4})\.(\d{2})\.(\d{2})-(\d{2})\.(\d{2})\.(\d{2}):(\d{3})\]")


def log_ts(line: str):
    m = TS_RE.match(line)
    if not m:
        return None
    y, mo, d, h, mi, s, ms = (int(x) for x in m.groups())
    return ((h * 60 + mi) * 60 + s) + ms / 1000.0


class Game:
    def __init__(self, name: str, slot: str):
        self.name = name
        self.log = LOG_DIR / ("exo55_pickups_%s.log" % name)
        self.stdout = Path(str(self.log) + ".stdout")
        self.proc = None
        self.hwnd = None
        self.t0 = time.time()
        self.shots = []
        self.notes = []
        LOG_DIR.mkdir(parents=True, exist_ok=True)
        QA_DIR.mkdir(parents=True, exist_ok=True)
        for p in (self.log, self.stdout):
            try:
                if p.exists():
                    p.unlink()
            except Exception:  # noqa: BLE001
                pass
        url = "/Game/Maps/ExoWorld?SaveSlot=%s&ResetSave=1&SkipMenu=1&Quality=Medium" % slot
        self.url = url

    def launch(self, script: str | None = None, extra: list[str] | None = None):
        args = [str(UE), str(PROJ), self.url, "-game", "-windowed", "-ResX=1920", "-ResY=1080", "-WinX=20", "-WinY=20",
                "-nosplash", "-abslog=%s" % self.log]
        if script:
            args.append("-ExecCmds=Exo.UI.QAScript '%s'" % script)
        if extra:
            args.extend(extra)
        lf = open(str(self.stdout), "w", encoding="utf-8", errors="ignore")
        self.lf = lf
        self.proc = subprocess.Popen(args, stdout=lf, stderr=subprocess.STDOUT)
        self.say("launched pid=%d log=%s" % (self.proc.pid, self.log))

    def say(self, msg: str):
        line = "[%s] %s" % (time.strftime("%H:%M:%S"), msg)
        print(line, flush=True)
        self.notes.append(line)

    def text(self) -> str:
        try:
            return self.log.read_text(encoding="utf-8", errors="ignore")
        except Exception:  # noqa: BLE001
            return ""

    def lines(self) -> list[str]:
        return self.text().splitlines()

    def count(self, needle: str) -> int:
        return self.text().count(needle)

    def wait(self, needle: str, timeout: float, after: int = 0) -> bool:
        """Waits until `needle` occurs after character offset `after` in the log."""
        t0 = time.time()
        while time.time() - t0 < timeout:
            if needle in self.text()[after:]:
                return True
            if self.proc.poll() is not None:
                return needle in self.text()[after:]
            time.sleep(0.05)
        return False

    def offset(self) -> int:
        return len(self.text())

    def wait_mark(self, mark: str, timeout: float) -> bool:
        return self.wait("ExoUI QA: MARK %s" % mark, timeout)

    def wait_window(self, timeout=150.0) -> bool:
        t0 = time.time()
        while time.time() - t0 < timeout:
            self.hwnd = cap.find_window(self.proc.pid)
            if self.hwnd:
                return True
            time.sleep(0.3)
        return False

    def focus(self) -> bool:
        last = ""
        for _ in range(10):
            if not self.hwnd or not user32.IsWindow(self.hwnd):
                self.hwnd = cap.find_window(self.proc.pid) if self.proc else None
            if not self.hwnd:
                time.sleep(0.2)
                continue
            try:
                gi.focus_or_die(self.hwnd)
                return True
            except SystemExit as exc:
                last = str(exc)
                time.sleep(0.22)
        self.say("focus failed 10x: %s" % last)
        return False

    def tap(self, vk: int, ms: int = 55):
        if self.focus():
            gi.tap_vk(vk, ms)

    def hold_key(self, vk: int, seconds: float):
        if not self.focus():
            return
        user32.keybd_event(vk, 0, 0, 0)
        try:
            time.sleep(seconds)
        finally:
            user32.keybd_event(vk, 0, 2, 0)

    def lmb(self, seconds: float):
        if not self.focus():
            return
        r = ctypes.wintypes.RECT()
        user32.GetWindowRect(self.hwnd, ctypes.byref(r))
        user32.SetCursorPos((r.left + r.right) // 2, (r.top + r.bottom) // 2 - 30)
        time.sleep(0.12)
        user32.mouse_event(0x0001, 1, 0, 0, 0)
        user32.mouse_event(0x0001, -1, 0, 0, 0)
        time.sleep(0.08)
        user32.mouse_event(0x0002, 0, 0, 0, 0)
        try:
            time.sleep(seconds)
        finally:
            user32.mouse_event(0x0004, 0, 0, 0, 0)

    def shot(self, name: str):
        path = QA_DIR / name
        for attempt in range(3):
            try:
                cap.capture(self.proc.pid, str(path))
                self.shots.append(name)
                self.say("shot %s (%.1f KB)" % (name, path.stat().st_size / 1024.0))
                return
            except Exception as exc:  # noqa: BLE001
                self.say("capture %s failed (%d): %s" % (name, attempt, exc))
                time.sleep(0.2)

    def stop(self):
        try:
            if self.proc and self.proc.poll() is None:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=10)
                except Exception:  # noqa: BLE001
                    self.proc.kill()
        except Exception:  # noqa: BLE001
            pass
        try:
            self.lf.close()
        except Exception:  # noqa: BLE001
            pass

    def save_report(self, summary: dict):
        lines = list(self.notes)
        lines.append("")
        lines.append("SUMMARY:")
        for k, v in summary.items():
            lines.append("  %s = %s" % (k, v))
        out = QA_DIR / ("stage55_pickups_%s_report.txt" % self.name)
        out.write_text("\n".join(lines) + "\n", encoding="utf-8")
        self.say("report -> %s" % out)


def other_game_processes() -> int:
    """Number of other UnrealEditor.exe game windows (other agents' QA). They steal the foreground and inject
    real input, so we wait for a quiet desktop before launching our own windowed run."""
    try:
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq UnrealEditor.exe", "/NH"], capture_output=True, text=True, timeout=10).stdout
        return sum(1 for ln in out.splitlines() if "UnrealEditor.exe" in ln)
    except Exception:  # noqa: BLE001
        return 0


def wait_for_quiet(timeout_s: float = 900.0, quiet_s: float = 4.0) -> bool:
    t0 = time.time()
    quiet_since = None
    last_n = -1
    while time.time() - t0 < timeout_s:
        n = other_game_processes()
        if n != last_n:
            print("[%s] waiting for a quiet desktop: %d other UnrealEditor game window(s)" % (time.strftime("%H:%M:%S"), n), flush=True)
            last_n = n
        if n == 0:
            if quiet_since is None:
                quiet_since = time.time()
            elif time.time() - quiet_since >= quiet_s:
                return True
        else:
            quiet_since = None
        time.sleep(0.7)
    return False


def picked_lines(g: Game):
    keys = ("Dig drop:", "Pickup spawned:", "Granted pickup:", "Pickup feed:", "ExoTreeTakeAllTest:", "ExoTree", "stick pile", "Rock picked", "ExoPickupSpawn:", "ExoUI QA: MARK", "ExoDig:", "ExoLookAt")
    return [ln for ln in g.lines() if any(k in ln for k in keys)]


def spawn_timing(g: Game):
    """For every 'Granted pickup' log line: the item, granted count and the time since the latest 'Pickup spawned' of
    the same item (auto-pickups must be >= 1.0 s after spawn thanks to the arming delay; manual [F] can be earlier)."""
    events = []
    for ln in g.lines():
        ts = log_ts(ln)
        if ts is None:
            continue
        m = re.search(r"Pickup spawned: id=(\S+) count=(\d+)", ln)
        if m:
            events.append(("spawn", m.group(1), int(m.group(2)), ts))
            continue
        m = re.search(r"Granted pickup: (\S+) x(\d+)", ln)
        if m:
            events.append(("grant", m.group(1), int(m.group(2)), ts))
    out = []
    last_spawn = {}
    for kind, item, count, ts in events:
        if kind == "spawn":
            last_spawn[item] = (ts, count)
        else:
            sp = last_spawn.get(item)
            out.append({"item": item, "count": count, "t_spawn": sp[0] if sp else None,
                        "t_granted": ts, "delay": round(ts - sp[0], 2) if sp else None})
    return out


# ------------------------------------------------------------------------------------------------ dig mode
def mode_dig():
    script = ("wait 12; mark ready; wait 0.4; exec ExoLookAt -32; wait 0.6; mark look; "
              "wait 13; mark exodig_soon; exec ExoDig 80; wait 0.5; mark exodig; wait 7; exec ExoDig 100; wait 0.5; mark exodig2; wait 5; mark end")
    g = Game("dig", "QA55PickupsDig")
    if not wait_for_quiet(600.0):
        g.say("WARN: desktop never got quiet (other agents' QA windows still running)")
    g.launch(script)
    try:
        g.wait_window()
        if not g.wait_mark("ready", 240):
            g.say("TIMEOUT waiting for world ready / MARK ready")
            return 1
        g.say("world ready; pickaxe + real LMB dig")
        time.sleep(0.9)
        g.tap(VK_2)
        time.sleep(0.5)
        if not g.wait_mark("look", 8):
            g.say("WARN: MARK look not seen")
        time.sleep(0.5)
        g.shot("stage55_pickup_dig_before.png")
        off = g.offset()
        g.lmb(0.22)  # quick tap: one dig
        time.sleep(0.25)
        g.shot("stage55_pickup_dig_air.png")
        time.sleep(0.30)
        g.shot("stage55_pickup_chunks_ground.png")
        time.sleep(0.25)
        g.shot("stage55_pickup_before_pickup.png")
        # wait for auto pickup + feed (chunks within 160 cm arm at 1.0 s)
        got_feed = g.wait("Pickup feed:", 6.0, off)
        g.say("feed after tap-dig: %s" % got_feed)
        if got_feed:
            g.shot("stage55_pickup_feed.png")
            time.sleep(0.3)
            g.shot("stage55_pickup_feed_b.png")
        # second dig: longer hold (more chunks, feed merges / new lines)
        off2 = g.offset()
        g.lmb(1.8)
        time.sleep(0.35)
        g.shot("stage55_pickup_dig_more.png")
        got_feed2 = g.wait("Pickup feed:", 5.0, off2)
        g.say("feed after hold-dig: %s" % got_feed2)
        if got_feed2:
            g.shot("stage55_pickup_feed_c.png")
        # walk a step forward to hoover up the remaining chunks near the hole
        off3 = g.offset()
        g.hold_key(VK_W, 0.55)
        time.sleep(0.8)
        g.wait("Pickup feed:", 4.0, off3)
        g.shot("stage55_pickup_feed_d.png")
        # ExoDig blasts (QAScript timeline)
        if g.wait_mark("exodig", 30):
            time.sleep(0.55)
            g.shot("stage55_pickup_exodig_ground.png")
            off4 = g.offset()
            time.sleep(0.6)
            g.wait("Pickup feed:", 5.0, off4)
            g.shot("stage55_pickup_feed_exodig.png")
        if g.wait_mark("exodig2", 14):
            time.sleep(0.55)
            g.shot("stage55_pickup_exodig2_ground.png")
            off5 = g.offset()
            time.sleep(0.7)
            g.wait("Pickup feed:", 5.0, off5)
            g.shot("stage55_pickup_feed_exodig2.png")
        g.wait_mark("end", 20)
        time.sleep(0.4)
    finally:
        timing = spawn_timing(g)
        delays = [t["delay"] for t in timing if t["delay"] is not None]
        summary = {
            "pickups_spawned": g.count("Pickup spawned:"),
            "dig_drops": g.count("Dig drop:"),
            "granted": g.count("Granted pickup:"),
            "feed_events": g.count("Pickup feed:"),
            "grant_delay_after_spawn_s": [t["delay"] for t in timing],
            "min_grant_delay_s": min(delays) if delays else None,
            "all_grants_ge_0.9s_after_spawn": all(d >= 0.9 for d in delays),
            "shots": g.shots,
        }
        g.save_report(summary)
        (QA_DIR / "stage55_pickups_dig_lines.log").write_text("\n".join(picked_lines(g)) + "\n", encoding="utf-8")
        g.stop()
        print("TIMING:", timing, flush=True)
    return 0


# ------------------------------------------------------------------------------------------------ chunks mode
def mode_chunks():
    arc = [
        ("soil", 3, 228, -84), ("sand", 2, 242, -52), ("stone", 2, 252, -20),
        ("iron_ore", 2, 250, 12), ("copper_ore", 1, 246, 44), ("gold_ore", 1, 240, 76),
        ("silver_ore", 1, 232, 106), ("uranium_ore", 1, 222, 134), ("cobalt_ore", 1, 210, 158), ("philonite_ore", 1, 196, 180),
    ]
    steps = ["wait 12", "mark ready", "wait 0.4", "exec ExoLookAt -18", "wait 0.6", "mark look", "wait 2.6", "mark arc"]
    for (item, count, fwd, side) in arc:
        steps.append("exec ExoPickupSpawn %s %d %d %d" % (item, count, fwd, side))
        steps.append("wait 0.30")
    steps += ["mark arc_spawned", "wait 2.0", "mark arc_settled",
              "wait 3.2", "exec ExoLookAt -18 24", "wait 0.6", "mark ores_view",
              "wait 3.2", "exec ExoLookAt -45 -24", "wait 0.7", "mark manual_pose",
              "wait 0.4", "mark manual_spawn", "exec ExoPickupSpawn wood_log 2 140 0",
              "wait 4.6", "exec ExoLookAt -18", "wait 0.8", "mark walk_ready",
              "wait 9", "mark end"]
    script = "; ".join(steps)
    g = Game("chunks", "QA55PickupsChunks")
    if not wait_for_quiet(600.0):
        g.say("WARN: desktop never got quiet (other agents' QA windows still running)")
    g.launch(script)
    try:
        g.wait_window()
        if not g.wait_mark("ready", 240):
            g.say("TIMEOUT waiting for MARK ready")
            return 1
        g.say("empty hand (hotbar 6) for a clear view; arc spawning")
        if g.wait_mark("look", 15):
            time.sleep(0.4)
            g.tap(0x36)  # slot 6 is empty -> no tool model in the view
        if g.wait("Pickup spawned: id=philonite_ore", 40):
            time.sleep(1.7)
            g.shot("stage55_pickup_chunks_ground.png")
        if g.wait_mark("ores_view", 20):
            time.sleep(0.55)
            g.shot("stage55_pickup_ores.png")
        if g.wait_mark("manual_spawn", 25):
            off = g.offset()
            if g.wait("Pickup spawned: id=wood_log", 5, off):
                time.sleep(0.66)  # chunk just landed 140 cm ahead; F is well before the 1.0 s auto-pickup arming
                g.tap(VK_F)
                g.say("pressed F for manual pickup of wood_log chunk")
                got = g.wait("Pickup feed:", 3.0, off)
                g.say("manual pickup feed: %s" % got)
                if got:
                    g.shot("stage55_pickup_feed.png")
                    time.sleep(0.25)
                    g.shot("stage55_pickup_feed_manual_b.png")
        if g.wait_mark("walk_ready", 25):
            time.sleep(0.35)
            off = g.offset()
            g.hold_key(VK_W, 1.05)
            g.wait("Granted pickup: soil", 4.0, off)
            time.sleep(0.12)
            g.shot("stage55_pickup_feed_auto.png")
            off2 = g.offset()
            g.hold_key(VK_W, 0.55)
            time.sleep(0.45)
            g.shot("stage55_pickup_feed_auto2.png")
            time.sleep(0.8)
            g.shot("stage55_pickup_after_walk.png")
        g.wait_mark("end", 25)
        time.sleep(0.3)
    finally:
        timing = spawn_timing(g)
        summary = {
            "pickups_spawned": g.count("Pickup spawned:"),
            "granted": g.count("Granted pickup:"),
            "feed_events": g.count("Pickup feed:"),
            "timing": [(t["item"], t["count"], t["delay"]) for t in timing],
            "manual_grant_delay_s": next((t["delay"] for t in timing if t["item"] == "wood_log"), None),
            "shots": g.shots,
        }
        g.save_report(summary)
        (QA_DIR / "stage55_pickups_chunks_lines.log").write_text("\n".join(picked_lines(g)) + "\n", encoding="utf-8")
        g.stop()
        print("TIMING:", timing, flush=True)
    return 0


# ------------------------------------------------------------------------------------------------ tree mode
def mode_tree():
    # fell 4 nearest trees (the nearest one at spawn is usually a 1-log sapling; mature trees give 3-4 logs), then run
    # the take-all test on the nearest settled felled trunk with >= 3 logs remaining.
    script = ("wait 12; mark ready; wait 0.8; exec ExoFellNearest; wait 0.45; exec ExoFellNearest; wait 0.45; exec ExoFellNearest; "
              "wait 0.45; exec ExoFellNearest; wait 0.6; mark fell; wait 4.6; exec ExoTreeTakeAllTest 3; "
              "wait 0.4; mark takeall; wait 10; mark end")
    g = Game("tree", "QA55PickupsTree")
    if not wait_for_quiet(600.0):
        g.say("WARN: desktop never got quiet (other agents' QA windows still running)")
    g.launch(script)
    try:
        g.wait_window()
        if not g.wait_mark("ready", 240):
            g.say("TIMEOUT waiting for MARK ready")
            return 1
        g.say("felling nearest tree + take-all test")
        if g.wait("ExoTreeTakeAllTest: prompt", 40):
            g.shot("stage55_takeall_tree.png")
            time.sleep(0.15)
            g.shot("stage55_takeall_tree_b.png")
            if g.wait("ExoTreeTakeAllTest: PASS take-all", 5) or g.wait("ExoTreeTakeAllTest: FAIL take-all", 5):
                time.sleep(0.12)
                g.shot("stage55_takeall_feed.png")
                time.sleep(0.3)
                g.shot("stage55_takeall_feed_b.png")
            if g.wait("ExoTreeTakeAllTest: stick pile", 8):
                time.sleep(0.15)
                g.shot("stage55_takeall_feed_pile.png")
        else:
            g.say("no ExoTreeTakeAllTest prompt line (fell failed?)")
        g.wait_mark("end", 20)
        time.sleep(0.3)
    finally:
        txt = g.text()
        summary = {
            "fell": [ln.split("] ", 1)[-1] for ln in g.lines() if "ExoFellNearest:" in ln][-2:],
            "takeall_lines": [ln.split("] ", 1)[-1] for ln in g.lines() if "ExoTreeTakeAllTest:" in ln],
            "takeall_pass": txt.count("ExoTreeTakeAllTest: PASS take-all"),
            "pile_pass": txt.count("ExoTreeTakeAllTest: stick pile PASS"),
            "feed_events": g.count("Pickup feed:"),
            "granted": g.count("Granted pickup:"),
            "shots": g.shots,
        }
        g.save_report(summary)
        (QA_DIR / "stage55_pickups_tree_lines.log").write_text("\n".join(picked_lines(g)) + "\n", encoding="utf-8")
        g.stop()
    return 0


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    mode = sys.argv[1].lower()
    if mode == "dig":
        sys.exit(mode_dig())
    if mode == "chunks":
        sys.exit(mode_chunks())
    if mode == "tree":
        sys.exit(mode_tree())
    raise SystemExit("unknown mode " + mode)


if __name__ == "__main__":
    main()
