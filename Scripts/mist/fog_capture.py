# -*- coding: utf-8 -*-
"""Capture the exact client area of the game window via Win32 PrintWindow (works even when the window is partly
behind the taskbar / other windows). Prints the output size; no input side effects.

Usage: python Scripts/mist/fog_capture.py <pid> <out.png>
"""
import ctypes
import sys
from ctypes import wintypes
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import capture_window as cap  # noqa: E402

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()


def grab_client(pid: int, out: str) -> None:
    hwnd = cap.find_window(pid)
    if not hwnd:
        raise SystemExit("window not found")
    tmp = out + ".tmp.png"
    cap.capture(pid, tmp)
    im = Image.open(tmp)
    wr = wintypes.RECT()
    cr = wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(wr))
    user32.GetClientRect(hwnd, ctypes.byref(cr))
    pt = wintypes.POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(pt))
    ox = pt.x - wr.left
    oy = pt.y - wr.top
    cw, ch = cr.right - cr.left, cr.bottom - cr.top
    crop = im.crop((ox, oy, ox + cw, oy + ch))
    crop.save(out)
    Path(tmp).unlink(missing_ok=True)
    print("client_capture", out, crop.size, "offset", (ox, oy))


if __name__ == "__main__":
    grab_client(int(sys.argv[1]), sys.argv[2])
