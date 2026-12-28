"""Tiny Windows helper used for automated smoke tests: focus a process window, capture it, send input.

Usage:
  python win_control.py capture <pid> <out.png> [full]
  python win_control.py click <pid> <x_frac> <y_frac> <hold_seconds>
  python win_control.py key <pid> <vk_hex> <hold_ms>
  python win_control.py move <pid> <dx> <dy>
"""
import ctypes
import sys
import time
from ctypes import wintypes
from PIL import ImageGrab

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()

VK = {
    "w": 0x57, "a": 0x41, "s": 0x53, "d": 0x44,
    "space": 0x20, "shift": 0x10, "ctrl": 0x11, "esc": 0x1B,
    "f": 0x46, "q": 0x51, "f1": 0x70, "f3": 0x72, "f4": 0x73, "f5": 0x74, "f12": 0x7B,
}


def find_window(pid):
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wintypes.HWND, wintypes.LPARAM)
    def cb(hwnd, lparam):
        p = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(hwnd):
            buf = ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(hwnd, buf, 256)
            if buf.value:
                found.append(hwnd)
        return True

    user32.EnumWindows(cb, 0)
    return found[0] if found else None


def focus(hwnd):
    user32.ShowWindow(hwnd, 9)  # SW_RESTORE
    user32.keybd_event(0x12, 0, 0, 0)  # ALT down unlocks SetForegroundWindow
    user32.SetForegroundWindow(hwnd)
    user32.keybd_event(0x12, 0, 2, 0)
    time.sleep(0.4)


def rect(hwnd):
    r = wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    return (r.left, r.top, r.right, r.bottom)


def capture(hwnd, out, full=False):
    focus(hwnd)
    time.sleep(0.2)
    r = rect(hwnd)
    if full:
        im = ImageGrab.grab()
    else:
        im = ImageGrab.grab(bbox=r)
    im.save(out)
    print("saved", out, im.size, "rect", r)


def click(hwnd, xf, yf, hold):
    focus(hwnd)
    r = rect(hwnd)
    x = int(r[0] + (r[2] - r[0]) * xf)
    y = int(r[1] + (r[3] - r[1]) * yf)
    user32.SetCursorPos(x, y)
    time.sleep(0.15)
    user32.mouse_event(0x0002, 0, 0, 0, 0)
    time.sleep(hold)
    user32.mouse_event(0x0004, 0, 0, 0, 0)


def key(hwnd, vk, hold_ms):
    focus(hwnd)
    code = VK.get(vk.lower(), int(vk, 16) if vk.lower().startswith("0x") else 0)
    user32.keybd_event(code, 0, 0, 0)
    time.sleep(hold_ms / 1000.0)
    user32.keybd_event(code, 0, 2, 0)


def move(hwnd, dx, dy):
    focus(hwnd)
    user32.mouse_event(0x0001, int(dx), int(dy), 0, 0)


if __name__ == "__main__":
    cmd = sys.argv[1]
    pid = int(sys.argv[2])
    hwnd = find_window(pid)
    if not hwnd:
        print("window not found for pid", pid)
        sys.exit(1)
    if cmd == "capture":
        capture(hwnd, sys.argv[3], len(sys.argv) > 4 and sys.argv[4] == "full")
    elif cmd == "click":
        click(hwnd, float(sys.argv[3]), float(sys.argv[4]), float(sys.argv[5]))
    elif cmd == "key":
        key(hwnd, sys.argv[3], float(sys.argv[4]))
    elif cmd == "move":
        move(hwnd, int(sys.argv[3]), int(sys.argv[4]))
