#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ExoWorld Stage 5.1 (Agent ROCKS) - automated windowed QA for loose rocks.

Launches the game (1920x1080 windowed, Medium, SkipMenu=1, fresh save slot) with the built-in QA switch
-ExoLooseRocksTest and captures the window (PrintWindow, no input focus needed) at the interesting moments:

  Docs/Screenshots/stage51_rocks_spawn.png            (optional, --spawn) spawn vista after the scene settled
  Docs/Screenshots/stage51_rocks_highlight_prompt.png camera aimed at a loose rock: orange hover highlight shell +
                                                      `[F] Подобрать — Камень` prompt (held ~4 s by the test)
  Docs/Screenshots/stage51_rocks_after_pick.png       0.55 s after F was pressed through ExoInteraction::Execute:
                                                      rock, highlight shell and prompt are gone
  Docs/Screenshots/stage51_rocks_result.png           final frame (verdict is in the log lines printed below)

Note: the hover highlight / prompt are produced by the HUD calling ExoInteraction::Compute every frame, so they appear
as soon as the camera aims at a rock (the test's PEEK window is only a short pre-check hold before its own Compute).
The highlight material's shader is compiled on first use in a game session (~1-2 s); the script waits 2.2 s after
AIM before capturing so the shell is rendered with its final orange material.

The QA switch runs the real pipeline on the host: teleports 170 cm in front of the rock, aims at it, calls
ExoInteraction::Compute (prompt + highlight check), calls ExoInteraction::Execute (F -> PickRock ->
UExoLooseRockSubsystem::RequestPickRock -> ServerPickRock -> Client_ReceiveRockPick loop -> HandlePickEvent),
then verifies the rock is gone, `stone` was granted (1 + (Id & 1)) and Saved/WorldSaves/<slot>/rocks.exost exists.

Usage:
  python Scripts/rocks/qa_rocks.py [--slot QARocksQA] [--index 0] [--spawn] [--timeout 150]
"""
from __future__ import annotations

import argparse
import contextlib
import io
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "Scripts"))
import capture_window as cap  # noqa: E402

EXE = r"D:\Epic Games\UE_5.9\Engine\Binaries\Win64\UnrealEditor.exe"
SHOTS = ROOT / "Docs" / "Screenshots"
LINE_RE = re.compile(r"^\[\d+\.\d+\.\d+-[\d\.:]+\]\[\s*\d+\]")


def read_log(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except Exception:
        return ""


def snap(pid: int, name: str) -> None:
    with contextlib.redirect_stdout(io.StringIO()):
        cap.capture(pid, str(SHOTS / name))
    print(f"[qa] captured {name}", flush=True)


def launch(url: str, log: Path, extra: list[str]) -> subprocess.Popen:
    if log.exists():
        log.unlink()
    cmd = [EXE, str(ROOT / "ExoWorld.uproject"), url, "-game", "-windowed", "-ResX=1920", "-ResY=1080",
           "-WinX=20", "-WinY=20", "-nosplash", "-abslog=" + str(log)] + extra
    proc = subprocess.Popen(cmd)
    print(f"[qa] started pid {proc.pid} ({' '.join(extra) or 'no extra switch'})", flush=True)
    return proc


def stop(proc: subprocess.Popen) -> None:
    if proc.poll() is None:
        proc.terminate()
    try:
        proc.wait(timeout=15)
    except Exception:
        proc.kill()


def capture_spawn(url: str) -> None:
    log = ROOT / "Saved" / "Logs" / "qa51_rocks_spawn.log"
    proc = launch(url, log, [])
    t0 = time.time()
    try:
        while time.time() - t0 < 90:
            if "Loose rocks streamed" in read_log(log):
                time.sleep(16.0)  # shaders / textures settled
                snap(proc.pid, "stage51_rocks_spawn.png")
                return
            if proc.poll() is not None:
                return
            time.sleep(0.25)
        print("[qa] spawn capture: timed out waiting for the world", flush=True)
    finally:
        stop(proc)


def run_test(url: str, index: int, timeout: float) -> Path:
    log = ROOT / "Saved" / "Logs" / "qa51_rocks_auto.log"
    proc = launch(url, log, ["-ExoLooseRocksTest", f"-ExoLooseRocksTestIndex={index}"])
    t0 = time.time()
    fired_aim = fired_exec = fired_verdict = False
    try:
        while time.time() - t0 < timeout:
            text = read_log(log)
            if not fired_aim and "ExoLooseRocksTest: AIM" in text:
                fired_aim = True
                # The highlight shell uses M_RockHighlight first at AIM time; give the material shader a couple of
                # seconds to finish compiling (the test holds the aim for 4 s) before capturing the frame.
                time.sleep(2.2)
                snap(proc.pid, "stage51_rocks_highlight_prompt.png")
            if fired_aim and not fired_exec and "ExoLooseRocksTest: EXECUTE" in text:
                fired_exec = True
                time.sleep(0.55)
                snap(proc.pid, "stage51_rocks_after_pick.png")
            if not fired_verdict and ("ExoLooseRocksTest: PASS" in text or "ExoLooseRocksTest: FAIL" in text):
                fired_verdict = True
                time.sleep(1.2)
                snap(proc.pid, "stage51_rocks_result.png")
                break
            if proc.poll() is not None:
                break
            time.sleep(0.12)
        else:
            print("[qa] TIMEOUT waiting for the QA verdict", flush=True)
    finally:
        stop(proc)
    return log


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--slot", default="QARocksQA")
    ap.add_argument("--index", type=int, default=0, help="N-th nearest rock to the spawn camera (0 = nearest rock)")
    ap.add_argument("--spawn", action="store_true", help="also capture the clean spawn vista first")
    ap.add_argument("--timeout", type=float, default=150.0)
    args = ap.parse_args()

    url = f"/Game/Maps/ExoWorld?SaveSlot={args.slot}&ResetSave=1&SkipMenu=1&Quality=Medium"
    if args.spawn:
        capture_spawn(url)
    log = run_test(url, args.index, args.timeout)
    for line in read_log(log).splitlines():
        if ("ExoLooseRocksTest" in line or "Rock picked" in line or "Loose rock" in line) and "Command Line" not in line and "Metadata" not in line:
            print(LINE_RE.sub("", line), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
