# -*- coding: utf-8 -*-
"""Stage 5.2 FOG QA helper: focus the game window, rotate the camera with real mouse deltas, capture the 1920x1080 client area.

Usage:
  python Scripts/mist/fog_shot.py capture <pid> <out.png>
  python Scripts/mist/fog_shot.py turn <pid> <dx> <dy>
  python Scripts/mist/fog_shot.py shot_turn <pid> <out.png> <dx> <dy> [wait_s]
  python Scripts/mist/fog_shot.py console <pid> <command...>
"""
import ctypes
import sys
import time
from ctypes import wintypes

from PIL import ImageGrab

sys.path.insert(0, str(__import__("pathlib").Path(__file__).resolve().parent.parent / "Scripts"))
sys.path.insert(0, str(__import__("pathlib").Path(__file__).resolve().parent.parent))
import capture_window as cap  # noqa: E402
import game_input as gi  # noqa: E402

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()


def client_bbox(hwnd):
    rc = wintypes.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(rc))
    pt = wintypes.POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(pt))
    return (pt.x, pt.y, pt.x + rc.right, pt.y + rc.bottom), (rc.right, rc.bottom)


def capture(pid, out, focus=True):
    hwnd = cap.find_window(pid)
    if not hwnd:
        raise SystemExit("window not found")
    if focus:
        try:
            gi.focus_or_die(hwnd)
        except SystemExit as exc:
            print("focus warning:", exc)
        time.sleep(0.35)
    bbox, size = client_bbox(hwnd)
    img = ImageGrab.grab(bbox=bbox)
    img.save(out)
    print("captured", out, img.size, "bbox", bbox)


def main():
    cmd = sys.argv[1]
    pid = int(sys.argv[2])
    hwnd = cap.find_window(pid)
    if not hwnd:
        raise SystemExit("window not found")
    if cmd == "capture":
        capture(pid, sys.argv[3])
    elif cmd == "turn":
        gi.focus_or_die(hwnd)
        gi.move(hwnd, int(sys.argv[3]), int(sys.argv[4]))
    elif cmd == "shot_turn":
        out = sys.argv[3]
        dx, dy = int(sys.argv[4]), int(sys.argv[5])
        wait_s = float(sys.argv[6]) if len(sys.argv) > 6 else 1.2
        gi.focus_or_die(hwnd)
        gi.move(hwnd, dx, dy)
        time.sleep(wait_s)
        capture(pid, out)
    elif cmd == "console":
        gi.console(hwnd, " ".join(sys.argv[3:]))
    else:
        raise SystemExit("unknown command")


if __name__ == "__main__":
    main()
