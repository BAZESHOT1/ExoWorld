"""Launcher UI smoke test: launches Launcher/ExoWorldLauncher.exe in several states against a local manifest server
and captures each window via PrintWindow (does not steal the foreground). Screenshots are saved to
Saved/QA/launcher_test/ (curated copies in Docs/Screenshots/stage58_launcher_*.png) and the launcher's own log is
checked for unexpected exceptions. The launcher runs with an isolated data dir (EXO_LAUNCHER_DATA_DIR) so the real
user config is never touched.

States:
  fresh   - empty install dir, release 0.10.3 -> "Установить игру · v0.10.3"
  latest  - installed dir with ExoWorld.version = 0.10.3 -> "Играть · v0.10.3"
  update  - installed dir with ExoWorld.version = 0.9.0 -> "Обновить до v0.10.3"
  en      - English UI (--lang en), installed 0.9.0
  banner  - manifest advertises launcher v0.10.4 with auto-update disabled -> "Доступно обновление лаунчера v0.10.4"
  offline - manifest 404 -> offline/retry state
Usage: python Scripts/release/test_launcher_ui.py
"""
import ctypes
import functools
import hashlib
import http.server
import json
import os
import shutil
import socketserver
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import capture_window as cap

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
EXE = os.environ.get("EXO_LAUNCHER_EXE") or os.path.join(ROOT, "Launcher", "ExoWorldLauncher.exe")
OUT = os.path.join(ROOT, "Saved", "QA", "launcher_test")
SHOTS = os.path.join(ROOT, "Docs", "Screenshots")
os.makedirs(OUT, exist_ok=True)
os.makedirs(SHOTS, exist_ok=True)
user32 = ctypes.windll.user32
NOTES = ("ExoWorld 0.10.3 — что нового\r\n\r\n"
         "• Улучшенный лаунчер: тёмное стекло, плавные анимации, выбор языка RU/EN\r\n"
         "• Автообновление самого лаунчера при запуске (проверка SHA-256 и перезапуск)\r\n"
         "• Установщик лаунчера с ярлыками на рабочем столе и в меню «Пуск»\r\n"
         "• Стабильная загрузка больших обновлений с докачкой и проверкой целостности\r\n"
         "• Исправления производительности и мелкие улучшения интерфейса игры\r\n")
results = []


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass


def start_server(directory):
    handler = functools.partial(QuietHandler, directory=directory)
    socketserver.ThreadingTCPServer.allow_reuse_address = True
    srv = socketserver.ThreadingTCPServer(("127.0.0.1", 0), handler)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv, "http://127.0.0.1:%d" % srv.server_address[1]


def write_manifest(serve_dir, launcher_version="0.10.3", launcher_sha="", launcher_size=0, notes=NOTES):
    with open(EXE, "rb") as f:
        data = f.read()
    m = {
        "schema": 1, "version": "0.10.3", "tag": "v0.10.3", "exe": "ExoWorld.exe",
        "archive": {"name": "ExoWorld-PC-0.10.3.zip", "size": 3000000000, "sha256": "1" * 64},
        "parts": [{"name": "ExoWorld-PC-0.10.3.zip.001", "size": 1500000000, "sha256": "2" * 64},
                  {"name": "ExoWorld-PC-0.10.3.zip.002", "size": 1500000000, "sha256": "3" * 64}],
        "installBytes": 3200000000,
        "notes": notes, "releaseNotes": notes,
        "launcherVersion": launcher_version,
        "launcherSha256": launcher_sha or hashlib.sha256(data).hexdigest(),
        "launcherSize": launcher_size or len(data),
    }
    with open(os.path.join(serve_dir, "latest.json"), "w", encoding="utf-8") as f:
        json.dump(m, f, ensure_ascii=False, indent=2)


def make_installed(dir_path, version):
    os.makedirs(dir_path, exist_ok=True)
    with open(os.path.join(dir_path, "ExoWorld.exe"), "wb") as f:
        f.write(b"MZ-fake-game-binary")
    with open(os.path.join(dir_path, "ExoWorld.version"), "w", encoding="utf-8") as f:
        f.write(version + "\r\nv" + version + "\r\n")


def run_state(name, args, manifest_url, data_dir, wait_s=4.5, auto_update=None, copy_shot=True):
    os.makedirs(data_dir, exist_ok=True)
    if auto_update is not None:
        with open(os.path.join(data_dir, "config.txt"), "w", encoding="utf-8") as f:
            f.write("autoUpdateLauncher=%d\r\n" % (1 if auto_update else 0))
    env = dict(os.environ)
    env["EXO_LAUNCHER_DATA_DIR"] = data_dir
    env["EXO_LAUNCHER_MANIFEST_URL"] = manifest_url
    env.pop("EXO_LAUNCHER_RESTART_ARGS", None)
    p = subprocess.Popen([EXE] + args, cwd=os.path.dirname(EXE), env=env)
    hwnd = 0
    t0 = time.time()
    while time.time() - t0 < 15 and not hwnd:
        hwnd = cap.find_window(p.pid)
        time.sleep(0.2)
    if not hwnd:
        print(name, "window not found")
        p.kill()
        results.append((name, False, "window not found"))
        return
    time.sleep(wait_s)  # let the manifest check and the fade-in finish
    path = os.path.join(OUT, "launcher_%s.png" % name)
    ok = True
    try:
        cap.capture(p.pid, path)
        print(name, "captured", path)
        if copy_shot:
            shutil.copyfile(path, os.path.join(SHOTS, "stage58_launcher_%s.png" % name))
    except Exception as e:
        print(name, "capture failed", e)
        ok = False
    # close gracefully via WM_CLOSE
    user32.PostMessageW(ctypes.c_void_p(cap.find_window(p.pid) or hwnd), 0x0010, 0, 0)
    try:
        p.wait(timeout=6)
    except Exception:
        p.kill()
    log = ""
    lf = os.path.join(data_dir, "launcher.log")
    if os.path.exists(lf):
        log = open(lf, "r", encoding="utf-8", errors="replace").read()
    if "UI exception" in log or "Unhandled exception" in log:
        ok = False
        results.append((name, ok, "exception in launcher.log"))
        print(name, "EXCEPTION in launcher.log")
    else:
        results.append((name, ok, ""))
    if not os.path.exists(path):
        results[-1] = (name, False, "no screenshot")


def main():
    base = os.path.join(OUT, "dirs")
    if os.path.exists(base):
        shutil.rmtree(base, ignore_errors=True)
    serve = os.path.join(base, "serve")
    os.makedirs(serve, exist_ok=True)
    write_manifest(serve)
    srv, url = start_server(serve)
    manifest = url + "/latest.json"
    data_root = os.path.join(base, "data")
    try:
        fresh = os.path.join(base, "fresh", "ExoWorld")
        os.makedirs(fresh, exist_ok=True)
        run_state("fresh", ["--install-dir", fresh, "--lang", "ru"], manifest, os.path.join(data_root, "fresh"))
        latest = os.path.join(base, "installed", "ExoWorld")
        make_installed(latest, "0.10.3")
        run_state("latest", ["--install-dir", latest, "--lang", "ru"], manifest, os.path.join(data_root, "latest"))
        older = os.path.join(base, "older", "ExoWorld")
        make_installed(older, "0.9.0")
        run_state("update", ["--install-dir", older, "--lang", "ru"], manifest, os.path.join(data_root, "update"))
        run_state("en", ["--install-dir", older, "--lang", "en"], manifest, os.path.join(data_root, "en"))
        # manifest advertising a newer launcher, auto-update disabled -> banner with "Обновить лаунчер"
        write_manifest(serve, launcher_version="0.10.4", launcher_sha="0" * 64, launcher_size=123456)
        run_state("banner", ["--install-dir", older, "--lang", "ru"], manifest, os.path.join(data_root, "banner"), auto_update=False, wait_s=5.5)
        # offline / 404 state
        run_state("offline", ["--install-dir", fresh, "--lang", "ru"], url + "/missing.json", os.path.join(data_root, "offline"), wait_s=5.5, copy_shot=False)
    finally:
        try:
            srv.shutdown()
            srv.server_close()
        except Exception:
            pass
    bad = [r for r in results if not r[1]]
    print("\nLAUNCHER_UI_TEST %d/%d passed" % (len(results) - len(bad), len(results)))
    for n, _, d in bad:
        print("  FAILED:", n, d)
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
