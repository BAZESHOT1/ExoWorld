"""Deterministic performance A/B run for ExoWorld (windowed Editor -game, 1920x1080, fresh SaveSlot QAPerf<tag>).

Usage:
  python Scripts/perf/qa_perf_ab.py <Tag> [Quality=Medium] [cmds separated by ;;] [seconds=20]

- `cmds` are passed through the engine `-ExecCmds=` switch (applied right after engine init, no keyboard input needed).
  Good for renderer cvars the preset does NOT own (cloud shadow/AO, Lumen probe budgets, VSM page budgets...).
- Stored [ExoWorld.Settings] keys can be overridden with the env var EXO_SET (e.g. "ShadowQuality=2;AntiAliasing=2;ViewDistance=0.6"):
  Saved/Config/WindowsEditor/GameUserSettings.ini is backed up, patched for the run and restored afterwards.
  Use this for settings that UExoUISubsystem::ApplyGraphicsSettings re-applies on every launch.
- Refuses to run while a packaged ExoWorld.exe is running (it would share the GPU and disturb the player); override with EXO_PERF_FORCE=1.
- Writes Saved/Logs/qa_perf_<Tag>.log and Saved/QA/perf/<Tag>_ab.txt (ExoGraphicsReport + ExoPerf windows + mean).
- At the end sends `ProfileGPU` once via the dev console (clipboard paste) for the pass breakdown - this slows the game, so it
  happens only after the measurement window and the process is terminated right after.
"""
import configparser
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
TAG = sys.argv[1] if len(sys.argv) > 1 else "base"
QUALITY = sys.argv[2] if len(sys.argv) > 2 else "Medium"
CMDS = [c.strip() for c in (sys.argv[3] if len(sys.argv) > 3 else "").split(";;") if c.strip()]
SECONDS = int(sys.argv[4]) if len(sys.argv) > 4 else 20
SET_OVERRIDES = [kv.split("=", 1) for kv in (os.environ.get("EXO_SET", "") or "").split(";") if "=" in kv]
OUT = os.path.join(ROOT, "Saved", "QA", "perf")
os.makedirs(OUT, exist_ok=True)
LOG = os.path.join(ROOT, "Saved", "Logs", "qa_perf_%s.log" % TAG)
GUS = os.path.join(ROOT, "Saved", "Config", "WindowsEditor", "GameUserSettings.ini")
URL = "/Game/Maps/ExoWorld?SaveSlot=QAPerf%s&ResetSave=1&SkipMenu=1&Quality=%s" % (TAG, QUALITY)
ARGS = [EDITOR, PROJECT, URL, "-game", "-windowed", "-ResX=1920", "-ResY=1080", "-WinX=20", "-WinY=20", "-nosplash",
        "-abslog=" + LOG, "-ExoPerfLog"]
if CMDS:
    ARGS.append("-ExecCmds=" + ",".join(CMDS))

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
kernel32 = ctypes.windll.kernel32
kernel32.GlobalAlloc.restype = ctypes.c_void_p
kernel32.GlobalAlloc.argtypes = [ctypes.c_uint, ctypes.c_size_t]
kernel32.GlobalLock.restype = ctypes.c_void_p
kernel32.GlobalLock.argtypes = [ctypes.c_void_p]
kernel32.GlobalUnlock.argtypes = [ctypes.c_void_p]
user32.OpenClipboard.argtypes = [ctypes.c_void_p]
user32.GetClipboardData.restype = ctypes.c_void_p
user32.GetClipboardData.argtypes = [ctypes.c_uint]
user32.SetClipboardData.restype = ctypes.c_void_p
user32.SetClipboardData.argtypes = [ctypes.c_uint, ctypes.c_void_p]
kernel32.GlobalSize.restype = ctypes.c_size_t
kernel32.GlobalSize.argtypes = [ctypes.c_void_p]

PERF_RX = re.compile(
    r"ExoPerf: t=([\d.]+)s \[(\w+)\] frames=(\d+) avg=([\d.]+) ms \(([\d.]+) fps\) 1%low=([\d.]+) fps \(p99 ([\d.]+) ms\) "
    r"p95=([\d.]+) p99\.9=([\d.]+) max=([\d.]+) ms \| spikes>16\.7=(\d+) >25=(\d+) >33=(\d+) \| GT=([\d.]+) RT=([\d.]+) RHIT=([\d.]+)")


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


def packaged_game_running():
    try:
        out = subprocess.check_output(["tasklist", "/FI", "IMAGENAME eq ExoWorld.exe", "/NH"], text=True, errors="ignore")
        return "ExoWorld.exe" in out
    except Exception:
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


def clipboard_text():
    if not user32.OpenClipboard(None):
        return None
    try:
        h = user32.GetClipboardData(13)
        if not h:
            return ""
        size = kernel32.GlobalSize(h)
        ptr = kernel32.GlobalLock(h)
        if not ptr:
            return ""
        try:
            return ctypes.wstring_at(ptr, max(1, size // 2)).split("\x00")[0]
        finally:
            kernel32.GlobalUnlock(h)
    finally:
        user32.CloseClipboard()


def set_clipboard(text):
    data = ctypes.create_unicode_buffer(text)
    size = ctypes.sizeof(data)
    for _ in range(20):
        if clipboard_text() == text:
            return True
        h = kernel32.GlobalAlloc(0x0002, size)
        ptr = kernel32.GlobalLock(h)
        ctypes.memmove(ptr, data, size)
        kernel32.GlobalUnlock(h)
        opened = False
        for _ in range(40):
            if user32.OpenClipboard(None):
                opened = True
                break
            time.sleep(0.05)
        if not opened:
            continue
        user32.EmptyClipboard()
        user32.SetClipboardData(13, h)
        user32.CloseClipboard()
        time.sleep(0.15)
    return clipboard_text() == text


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


def console(hwnd, cmd, ok_fn=None):
    for attempt in range(4):
        if not ensure_focus(hwnd):
            print("focus failed:", cmd, flush=True)
            return False
        if not set_clipboard(cmd):
            print("clipboard failed:", cmd, flush=True)
            continue
        time.sleep(0.2)
        tap_vk(0xC0, 45)
        time.sleep(0.6)
        ctrl_key(0x56, 45)
        time.sleep(0.35)
        tap_vk(0x0D, 45)
        time.sleep(0.5)
        ok = ok_fn is None or ok_fn(log_text())
        tap_vk(0x1B, 45)
        time.sleep(0.3)
        if ok:
            return True
        time.sleep(0.4)
    return False


def patch_settings(overrides, backup_path):
    if not overrides:
        return
    if os.path.exists(GUS):
        shutil.copy2(GUS, backup_path)
    cfg = configparser.RawConfigParser(strict=False)
    cfg.optionxform = str
    if os.path.exists(GUS):
        try:
            cfg.read(GUS, encoding="utf-8")
        except Exception:
            pass
    if not cfg.has_section("ExoWorld.Settings"):
        cfg.add_section("ExoWorld.Settings")
    for k, v in overrides:
        cfg.set("ExoWorld.Settings", k.strip(), v.strip())
    with open(GUS, "w", encoding="utf-8") as f:
        cfg.write(f)


def restore_settings(backup_path):
    if os.path.exists(backup_path):
        try:
            shutil.copy2(backup_path, GUS)
            os.remove(backup_path)
        except Exception as e:
            print("restore settings failed:", e, flush=True)


def main():
    if packaged_game_running() and os.environ.get("EXO_PERF_FORCE", "") != "1":
        print("ABORT: packaged ExoWorld.exe is running (shares the GPU / would disturb the player). Retry later.", flush=True)
        return 2
    if os.path.exists(LOG):
        os.remove(LOG)
    backup = LOG + ".gus.bak"
    patch_settings(SET_OVERRIDES, backup)
    t0 = time.time()
    proc = None
    try:
        proc = subprocess.Popen(ARGS, cwd=ROOT)
        hwnd = 0
        while time.time() - t0 < 60 and not hwnd:
            hwnd = cap.find_window(proc.pid)
            time.sleep(0.4)
        if not wait_log(r"ExoTime: authority clock started", 160):
            print("FAILED world start", flush=True)
            return 1
        time.sleep(12.0)  # world streaming settle
        mark = len(log_text())
        # No dev-console commands during the measurement: opening the console pauses single-player and stalls ExoPerf.
        # (The graphics report is logged at startup already; ProfileGPU is optional and only runs after the window.)
        time.sleep(SECONDS)
        txt = log_text()
        seg = txt[mark:]
        perf = []
        for m in PERF_RX.finditer(seg):
            g = m.groups()
            perf.append({"t": float(g[0]), "frames": int(g[2]), "avg": float(g[3]), "fps": float(g[4]), "low1": float(g[5]),
                         "p99": float(g[6]), "p95": float(g[7]), "max": float(g[9]), "gt": float(g[13]), "rt": float(g[14]),
                         "rhit": float(g[15])})
        summary = []
        summary.append("=== AB %s | quality=%s | cmds=%s | EXO_SET=%s | seconds=%d ===" % (
            TAG, QUALITY, " ; ".join(CMDS) if CMDS else "(none)",
            ";".join("%s=%s" % (k, v) for k, v in SET_OVERRIDES) if SET_OVERRIDES else "(none)", SECONDS))
        for ln in txt.splitlines():
            if "ExoGraphicsReport[ExoGraphicsReport]" in ln:
                summary.append(ln[ln.find("LogExo"):][:420] if "LogExo" in ln else ln[:420])
        if perf:
            n = len(perf)
            mean = lambda k: sum(p[k] for p in perf) / n
            summary.append("windows=%d  mean_avg=%.2f ms (%.1f fps)  mean_1%%low=%.1f fps  mean_GT=%.2f  mean_RT=%.2f  mean_RHIT=%.2f  worst_avg=%.2f  worst_p99=%.2f  max=%.2f" % (
                n, mean("avg"), mean("fps"), mean("low1"), mean("gt"), mean("rt"), mean("rhit"), max(p["avg"] for p in perf),
                max(p["p99"] for p in perf), max(p["max"] for p in perf)))
            for p in perf:
                summary.append("  t=%5.1fs avg=%6.2f ms (%5.1f fps) 1%%low=%5.1f p95=%5.2f p99=%5.2f max=%6.2f | GT=%5.2f RT=%5.2f RHIT=%5.2f" % (
                    p["t"], p["avg"], p["fps"], p["low1"], p["p95"], p["p99"], p["max"], p["gt"], p["rt"], p["rhit"]))
        else:
            summary.append("NO ExoPerf windows captured after mark!")
        out_txt = os.path.join(OUT, "%s_ab.txt" % TAG)
        with open(out_txt, "w", encoding="utf-8") as f:
            f.write("\n".join(summary) + "\n")
        for ln in summary:
            print(ln, flush=True)
        # optional final ProfileGPU dump (slows the game down; run is over)
        if os.environ.get("EXO_PROFILEGPU", "") == "1":
            console(hwnd, "ProfileGPU")
            time.sleep(3.5)
        return 0
    finally:
        if proc is not None:
            try:
                proc.terminate()
                proc.wait(timeout=10)
            except Exception:
                proc.kill()
        restore_settings(backup)


if __name__ == "__main__":
    sys.exit(main())
