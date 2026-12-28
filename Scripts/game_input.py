"""Window-aware test input for ExoWorld smoke tests.

Focuses the target window with SetForegroundWindow, verifies it actually became the
foreground window, and only then sends input (so nothing is ever sent to another app).

Usage:
  python game_input.py hold <pid> <key> <milliseconds>
  python game_input.py click <pid> <milliseconds>          # left mouse button hold at current cursor
  python game_input.py move <pid> <dx> <dy>
  python game_input.py capture <pid> <out.png>
"""
import ctypes
import sys
import time
from ctypes import wintypes
from PIL import ImageGrab

import capture_window as cap

user32 = ctypes.windll.user32
user32.SetProcessDPIAware()

VK = {
    "w": 0x57, "a": 0x41, "s": 0x53, "d": 0x44, "space": 0x20,
    "shift": 0x10, "ctrl": 0x11, "esc": 0x1B, "f": 0x46, "q": 0x51,
    "f1": 0x70, "f3": 0x72, "f4": 0x73, "f5": 0x74, "f12": 0x7B,
    "tilde": 0xC0, "enter": 0x0D, "backspace": 0x08,
}


def focus_or_die(hwnd):
    if not user32.IsWindow(hwnd):
        raise SystemExit("target window no longer exists")
    # A single ALT tap is the documented way to let a background process call SetForegroundWindow.
    user32.keybd_event(0x12, 0, 0, 0)
    user32.keybd_event(0x12, 0, 2, 0)
    user32.ShowWindow(hwnd, 9)
    user32.SetForegroundWindow(hwnd)
    time.sleep(0.25)
    fg = user32.GetForegroundWindow()
    if fg != hwnd:
        raise SystemExit(f"refusing to send input: foreground window is {fg}, target is {hwnd}")


def hold(hwnd, key, ms):
    focus_or_die(hwnd)
    vk = VK.get(key.lower(), int(key, 16) if key.lower().startswith("0x") else 0)
    if not vk:
        raise SystemExit("unknown key " + key)
    user32.keybd_event(vk, 0, 0, 0)
    time.sleep(ms / 1000.0)
    user32.keybd_event(vk, 0, 2, 0)


def click(hwnd, ms):
    focus_or_die(hwnd)
    r = wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    # Put the cursor in the middle of the viewport and generate a tiny move first so the
    # captured viewport receives the button events reliably.
    user32.SetCursorPos((r.left + r.right) // 2, (r.top + r.bottom) // 2 - 30)
    time.sleep(0.15)
    user32.mouse_event(0x0001, 1, 0, 0, 0)
    user32.mouse_event(0x0001, -1, 0, 0, 0)
    time.sleep(0.1)
    user32.mouse_event(0x0002, 0, 0, 0, 0)  # LEFTDOWN
    try:
        time.sleep(ms / 1000.0)
    finally:
        user32.mouse_event(0x0004, 0, 0, 0, 0)  # LEFTUP


def move(hwnd, dx, dy):
    focus_or_die(hwnd)
    user32.mouse_event(0x0001, int(dx), int(dy), 0, 0)


def tap_vk(vk, ms=35):
    user32.keybd_event(vk, 0, 0, 0)
    time.sleep(ms / 1000.0)
    user32.keybd_event(vk, 0, 2, 0)


def type_ascii(text):
    for ch in text:
        res = user32.VkKeyScanW(ord(ch))
        vk = res & 0xFF
        shift = (res >> 8) & 1
        if vk == 0xFF:
            continue
        if shift:
            user32.keybd_event(0x10, 0, 0, 0)
        user32.keybd_event(vk, 0, 0, 0)
        time.sleep(0.012)
        user32.keybd_event(vk, 0, 2, 0)
        if shift:
            user32.keybd_event(0x10, 0, 2, 0)
        time.sleep(0.018)


def console(hwnd, command, keep_open=False):
    focus_or_die(hwnd)
    tap_vk(0xC0)  # tilde / grave opens the UE console
    time.sleep(0.35)
    type_ascii(command)
    time.sleep(0.15)
    tap_vk(0x0D)  # Enter
    time.sleep(0.25)
    if not keep_open:
        tap_vk(0x1B)  # Esc closes the console reliably
        time.sleep(0.25)


if __name__ == "__main__":
    cmd = sys.argv[1]
    pid = int(sys.argv[2])
    hwnd = cap.find_window(pid)
    if not hwnd:
        raise SystemExit("window not found for pid %d" % pid)
    if cmd == "hold":
        hold(hwnd, sys.argv[3], float(sys.argv[4]))
    elif cmd == "click":
        click(hwnd, float(sys.argv[3]))
    elif cmd == "move":
        move(hwnd, int(sys.argv[3]), int(sys.argv[4]))
    elif cmd == "capture":
        cap.capture(pid, sys.argv[3])
    elif cmd == "console":
        console(hwnd, " ".join(sys.argv[3:]))
    else:
        raise SystemExit("unknown command")
