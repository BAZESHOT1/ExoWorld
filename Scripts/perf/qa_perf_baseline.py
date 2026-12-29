"""Baseline performance capture: launches the standalone Editor -game (1920x1080 windowed, chosen Quality preset, fresh
SaveSlot QAPerf), waits for the world, runs console diagnostics (ExoQuality.Report, ProfileGPU, ExoFarInfo, ExoVehInfo...)
with clipboard paste, turns the camera around with mouse input, and collects the ExoPerf frame-time log lines
(avg / 1% low / p95 / p99 / max / GT / RT / RHIT). Does not touch other ExoWorld processes.

Usage: python Scripts/perf/qa_perf_baseline.py [Quality=Medium] [Tag=base] [Seconds=40]
Outputs: Saved/Logs/qa_perf_<Tag>.log, Saved/QA/perf/<Tag>_summary.txt + screenshots
"""
import ctypes
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import capture_window as cap

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
UE = os.environ.get("EXO_UE_ROOT", r"D:\Epic Games\UE_5.9")
EDITOR = os.path.join(UE, "Engine", "Binaries", "Win64", "UnrealEditor.exe")
PROJECT = os.path.join(ROOT, "ExoWorld.uproject")
QUALITY = sys.argv[1] if len(sys.argv) > 1 else "Medium"
TAG = sys.argv[2] if len(sys.argv) > 2 else "base"
SECONDS = int(sys.argv[3]) if len(sys.argv) > 3 else 40
OUT = os.path.join(ROOT, "Saved", "QA", "perf")
os.makedirs(OUT, exist_ok=True)
LOG = os.path.join(ROOT, "Saved", "Logs", "qa_perf_%s.log" % TAG)
if os.path.exists(LOG):
    os.remove(LOG)
URL = "/Game/Maps/ExoWorld?SaveSlot=QAPerf%s&ResetSave=1&SkipMenu=1&Quality=%s" % (TAG, QUALITY)
ARGS = [EDITOR, PROJECT, URL, "-game", "-windowed", "-ResX=1920", "-ResY=1080", "-WinX=20", "-WinY=20", "-nosplash",
        "-abslog=" + LOG, "-ExoPerfLog"]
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


def log_text():
    try:
        with open(LOG, "r", encoding="utf-8", errors="ignore") as f:
            return f.read()
    except Exception:
        return ""


def wait_log(rx, timeout):
    r = re.compile(rx)
    t0 = time.time()
    while time.time() - t0 < timeout:
        if r.search(log_text()):
            return True
        time.sleep(0.25)
    return False


def ensure_focus(hwnd, timeout=15.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if user32.GetForegroundWindow() == hwnd:
            return True
        user32.keybd_event(0x12, 0, 0, 0)
        user32.keybd_event(0x12, 0, 2, 0)
        user32.ShowWindow(hwnd, 9)
        user32.SetForegroundWindow(hwnd)
        time.sleep(0.25)
    return False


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


def ctrl_key(vk, ms=50):
    user32.keybd_event(0x11, 0, 0, 0)
    time.sleep(0.08)
    tap_vk(vk, ms)
    user32.keybd_event(0x11, 0, 2, 0)
    time.sleep(0.1)


def console(hwnd, cmd):
    if not ensure_focus(hwnd):
        print("focus failed for console:", cmd, flush=True)
        return
    set_clipboard(cmd)
    time.sleep(0.08)
    tap_vk(0xC0, 45)
    time.sleep(0.45)
    ctrl_key(0x56, 45)
    time.sleep(0.25)
    tap_vk(0x0D, 45)
    time.sleep(0.4)
    tap_vk(0x1B, 45)
    time.sleep(0.3)
    print("console:", cmd, flush=True)


def main():
    print("launching", QUALITY, TAG, flush=True)
    proc = subprocess.Popen(ARGS, cwd=ROOT)
    hwnd = 0
    t0 = time.time()
    while time.time() - t0 < 60 and not hwnd:
        hwnd = cap.find_window(proc.pid)
        time.sleep(0.4)
    print("pid=%d hwnd=%s" % (proc.pid, hwnd), flush=True)
    ok = wait_log(r"ExoTime: authority clock started", 160)
    print("clock started:", ok, flush=True)
    if not ok:
        proc.kill()
        return 1
    time.sleep(10.0)  # world streaming settle
    ensure_focus(hwnd)
    console(hwnd, "ExoQuality.Report")
    time.sleep(1.5)
    console(hwnd, "ExoFarInfo")
    time.sleep(1.5)
    console(hwnd, "ExoGraphicsReport")
    time.sleep(1.5)
    mark = len(log_text())
    try:
        cap.capture(proc.pid, os.path.join(OUT, "%s_view0.png" % TAG))
    except Exception as e:
        print("capture fail", e, flush=True)
    # steady view sample
    time.sleep(max(6, SECONDS // 4))
    console(hwnd, "ProfileGPU")
    time.sleep(3.0)
    # turn around with the mouse: 16 x 220 px relative moves (covers ~360 deg at 0.07 deg/px sensitivity * 16 * 220)
    ensure_focus(hwnd)
    r = ctypes.wintypes.RECT() if hasattr(ctypes, "wintypes") else None
    import ctypes.wintypes as wt
    rc = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rc))
    cx = (rc.left + rc.right) // 2
    cy = (rc.top + rc.bottom) // 2
    user32.SetCursorPos(cx, cy)
    time.sleep(0.3)
    # click once to capture the mouse
    user32.mouse_event(0x0002, 0, 0, 0, 0)
    time.sleep(0.06)
    user32.mouse_event(0x0004, 0, 0, 0, 0)
    time.sleep(0.4)
    steps = 16
    per = max(4, (SECONDS - (SECONDS // 4) - 6) // steps)
    for i in range(steps):
        for _ in range(5):
            user32.mouse_event(0x0001, 180, 0, 0, 0)  # relative move right
            time.sleep(0.02)
        time.sleep(per)
        if i in (3, 7, 11):
            try:
                cap.capture(proc.pid, os.path.join(OUT, "%s_view%d.png" % (TAG, i + 1)))
            except Exception:
                pass
    console(hwnd, "ProfileGPU")
    time.sleep(3.0)
    try:
        cap.capture(proc.pid, os.path.join(OUT, "%s_view_end.png" % TAG))
    except Exception:
        pass
    txt = log_text()
    perf = [ln for ln in txt.splitlines() if "ExoPerf: t=" in ln]
    prof = [ln for ln in txt.splitlines() if ("GPU" in ln and ("ProfileGPU" in ln or "Profile" in ln or "Frame" in ln)) or "ProfileGPU" in ln]
    summary = []
    summary.append("=== %s run: quality=%s log=%s ===" % (TAG, QUALITY, LOG))
    summary.append("--- ExoQuality.Report / ExoGraphicsReport / ExoFarInfo lines:")
    for ln in txt.splitlines():
        if any(k in ln for k in ("ExoQuality.Report", "ExoGraphicsReport", "ExoFarTerrain: tiles=", "ExoFarInfo", "ExoVehInfo")):
            summary.append(ln.split("LogExo")[-1][:300] if "LogExo" in ln else ln[:300])
    summary.append("--- ExoPerf lines (%d):" % len(perf))
    for ln in perf:
        i = ln.find("ExoPerf: t=")
        summary.append(ln[i:] if i >= 0 else ln)
    summary.append("--- ProfileGPU related lines:")
    for ln in txt.splitlines():
        if "ProfileGPU" in ln or "LogRHI: Profile" in ln or "GPU Profiling" in ln or "Frame time" in ln or "GPU Time" in ln:
            summary.append(ln[:260])
    out_txt = os.path.join(OUT, "%s_summary.txt" % TAG)
    with open(out_txt, "w", encoding="utf-8") as f:
        f.write("\n".join(summary) + "\n")
    print("\n".join(summary[-12:]), flush=True)
    print("summary ->", out_txt, flush=True)
    try:
        proc.terminate()
        proc.wait(timeout=10)
    except Exception:
        proc.kill()
    return 0


if __name__ == "__main__":
    sys.exit(main())
