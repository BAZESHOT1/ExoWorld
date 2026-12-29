"""QA: real Ctrl + mouse wheel changes the build projection distance (HandleUIHotbarPrev/Next -> AdjustProjectionDistance)."""
import ctypes
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game_input as gi
import capture_window as cap

user32 = ctypes.windll.user32
pid = int(sys.argv[1])
log = sys.argv[2]
hwnd = cap.find_window(pid)
if not hwnd:
    raise SystemExit("window not found")


def log_text():
    try:
        with open(log, "r", encoding="utf-8", errors="ignore") as f:
            return f.read()
    except Exception:
        return ""


t0 = time.time()
while time.time() - t0 < 70 and "build mode on, selected 'wood_block'" not in log_text():
    time.sleep(0.3)
print("build mode seen:", "build mode on, selected 'wood_block'" in log_text())
time.sleep(1.5)

gi.focus_or_die(hwnd)
r = gi.wintypes.RECT()
user32.GetWindowRect(hwnd, ctypes.byref(r))
user32.SetCursorPos((r.left + r.right) // 2, (r.top + r.bottom) // 2 - 30)
time.sleep(0.2)
user32.keybd_event(0x11, 0, 0, 0)  # Ctrl down
time.sleep(0.2)
for _ in range(2):
    user32.mouse_event(0x0800, 0, 0, 120, 0)  # wheel up = farther (+50 cm per notch)
    time.sleep(0.35)
for _ in range(3):
    user32.mouse_event(0x0800, 0, 0, -120, 0)  # wheel down = closer
    time.sleep(0.35)
user32.keybd_event(0x11, 0, 2, 0)  # Ctrl up
time.sleep(0.5)
try:
    cap.capture(pid, sys.argv[3])
except Exception as e:
    print("capture failed", e)
txt = log_text()
dists = [ln for ln in txt.splitlines() if "Con: projection distance" in ln]
print("projection distance log lines:", len(dists))
for ln in dists[-6:]:
    print("  ", ln.split("LogExoWorld: ")[-1])
