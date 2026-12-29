"""Windowed QA driver for Stage 5.1 character visuals (Agent CHAR).

Two pieces work together:
  * a QA-only deferred script runner in C++ (UExoCharacterVisuals, ExoCharacterVisuals.cpp, namespace ExoQA): the game
    is launched with -ExoCharQAFile=<file> and executes the prepared script once the local pawn + assets are ready
    (hotbar selection, item grants, build mode, pinned blocks, preview rotation, QA cvars + `log <tag>` markers).
    This needs NO desktop focus (other agents' UE windows may be open at the same time).
  * this Python driver: prepares the script file (`prepare <mode>`), then after launch waits for the `QA MARK <tag>`
    log lines and saves PrintWindow screenshots (Docs/Screenshots/stage51_*.png). For the third-person body mode it
    also sends timed movement keys (W / Shift / Ctrl / Space) to the game window.

Usage:
  python qa_character_visuals.py prepare hand1 <out.txt>
  python qa_character_visuals.py run hand1 <pid> <log>
  (modes: hand1, hand2, items, body)
"""
import ctypes
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))  # Scripts/
import capture_window as cap  # noqa: E402
import game_input as gi  # noqa: E402

SHOTS = ROOT / "Docs" / "Screenshots"
user32 = ctypes.windll.user32
user32.SetProcessDPIAware()
user32.MapVirtualKeyW.argtypes = [ctypes.c_uint, ctypes.c_uint]
user32.MapVirtualKeyW.restype = ctypes.c_uint

VK_W, VK_SHIFT, VK_CTRL, VK_SPACE = 0x57, 0x10, 0x11, 0x20


def _scan(vk):
    return int(user32.MapVirtualKeyW(vk, 0)) & 0xFF


def kd(vk):
    user32.keybd_event(vk, _scan(vk), 0, 0)


def ku(vk):
    user32.keybd_event(vk, _scan(vk), 2, 0)


def focus(hwnd, timeout=1.5):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if user32.GetForegroundWindow() == hwnd:
            return True
        user32.ShowWindow(hwnd, 5)
        user32.SetForegroundWindow(hwnd)
        time.sleep(0.04)
    try:
        gi.focus_or_die(hwnd)
        return user32.GetForegroundWindow() == hwnd
    except SystemExit:
        return False


def read_log(log):
    try:
        return Path(log).read_text(encoding="utf-8", errors="ignore")
    except Exception:
        return ""


def wait_log(log, needle, old_count=0, timeout=60.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        txt = read_log(log)
        if txt.count(needle) > old_count:
            idx = txt.rfind(needle)
            line_end = txt.find("\n", idx)
            return txt[idx:line_end if line_end > 0 else None].strip()
        time.sleep(0.1)
    return None


def shot(pid, name, retries=6):
    SHOTS.mkdir(parents=True, exist_ok=True)
    out = str(SHOTS / name)
    for _ in range(retries):
        cap.capture(pid, out)
        try:
            from PIL import Image, ImageStat
            if ImageStat.Stat(Image.open(out).convert("L").resize((64, 36))).mean[0] > 6.0:
                return True
        except Exception:
            return True
        time.sleep(0.3)
    print(f"  WARNING: screenshot stayed dark: {name}")
    return False


# ============================================================================ script preparation

HAND1_STEPS = [
    # Stage 5.2: first-person Survival Character right arm/hand + held item.
    # Starting kit: hotbar 0 axe, 1 pickaxe, 2 mallet, 3 berries, 4 mushroom; cells 5..7 empty.
    ("start", "hotbar 0", None),
    ("axe", None, "stage52_hand_axe.png"),
    ("pickaxe", "hotbar 1", "stage52_hand_pickaxe.png"),
    ("mallet", "hotbar 2", "stage52_hand_mallet.png"),
    ("food", "hotbar 3", "stage52_hand_food.png"),
    ("mushroom", "hotbar 4", "stage52_hand_extra_mushroom.png"),
    ("empty", "hotbar 7", "stage52_hand_empty.png"),
    ("drill_given", "give tool_borer:1", None),
    ("drill", "hotbar 5", "stage52_hand_drill.png"),
    ("bp_block", "build stone_wall", "stage52_hand_blueprint_block.png"),
    ("bp_block_rot", "rotate_yaw 1", "stage52_hand_extra_blueprint_rot90.png"),
    ("build_off", "build off", None),
]

HAND2_STEPS = [
    # Stage 5.2 extra: more tools / items / blueprints held in the FP hand (verifies the grip table + fallbacks).
    ("start", "clear 4\nclear 5\nclear 6\nclear 7\ngive tool_widebore:1\ngive tool_tunnel:1\ngive tool_directional:1", None),
    ("widebore", "hotbar 4", "stage52_hand_extra_drill_widebore.png"),
    ("tunnel", "hotbar 5", "stage52_hand_extra_drill_tunnel.png"),
    ("directional", "hotbar 6", "stage52_hand_extra_drill_directional.png"),
    ("item_circuit", "item 7 circuit 1", "stage52_hand_extra_item_circuit.png"),
    ("item_ingot", "item 6 iron_ingot 2", "stage52_hand_extra_item_iron_ingot.png"),
    ("item_log", "item 5 wood_log 3", "stage52_hand_extra_item_wood_log.png"),
    ("item_plank", "item 4 plank 5", "stage52_hand_extra_item_plank.png"),
    ("item_wire", "item 7 wire 3", "stage52_hand_extra_item_wire.png"),
    ("item_motor", "item 6 motor 1", "stage52_hand_extra_item_motor.png"),
    ("item_frame", "item 5 frame 2", "stage52_hand_extra_item_frame.png"),
    ("item_gear", "item 4 gear 1", "stage52_hand_extra_item_gear.png"),
    ("item_stone", "item 7 stone 5", "stage52_hand_extra_item_stone.png"),
    ("item_berries", "item 6 berries 5", "stage52_hand_extra_item_berries.png"),
    ("bp_frame", "build wood_frame", "stage52_hand_extra_blueprint_wood_frame.png"),
    ("bp_container", "build container", "stage52_hand_extra_blueprint_container.png"),
    ("bp_off", "build off", None),
    ("pinned", "pin 4 stone_wall", "stage52_hand_extra_pinned_stone_wall.png"),
    ("pinned_off", "build off", None),
]

BODY_STEPS = [
    "wait 15",
    "remote 1",
    "thirdperson 1",
    "wait 1.5",
    "yaw 165",          # turn the pawn away from the spawn-facing tree into open ground
    "wait 1.2",
    "log body_idle",
    # run (default forward speed 560 cm/s -> MM_Run_Fwd); every state is held ~0.45 s past its marker so the
    # PrintWindow capture is guaranteed to land on the posed frame
    "move 1 0",
    "wait 0.34",
    "log run",
    "wait 0.45",
    "move 0 0",
    "wait 0.9",
    "yaw 180",
    "wait 0.7",
    # sprint (Shift held: 880 cm/s -> MM_Run_Fwd at the sprint play rate), running back over the clear path
    "sprint 1",
    "move 1 0",
    "wait 0.30",
    "log sprint",
    "wait 0.30",
    "move 0 0",
    "sprint 0",
    "wait 0.9",
    "yaw 90",
    "wait 0.6",
    # walk: analog forward input 0.35 -> ~196 cm/s (< 350 threshold) -> MM_Walk_InPlace at rate ~1.3
    "move 0.35 0",
    "wait 0.70",
    "log walk",
    "wait 0.45",
    "move 0 0",
    "wait 0.6",
    # crouch idle (hold Ctrl) + crouch walk: no crouch clip in the pack -> procedural crouch + MM_Idle / MM_Walk_InPlace
    "crouch 1",
    "wait 1.0",
    "log crouch_idle",
    "wait 0.45",
    "move 0.7 0",
    "wait 0.70",
    "log crouch_walk",
    "wait 0.45",
    "move 0 0",
    "wait 0.3",
    "crouch 0",
    "wait 1.2",
    # jump: MM_Jump (rising) -> MM_Fall_Loop (falling) -> MM_Land -> MM_Idle
    "jump",
    "wait 0.22",
    "log jump_rise",
    "wait 0.30",
    "log jump_fall",
    "wait 1.3",
    "log land_done",
]

BODY_SHOTS = [
    ("body_idle", "stage52_character_idle.png"),
    ("walk", "stage52_character_walk.png"),
    ("run", "stage52_character_run.png"),
    ("sprint", "stage52_character_sprint.png"),
    ("crouch_idle", "stage52_character_crouch_idle.png"),
    ("crouch_walk", "stage52_character_crouch_walk.png"),
    ("jump_rise", "stage52_character_jump_rise.png"),
    ("jump_fall", "stage52_character_jump_fall.png"),
]


def prepare(mode, out_path):
    lines = []
    if mode == "hand1":
        lines.append("wait 16")
        for tag, cmd, _ in HAND1_STEPS:
            if cmd:
                lines.append(cmd)
            if tag != "start":
                lines.append("log " + tag)
                lines.append("wait 2.4")  # keep the state static while the external driver takes its screenshot
        lines.append("wait 1")
    elif mode == "hand2":
        lines.append("wait 16")
        for tag, cmd, _ in HAND2_STEPS:
            if cmd:
                lines.append(cmd)
            lines.append("log " + tag)
            lines.append("wait 2.4")
    elif mode == "body":
        lines.extend(BODY_STEPS)
    else:
        raise SystemExit("unknown prepare mode " + mode)
    Path(out_path).write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"prepared {mode}: {len(lines)} lines -> {out_path}")


# ============================================================================ runners

def run_marker_steps(pid, log, steps):
    hwnd = cap.find_window(pid)
    if not hwnd:
        raise SystemExit(f"window not found for pid {pid}")
    for tag, _cmd, png in steps:
        if tag == "start":
            continue
        marker = f"[ExoChar] QA MARK {tag} "
        # every tag is unique in the QA script and logged exactly once, so wait for its first occurrence
        line = wait_log(log, marker, 0, 75.0)
        if line is None:
            print(f"  TIMEOUT waiting for marker {tag} (continuing)", flush=True)
            shot(pid, f"_char_timeout_{tag}.png")
            continue
        print(f"  {tag}: {line.split('QA MARK ', 1)[-1]}", flush=True)
        if png:
            # The QA script keeps the state static for 2.4 s after its marker; PrintWindow can present a frame that
            # lags up to ~1 s behind under heavy background load, so settle for 1.0 s before capturing.
            time.sleep(1.0)
            shot(pid, png)
        time.sleep(0.15)


def run_body(pid, log):
    """The whole body scenario runs inside the game (ExoQA steps: move/sprint/crouch/jump + log markers); this driver
    only waits for each `QA MARK <tag>` line and saves a PrintWindow screenshot of the frozen moment."""
    hwnd = cap.find_window(pid)
    if not hwnd:
        raise SystemExit(f"window not found for pid {pid}")
    print("  waiting for body QA script...", flush=True)
    last_mark = 0

    def clip_lines_since(pos):
        txt = read_log(log)
        return [l.split("remote body clip -> ", 1)[-1] for l in txt[pos:].splitlines() if "remote body clip -> " in l]

    for tag, png in BODY_SHOTS:
        marker = f"[ExoChar] QA MARK {tag} "
        line = wait_log(log, marker, 0, 110.0)
        if line is None:
            print(f"  TIMEOUT waiting for marker {tag}", flush=True)
            shot(pid, f"_char_timeout_{tag}.png")
            continue
        txt = read_log(log)
        idx = txt.rfind(marker)
        clips = clip_lines_since(last_mark) if idx > last_mark else []
        last_mark = idx + len(marker)
        print(f"  {tag}: {line.split('QA MARK ', 1)[-1]}", flush=True)
        if clips:
            print(f"    clips since last shot: {clips}", flush=True)
        shot(pid, png)
    # let the script finish (land_done marker) and dump the remaining clip transitions
    tail = wait_log(log, "[ExoChar] QA MARK land_done ", 0, 30.0)
    print("  land_done clips:", clip_lines_since(last_mark), flush=True)
    if tail:
        shot(pid, "_stage52_character_land_done.png")


def main():
    if len(sys.argv) < 4:
        raise SystemExit(__doc__)
    mode = sys.argv[1]
    if mode == "prepare":
        prepare(sys.argv[2], sys.argv[3])
        return
    pid = int(sys.argv[3]) if mode == "run" else int(sys.argv[2])
    if mode == "run":
        sub = sys.argv[2]
        log = sys.argv[4]
        if sub == "hand1":
            run_marker_steps(pid, log, HAND1_STEPS)
        elif sub == "hand2":
            run_marker_steps(pid, log, HAND2_STEPS)
        elif sub == "body":
            run_body(pid, log)
        else:
            raise SystemExit("unknown run mode " + sub)
        print("QA done:", sub)
    else:
        raise SystemExit("unknown mode " + mode)


if __name__ == "__main__":
    main()
