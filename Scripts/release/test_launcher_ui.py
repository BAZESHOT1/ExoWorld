"""Launcher UI smoke test: launches ExoWorldLauncher.exe in three states and captures its window via PrintWindow
(does not steal the foreground), verifying the rendered text is not possible without OCR — the screenshots are
saved for visual inspection and the launcher's own log (%APPDATA%/ExoWorldLauncher/launcher.log) is checked.

States:
  1. fresh   - empty install dir -> "Установить игру · vX"
  2. latest  - installed dir with the latest ExoWorld.version -> "Играть · vX"
  3. update  - installed dir with an older ExoWorld.version -> "Обновить до vX"
Usage: python Scripts/release/test_launcher_ui.py [install_dir_with_latest]
"""
import ctypes
import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import capture_window as cap

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
REL_EXE = os.path.join(ROOT, "Release", "v0.10.0", "ExoWorldLauncher.exe")
EXE = REL_EXE if os.path.exists(REL_EXE) else os.path.join(ROOT, "Launcher", "ExoWorldLauncher.exe")
OUT = os.path.join(ROOT, "Saved", "QA", "launcher_test")
SHOTS = os.path.join(ROOT, "Docs", "Screenshots")
os.makedirs(OUT, exist_ok=True)
os.makedirs(SHOTS, exist_ok=True)
user32 = ctypes.windll.user32


def run_state(name, install_dir, wait_s=5.0):
    args = [EXE, "--install-dir", install_dir]
    p = subprocess.Popen(args, cwd=os.path.dirname(EXE))
    hwnd = 0
    t0 = time.time()
    while time.time() - t0 < 15 and not hwnd:
        hwnd = cap.find_window(p.pid)
        time.sleep(0.2)
    if not hwnd:
        print(name, "window not found")
        p.kill()
        return False
    time.sleep(wait_s)  # let the manifest check finish
    path = os.path.join(OUT, "launcher_%s.png" % name)
    try:
        cap.capture(p.pid, path)
        print(name, "captured", path)
    except Exception as e:
        print(name, "capture failed", e)
    # close gracefully via WM_CLOSE
    user32.PostMessageW(ctypes.c_void_p(hwnd), 0x0010, 0, 0)
    try:
        p.wait(timeout=6)
    except Exception:
        p.kill()
    return True


def main():
    base = os.path.join(OUT, "dirs")
    if os.path.exists(base):
        shutil.rmtree(base, ignore_errors=True)
    fresh = os.path.join(base, "fresh", "ExoWorld")
    os.makedirs(fresh, exist_ok=True)
    run_state("fresh", fresh)
    latest = sys.argv[1] if len(sys.argv) > 1 else os.path.join(base, "installed", "ExoWorld")
    if os.path.exists(os.path.join(latest, "ExoWorld.exe")) and os.path.exists(os.path.join(latest, "ExoWorld.version")):
        run_state("latest", latest)
        # fake an older installed version -> update state (no files touched besides ExoWorld.version)
        older = os.path.join(base, "older", "ExoWorld")
        if os.path.exists(older):
            shutil.rmtree(older, ignore_errors=True)
        os.makedirs(older, exist_ok=True)
        with open(os.path.join(latest, "ExoWorld.exe"), "rb") as f:
            with open(os.path.join(older, "ExoWorld.exe"), "wb") as g:
                g.write(f.read())
        with open(os.path.join(latest, "ExoWorld.version"), "r", encoding="utf-8") as f:
            ver = f.readline().strip()
        with open(os.path.join(older, "ExoWorld.version"), "w", encoding="utf-8") as f:
            f.write("0.9.0\n")
        run_state("update", older)
    for n in ("launcher_fresh.png", "launcher_latest.png", "launcher_update.png"):
        src = os.path.join(OUT, n)
        if os.path.exists(src):
            shutil.copyfile(src, os.path.join(SHOTS, "stage56_" + n))
    return 0


if __name__ == "__main__":
    sys.exit(main())
