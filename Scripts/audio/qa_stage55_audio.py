#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Stage 5.5 (Agent AUDIO) - windowed QA driver (1920x1080, Medium, standalone, SkipMenu).

  python Scripts/audio/qa_stage55_audio.py demo           # ExoAudioSelfTest + ExoAudioTest all + place hooks + ExoAxeTest
  python Scripts/audio/qa_stage55_audio.py water          # ExoWaterLake + walk toward/away + ExoWaterAudioStatus logs

Logs: Saved/Logs/qa55_audio_<mode>.log ; screenshots: Saved/QA/stage55_audio_<mode>.png
"""
from __future__ import annotations

import ctypes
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
LOGDIR = ROOT / "Saved" / "Logs"
SHOTDIR = ROOT / "Saved" / "QA"
VK_W, VK_S = 0x57, 0x53

user32 = ctypes.windll.user32


def log_text(log: Path) -> str:
    try:
        return log.read_text(encoding="utf-8", errors="ignore")
    except Exception:  # noqa: BLE001
        return ""


def wait_for(log: Path, needle: str, timeout: float, proc: subprocess.Popen | None = None) -> bool:
    t0 = time.time()
    while time.time() - t0 < timeout:
        if needle in log_text(log):
            return True
        if proc is not None and proc.poll() is not None:
            return needle in log_text(log)
        time.sleep(0.25)
    return False


def hold_key(pid: int, vk: int, seconds: float) -> None:
    hwnd = cap.find_window(pid)
    if not hwnd:
        print("[qa] window not found for input", flush=True)
        return
    try:
        gi.focus_or_die(hwnd)
    except SystemExit as exc:
        print(f"[qa] input skipped: {exc}", flush=True)
        return
    user32.keybd_event(vk, 0, 0, 0)
    try:
        time.sleep(seconds)
    finally:
        user32.keybd_event(vk, 0, 2, 0)
    print(f"[qa] held vk 0x{vk:02x} for {seconds:.1f}s", flush=True)


def launch(mode: str, script: str) -> tuple[subprocess.Popen, Path, object]:
    LOGDIR.mkdir(parents=True, exist_ok=True)
    SHOTDIR.mkdir(parents=True, exist_ok=True)
    log = LOGDIR / f"qa55_audio_{mode}.log"
    if log.exists():
        log.unlink()
    url = "/Game/Maps/ExoWorld?SaveSlot=QA55Audio&ResetSave=1&SkipMenu=1&Quality=Medium"
    args = [
        str(UE), str(PROJ), url, "-game", "-windowed", "-ResX=1920", "-ResY=1080", "-WinX=20", "-WinY=20",
        "-nosplash", f"-abslog={log}", f"-ExecCmds=Exo.UI.QAScript '{script}'",
    ]
    # Keep the child's stdout in a separate file: -abslog is written by UnrealEditor itself (two writers on the
    # same path would truncate each other).
    lf = open(str(log) + ".stdout", "w", encoding="utf-8", errors="ignore")
    proc = subprocess.Popen(args, stdout=lf, stderr=subprocess.STDOUT)
    return proc, log, lf


def stop(proc: subprocess.Popen, lf) -> None:
    try:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=12)
            except Exception:  # noqa: BLE001
                proc.kill()
    except Exception:  # noqa: BLE001
        pass
    try:
        lf.close()
    except Exception:  # noqa: BLE001
        pass


def mode_demo() -> int:
    script = (
        "wait 8; exec ExoAudioSelfTest; exec ExoAudioStatus; wait 1; exec ExoAudioTest all; wait 2; exec ExoAudioStatus; "
        "wait 3; exec ExoBuildDist 200; exec ExoConBuild wood_block; wait 2; exec ExoBuildPlace; wait 2; "
        "exec ExoConBuild stone_block; wait 2; exec ExoBuildPlace; wait 2; "
        "exec ExoConBuild iron_frame; wait 2; exec ExoBuildPlace; wait 2; "
        "exec ExoConBuild none; wait 1; exec ExoAxeTest; wait 34; exec ExoAudioStatus; mark end"
    )
    proc, log, lf = launch("demo", script)
    print(f"[qa] demo pid={proc.pid} log={log}", flush=True)
    try:
        got_end = wait_for(log, "ExoUI QA: MARK end", 200.0, proc)
        print(f"[qa] demo end marker: {got_end}", flush=True)
        # give the axe test a moment if it is still running, then capture a screenshot
        axe_pass = wait_for(log, "ExoAxeTest: PASS", 20.0, proc)
        print(f"[qa] axe test pass: {axe_pass}", flush=True)
        time.sleep(1.0)
        try:
            cap.capture(proc.pid, str(SHOTDIR / "stage55_audio_demo.png"))
            print("[qa] screenshot saved", flush=True)
        except Exception as exc:  # noqa: BLE001
            print(f"[qa] capture failed: {exc}", flush=True)
        txt = log_text(log)
        for needle in ("ExoAudio: play construction hit", "ExoAudio: play construction break", "ExoAudio: play construction place",
                       "ExoAudio: play construction swing", "ExoAudio: play tree event", "ExoAudio: skip", "sound asset missing",
                       "ExoAudioTest", "ExoAudioSelfTest:", "[FAIL]"):
            n = txt.count(needle)
            print(f"[qa] count '{needle}': {n}", flush=True)
        lines = [ln for ln in txt.splitlines() if ("ExoAudio: play" in ln or "ExoAudio: skip" in ln or "ExoAudioSelfTest" in ln
                                                   or "ExoAudioTest" in ln or "audio pool ready" in ln or "ExoAxeTest:" in ln
                                                   or "[console] pool=" in ln)]
        print("---- ExoAudio / ExoAxeTest log lines ----")
        for ln in lines[:80]:
            print("  " + ln[ln.find("LogExo"):] if "LogExo" in ln else "  " + ln)
        return 0
    finally:
        stop(proc, lf)


def mode_water() -> int:
    steps = []
    # initial arrival ramp (1 s status spacing)
    for _ in range(8):
        steps.append("wait 1; exec ExoWaterAudioStatus")
    steps.append("wait 14; mark lake_ready")
    # 44 one-second status samples during the walk-away / walk-toward windows
    for _ in range(44):
        steps.append("wait 1; exec ExoWaterAudioStatus")
    steps.append("mark end")
    script = "wait 8; exec ExoWaterLake; " + "; ".join(steps)
    proc, log, lf = launch("water", script)
    print(f"[qa] water pid={proc.pid} log={log}", flush=True)
    try:
        ready = wait_for(log, "ExoUI QA: MARK lake_ready", 150.0, proc)
        print(f"[qa] lake_ready marker: {ready}", flush=True)
        time.sleep(1.0)
        try:
            cap.capture(proc.pid, str(SHOTDIR / "stage55_audio_water.png"))
            print("[qa] water screenshot saved", flush=True)
        except Exception as exc:  # noqa: BLE001
            print(f"[qa] capture failed: {exc}", flush=True)
        # Walk toward the lake (W), pause, walk backwards away (S), pause, approach again (W).
        hold_key(proc.pid, VK_W, 1.8)
        time.sleep(2.6)
        hold_key(proc.pid, VK_S, 7.5)
        time.sleep(3.2)
        hold_key(proc.pid, VK_W, 2.2)
        time.sleep(1.0)
        try:
            cap.capture(proc.pid, str(SHOTDIR / "stage55_audio_water_after.png"))
        except Exception:  # noqa: BLE001
            pass
        wait_for(log, "ExoUI QA: MARK end", 60.0, proc)
        txt = log_text(log)
        statuses = [ln for ln in txt.splitlines() if "[console]" in ln and "pool=" in ln and "stream[" in ln]
        print(f"[qa] ExoWaterAudioStatus lines: {len(statuses)}")
        for ln in statuses:
            body = ln[ln.find("LogExoWaterAudio:"):] if "LogExoWaterAudio:" in ln else ln
            # compact: timestamp + stream/lake/waterfall/underwater lines
            parts = body.split(" | ")
            keep = [parts[0]] + [p for p in parts[1:] if p.startswith(("stream", "lake", "waterfall", "underwater"))]
            print("  " + " | ".join(keep))
        return 0
    finally:
        stop(proc, lf)


if __name__ == "__main__":
    mode = sys.argv[1] if len(sys.argv) > 1 else "demo"
    if mode == "demo":
        raise SystemExit(mode_demo())
    if mode == "water":
        raise SystemExit(mode_water())
    raise SystemExit("usage: qa_stage55_audio.py demo|water")
