"""Stage 5.2 final windowed QA: mallet-only building, hold-LMB continuous build, hold-RMB continuous dismantle.

Drives a running `-game` window (pid passed as argv[1]) through focus-verified synthetic input:
  1. select mallet (key 3), `ExoConBuild wood_wall`, click LMB to place the frame, RMB (tap) to leave build mode;
  2. hold LMB 2.6 s -> continuous mallet hits must finish the block (25/50/75/100);
  3. hold RMB 0.8 s -> dismantle + material refund;
  4. place another frame; select pickaxe (key 2); hold LMB 1.5 s -> must NOT upgrade; select mallet (key 3);
     hold LMB 2.6 s -> completes; hold RMB 1.0 s -> dismantles.
Screenshots + a text report are written next to the log (argv[2] = output dir).
"""
import os
import sys
import time
import ctypes

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game_input as gi
import capture_window as cap

user32 = ctypes.windll.user32
OUT = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.environ.get("TEMP", "."), "qa52final")
os.makedirs(OUT, exist_ok=True)

pid = int(sys.argv[1])
hwnd = cap.find_window(pid)
if not hwnd:
    raise SystemExit("window not found for pid %d" % pid)

LOG = []


def say(s):
    line = "[%s] %s" % (time.strftime("%H:%M:%S"), s)
    LOG.append(line)
    print(line, flush=True)


def tap_key(vk):
    gi.focus_or_die(hwnd)
    gi.tap_vk(vk, 45)
    time.sleep(0.15)


def right_click(ms=60):
    gi.focus_or_die(hwnd)
    r = gi.wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    user32.SetCursorPos((r.left + r.right) // 2, (r.top + r.bottom) // 2 - 30)
    time.sleep(0.1)
    user32.mouse_event(0x0008, 0, 0, 0, 0)  # RIGHTDOWN
    try:
        time.sleep(ms / 1000.0)
    finally:
        user32.mouse_event(0x0010, 0, 0, 0, 0)  # RIGHTUP
    time.sleep(0.2)


def hold_left(ms):
    gi.click(hwnd, ms)
    time.sleep(0.3)


def hold_right(ms):
    right_click(ms)
    time.sleep(0.3)


kernel32 = ctypes.windll.kernel32
kernel32.GlobalAlloc.restype = ctypes.c_void_p
kernel32.GlobalAlloc.argtypes = [ctypes.c_uint, ctypes.c_size_t]
kernel32.GlobalLock.restype = ctypes.c_void_p
kernel32.GlobalLock.argtypes = [ctypes.c_void_p]
kernel32.GlobalUnlock.argtypes = [ctypes.c_void_p]
user32.OpenClipboard.argtypes = [ctypes.c_void_p]
user32.SetClipboardData.restype = ctypes.c_void_p
user32.SetClipboardData.argtypes = [ctypes.c_uint, ctypes.c_void_p]


def set_clipboard(text):
    data = ctypes.create_unicode_buffer(text)
    size = ctypes.sizeof(data)
    h = kernel32.GlobalAlloc(0x0002, size)
    ptr = kernel32.GlobalLock(h)
    ctypes.memmove(ptr, data, size)
    kernel32.GlobalUnlock(h)
    for _ in range(20):
        if user32.OpenClipboard(None):
            break
        time.sleep(0.05)
    user32.EmptyClipboard()
    user32.SetClipboardData(13, h)
    user32.CloseClipboard()


def console(cmd):
    # Clipboard paste: robust regardless of the active keyboard layout.
    set_clipboard(cmd)
    gi.focus_or_die(hwnd)
    gi.tap_vk(0xC0)  # tilde opens the UE console
    time.sleep(0.45)
    user32.keybd_event(0x11, 0, 0, 0)          # Ctrl down
    gi.tap_vk(0x56, 50)                        # V (paste)
    user32.keybd_event(0x11, 0, 2, 0)          # Ctrl up
    time.sleep(0.25)
    gi.tap_vk(0x0D)  # Enter
    time.sleep(0.35)
    gi.tap_vk(0x1B)  # Esc closes the console
    time.sleep(0.35)


def shot(name):
    p = os.path.join(OUT, name)
    try:
        cap.capture(pid, p)
        say("captured " + p)
    except Exception as e:
        say("capture failed %s: %s" % (name, e))


say("preparing (focus + 2 s settle)")
gi.focus_or_die(hwnd)
time.sleep(2.0)

# ---- 1) place a wood_wall frame through build mode
tap_key(0x33)  # key 3 = mallet
time.sleep(0.3)
console("ExoConBuild wood_wall")
time.sleep(1.2)
hold_left(120)          # LMB places the ghost block
time.sleep(1.2)
shot("01_after_place.png")
right_click(70)         # tap RMB = exit build mode (latched, must not dismantle)
time.sleep(0.8)
shot("02_after_exit_build.png")

# ---- 2) hold LMB 2.6 s with mallet -> continuous hits should finish the block
say("holding LMB 2.6 s (mallet, continuous build)")
hold_left(2600)
time.sleep(0.6)
shot("03_after_hold_lmb_build.png")

# ---- 3) hold RMB 0.8 s -> dismantle
say("holding RMB 0.8 s (mallet, dismantle)")
hold_right(800)
time.sleep(0.8)
shot("04_after_hold_rmb_dismantle.png")

# ---- 4) second frame: pickaxe must NOT upgrade; mallet must
tap_key(0x32)  # key 2 = pickaxe
time.sleep(0.3)
console("ExoConBuild wood_wall")
time.sleep(1.2)
hold_left(120)
time.sleep(1.2)
right_click(70)         # exit build mode
time.sleep(0.8)
tap_key(0x32)           # ensure pickaxe selected
time.sleep(0.3)
say("holding LMB 1.6 s with PICKAXE (must not upgrade)")
hold_left(1600)
time.sleep(0.6)
shot("05_pickaxe_hold_no_build.png")
tap_key(0x33)           # mallet
time.sleep(0.4)
say("holding LMB 2.6 s with MALLET (must complete)")
hold_left(2600)
time.sleep(0.6)
shot("06_mallet_hold_second_block.png")
say("holding RMB 1.0 s with MALLET (must dismantle)")
hold_right(1000)
time.sleep(0.8)
shot("07_after_second_dismantle.png")

with open(os.path.join(OUT, "qa_report.txt"), "w", encoding="utf-8") as f:
    f.write("\n".join(LOG) + "\n")
say("done")
