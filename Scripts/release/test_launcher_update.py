"""End-to-end test of the ExoWorld Launcher self-update (check on startup -> banner -> download -> SHA-256 verify ->
atomic replace -> restart).

Builds a fake launcher v0.10.4 (csc /define:TEST_FAKE_VERSION) next to the real 0.10.3 build, serves a local
latest.json + ExoWorldLauncher.exe over http://127.0.0.1 and exercises the real binaries in isolated temp folders
(EXO_LAUNCHER_DATA_DIR / --manifest / EXO_LAUNCHER_RESTART_ARGS, never touching the real %APPDATA% config):

  1. CLI --self-update : happy path (0.10.3 -> 0.10.4 replaced + restarted), bad SHA-256, wrong size, same version,
                         manifest without launcher fields (old manifest), HTTP 404 manifest
  2. GUI startup       : auto-update enabled (default) replaces the exe and restarts it as 0.10.4
  3. GUI startup       : auto-update disabled (config.txt autoUpdateLauncher=0) -> no download / no replacement
Usage: python Scripts/release/test_launcher_update.py
"""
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

from PIL import Image

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import capture_window as cap

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LAUNCHER_DIR = os.path.join(ROOT, "Launcher")
LAUNCHER = os.path.join(LAUNCHER_DIR, "ExoWorldLauncher.exe")
BUILD_PS1 = os.path.join(LAUNCHER_DIR, "build_launcher.ps1")
TMP = os.path.join(os.environ.get("TEMP", os.path.join(ROOT, "Saved")), "exo_update_test")
VERSION_OLD = "0.10.3"
VERSION_NEW = "0.10.4"

results = []


def check(name, cond, detail=""):
    results.append((name, bool(cond), detail))
    print(("PASS " if cond else "FAIL ") + name + ((" :: " + str(detail)) if detail else ""))
    return bool(cond)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def exe_version(path):
    try:
        r = subprocess.run([path, "--version"], capture_output=True, text=True, timeout=30)
        return r.stdout.strip()
    except Exception as e:
        return "ERR:" + str(e)


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass


def start_server(directory):
    handler = functools.partial(QuietHandler, directory=directory)
    srv = socketserver.ThreadingTCPServer(("127.0.0.1", 0), handler)
    srv.daemon_threads = True
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, "http://127.0.0.1:%d" % srv.server_address[1]


def write_manifest(serve_dir, launcher_sha, launcher_size, launcher_version=VERSION_NEW, extra=None):
    m = {
        "schema": 1,
        "version": VERSION_NEW if launcher_version == VERSION_NEW else launcher_version,
        "tag": "v" + (launcher_version if launcher_version else VERSION_OLD),
        "exe": "ExoWorld.exe",
        "archive": {"name": "ExoWorld-PC-0.10.4.zip", "size": 10, "sha256": "0" * 64},
        "parts": [{"name": "ExoWorld-PC-0.10.4.zip.001", "size": 10, "sha256": "0" * 64}],
        "installBytes": 10,
        "notes": "Self-update test manifest",
        "releaseNotes": "Self-update test manifest",
    }
    if launcher_version is not None:
        m["launcherVersion"] = launcher_version
        m["launcherSha256"] = launcher_sha
        m["launcherSize"] = launcher_size
    if extra:
        m.update(extra)
    with open(os.path.join(serve_dir, "latest.json"), "w", encoding="utf-8") as f:
        json.dump(m, f, indent=2)


def fresh_app(name):
    d = os.path.join(TMP, name)
    if os.path.exists(d):
        shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d, exist_ok=True)
    shutil.copyfile(LAUNCHER, os.path.join(d, "ExoWorldLauncher.exe"))
    return d


def cli_self_update(app_dir, data_dir, manifest_url, restart_args="", timeout=90):
    exe = os.path.join(app_dir, "ExoWorldLauncher.exe")
    log = os.path.join(TMP, "cli_" + os.path.basename(app_dir) + ".log")
    if os.path.exists(log):
        os.remove(log)
    env = dict(os.environ)
    env["EXO_LAUNCHER_DATA_DIR"] = data_dir
    env["EXO_LAUNCHER_MANIFEST_URL"] = manifest_url
    if restart_args:
        env["EXO_LAUNCHER_RESTART_ARGS"] = restart_args
    else:
        env.pop("EXO_LAUNCHER_RESTART_ARGS", None)
    r = subprocess.run([exe, "--self-update", log], capture_output=True, text=True, timeout=timeout, env=env)
    txt = ""
    if os.path.exists(log):
        with open(log, "r", encoding="utf-8", errors="replace") as f:
            txt = f.read()
    return r.returncode, txt, log


def wait_for(pred, timeout_s, step=0.25):
    t0 = time.time()
    while time.time() - t0 < timeout_s:
        if pred():
            return True
        time.sleep(step)
    return False


def build_fake():
    fake_dir = os.path.join(TMP, "fake_0.10.4")
    if os.path.exists(fake_dir):
        shutil.rmtree(fake_dir, ignore_errors=True)
    os.makedirs(fake_dir, exist_ok=True)
    fake_exe = os.path.join(fake_dir, "ExoWorldLauncher.exe")
    r = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", BUILD_PS1,
                        "-Out", fake_exe, "-Define", "TEST_FAKE_VERSION", "-LauncherOnly"],
                       capture_output=True, text=True, timeout=300)
    ok = r.returncode == 0 and os.path.exists(fake_exe)
    check("build fake launcher v%s" % VERSION_NEW, ok, (r.stdout or "").strip().splitlines()[-1] if (r.stdout or "").strip() else r.stderr[-300:])
    if ok:
        check("fake launcher reports version %s" % VERSION_NEW, exe_version(fake_exe) == VERSION_NEW, exe_version(fake_exe))
    return fake_exe


def main():
    if os.path.exists(TMP):
        shutil.rmtree(TMP, ignore_errors=True)
    os.makedirs(TMP, exist_ok=True)
    data_root = os.path.join(TMP, "data")
    os.makedirs(data_root, exist_ok=True)

    check("real launcher reports version %s" % VERSION_OLD, exe_version(LAUNCHER) == VERSION_OLD, exe_version(LAUNCHER))
    fake_exe = build_fake()
    if not fake_exe or not os.path.exists(fake_exe):
        summary()
        return 1
    fake_sha = sha256(fake_exe)
    fake_size = os.path.getsize(fake_exe)
    print("fake launcher: size=%d sha256=%s" % (fake_size, fake_sha))

    serve = os.path.join(TMP, "serve")
    os.makedirs(serve, exist_ok=True)
    shutil.copyfile(fake_exe, os.path.join(serve, "ExoWorldLauncher.exe"))
    srv, base = start_server(serve)
    manifest_url = base + "/latest.json"
    print("local manifest server:", manifest_url)
    zero = "0" * 64

    try:
        # ---------------- 1a. happy path (CLI)
        write_manifest(serve, fake_sha, fake_size)
        app = fresh_app("app_happy")
        data = os.path.join(data_root, "happy")
        vf = os.path.join(TMP, "happy_version_out.txt")
        rc, log, logf = cli_self_update(app, data, manifest_url, "--version-out=" + vf)
        exe = os.path.join(app, "ExoWorldLauncher.exe")
        check("cli happy: exit code 0", rc == 0, rc)
        check("cli happy: UPDATE_APPLIED logged", "UPDATE_APPLIED" in log and "to=" + VERSION_NEW in log, log.strip().splitlines()[-1] if log.strip() else "no log")
        check("cli happy: exe replaced with %s" % VERSION_NEW, exe_version(exe) == VERSION_NEW, exe_version(exe))
        check("cli happy: replaced exe SHA-256 equals fake", sha256(exe) == fake_sha)
        ok = wait_for(lambda: os.path.exists(vf) and open(vf, "r", encoding="utf-8").read().strip() == VERSION_NEW, 15)
        check("cli happy: restarted process ran as %s" % VERSION_NEW, ok, open(vf).read().strip() if os.path.exists(vf) else "no version-out file")
        old = os.path.join(app, "ExoWorldLauncher.old.exe")
        # the first restarted instance still has the old exe mapped; any following start removes the leftover
        subprocess.run([exe, "--version-out", os.path.join(TMP, "cleanup_v.txt")], timeout=30)
        ok2 = wait_for(lambda: not os.path.exists(old) and not os.path.exists(os.path.join(app, "ExoWorldLauncher.exe.new")), 3)
        check("cli happy: leftover *.old.exe cleaned up at next start", ok2)
        check("cli happy: next start still reports %s" % VERSION_NEW, exe_version(exe) == VERSION_NEW, exe_version(exe))

        # ---------------- 1b. bad SHA-256 -> stays on 0.10.3
        write_manifest(serve, zero, fake_size)
        app = fresh_app("app_badsha")
        rc, log, _ = cli_self_update(app, os.path.join(data_root, "badsha"), manifest_url)
        check("cli bad sha: exit code 2", rc == 2, rc)
        check("cli bad sha: UPDATE_FAILED logged with SHA-256 reason", "UPDATE_FAILED" in log and "SHA-256" in log, log.strip().splitlines()[-1] if log.strip() else "no log")
        check("cli bad sha: exe stays %s" % VERSION_OLD, exe_version(os.path.join(app, "ExoWorldLauncher.exe")) == VERSION_OLD)
        check("cli bad sha: no .old.exe / .new leftovers", not os.path.exists(os.path.join(app, "ExoWorldLauncher.old.exe")) and not os.path.exists(os.path.join(app, "ExoWorldLauncher.exe.new")))

        # ---------------- 1c. wrong size -> stays on 0.10.3
        write_manifest(serve, fake_sha, fake_size + 7)
        app = fresh_app("app_badsize")
        rc, log, _ = cli_self_update(app, os.path.join(data_root, "badsize"), manifest_url)
        check("cli bad size: exit code 2", rc == 2, rc)
        check("cli bad size: UPDATE_FAILED logged with size reason", "UPDATE_FAILED" in log and "size" in log.lower(), log.strip().splitlines()[-1] if log.strip() else "no log")
        check("cli bad size: exe stays %s" % VERSION_OLD, exe_version(os.path.join(app, "ExoWorldLauncher.exe")) == VERSION_OLD)

        # ---------------- 1d. same version -> UPDATE_NONE, no download
        write_manifest(serve, fake_sha, fake_size, launcher_version=VERSION_OLD)
        app = fresh_app("app_same")
        rc, log, _ = cli_self_update(app, os.path.join(data_root, "same"), manifest_url)
        check("cli same version: exit code 0", rc == 0, rc)
        check("cli same version: UPDATE_NONE", "UPDATE_NONE" in log, log.strip().splitlines()[-1] if log.strip() else "no log")
        check("cli same version: exe unchanged", sha256(os.path.join(app, "ExoWorldLauncher.exe")) == sha256(LAUNCHER))

        # ---------------- 1e. old manifest without launcher fields -> skip silently
        write_manifest(serve, fake_sha, fake_size, launcher_version=None)
        app = fresh_app("app_oldmanifest")
        rc, log, _ = cli_self_update(app, os.path.join(data_root, "oldmanifest"), manifest_url)
        check("cli old manifest: exit code 0", rc == 0, rc)
        check("cli old manifest: UPDATE_NONE (no launcher fields)", "UPDATE_NONE" in log and "manifest-has-no-launcherVersion" in log, log.strip().splitlines()[-1] if log.strip() else "no log")
        check("cli old manifest: exe unchanged", sha256(os.path.join(app, "ExoWorldLauncher.exe")) == sha256(LAUNCHER))

        # ---------------- 1f. manifest 404 -> non-fatal failure, exe untouched
        app = fresh_app("app_404")
        rc, log, _ = cli_self_update(app, os.path.join(data_root, "nf"), base + "/missing.json")
        check("cli manifest 404: exit code 2", rc == 2, rc)
        check("cli manifest 404: UPDATE_FAILED fetch", "UPDATE_FAILED fetch" in log, log.strip().splitlines()[-1] if log.strip() else "no log")
        check("cli manifest 404: exe unchanged", sha256(os.path.join(app, "ExoWorldLauncher.exe")) == sha256(LAUNCHER))

        # ---------------- 2. GUI startup auto-update (real window, isolated data dir)
        write_manifest(serve, fake_sha, fake_size)
        app = fresh_app("app_gui")
        exe = os.path.join(app, "ExoWorldLauncher.exe")
        data = os.path.join(data_root, "gui")
        vf = os.path.join(TMP, "gui_version_out.txt")
        env = dict(os.environ)
        env["EXO_LAUNCHER_DATA_DIR"] = data
        env["EXO_LAUNCHER_MANIFEST_URL"] = manifest_url
        env["EXO_LAUNCHER_RESTART_ARGS"] = "--version-out=" + vf
        p = subprocess.Popen([exe, "--install-dir", os.path.join(TMP, "gui_game")], env=env)
        replaced = wait_for(lambda: os.path.exists(vf) and open(vf, "r", encoding="utf-8").read().strip() == VERSION_NEW, 60)
        check("gui auto-update: replaced itself with %s and restarted" % VERSION_NEW, replaced,
              "version-out=%s exe=%s" % (open(vf).read().strip() if os.path.exists(vf) else "missing", exe_version(exe)))
        try:
            p.wait(timeout=15)
        except Exception:
            try:
                p.terminate()
            except Exception:
                pass
        if os.path.exists(vf):
            check("gui auto-update: restarted process reported %s" % VERSION_NEW, open(vf).read().strip() == VERSION_NEW, open(vf).read().strip())
        check("gui auto-update: exe on disk is %s" % VERSION_NEW, exe_version(exe) == VERSION_NEW, exe_version(exe))
        logtxt = ""
        lf = os.path.join(data, "launcher.log")
        if os.path.exists(lf):
            logtxt = open(lf, "r", encoding="utf-8", errors="replace").read()
        check("gui auto-update: launcher.log records download, verification and apply",
              ("SelfUpdate: verified " + VERSION_NEW) in logtxt and "Launcher self-update applied" in logtxt,
              [l for l in logtxt.splitlines() if "SelfUpdate" in l or "self-update" in l][-3:])

        # ---------------- 3. GUI startup with auto-update disabled -> banner only
        app = fresh_app("app_gui_noauto")
        exe = os.path.join(app, "ExoWorldLauncher.exe")
        data = os.path.join(data_root, "gui_noauto")
        os.makedirs(data, exist_ok=True)
        with open(os.path.join(data, "config.txt"), "w", encoding="utf-8") as f:
            f.write("installDir=%s\r\nautoUpdateLauncher=0\r\n" % os.path.join(TMP, "gui_game2"))
        env = dict(os.environ)
        env["EXO_LAUNCHER_DATA_DIR"] = data
        env["EXO_LAUNCHER_MANIFEST_URL"] = manifest_url
        env.pop("EXO_LAUNCHER_RESTART_ARGS", None)
        p = subprocess.Popen([exe], env=env)
        lf = os.path.join(data, "launcher.log")
        seen = wait_for(lambda: os.path.exists(lf) and "auto-update disabled" in open(lf, "r", encoding="utf-8", errors="replace").read(), 30)
        time.sleep(2.0)
        shot = os.path.join(TMP, "gui_noauto_banner.png")
        try:
            cap.capture(p.pid, shot)
        except Exception as e:
            print("  (banner screenshot failed:", e, ")")
        check("gui auto-update disabled: banner state reached (no auto download)", seen, lf)
        check("gui auto-update disabled: exe stays %s" % VERSION_OLD, sha256(exe) == sha256(LAUNCHER) and exe_version(exe) == VERSION_OLD, exe_version(exe))
        hwnd = cap.find_window(p.pid)
        if hwnd:
            cap.user32.PostMessageW(hwnd, 0x0010, 0, 0)
        try:
            p.wait(timeout=8)
        except Exception:
            p.terminate()
            try:
                p.wait(timeout=5)
            except Exception:
                pass
        # ---------------- 4. game install regression: make_release.ps1 manifest + --selftest-update / --check-only
        stage = os.path.join(TMP, "fake_stage")
        os.makedirs(os.path.join(stage, "ExoWorld", "Content", "Paks"), exist_ok=True)
        with open(os.path.join(stage, "ExoWorld.exe"), "wb") as f:
            f.write(b"MZ fake game exe " + b"x" * 40000)
        with open(os.path.join(stage, "ExoWorld", "Content", "Paks", "ExoWorld-Windows.ucas"), "wb") as f:
            f.write(os.urandom(90000))
        with open(os.path.join(stage, "ExoWorld", "debug.pdb"), "wb") as f:
            f.write(b"pdb")
        rel_out = os.path.join(TMP, "serve_release")
        setup_exe = os.path.join(LAUNCHER_DIR, "ExoWorldLauncherSetup.exe")
        r = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                            os.path.join(ROOT, "Scripts", "release", "make_release.ps1"),
                            "-Version", VERSION_NEW, "-StageDir", stage, "-OutDir", rel_out,
                            "-PartSizeBytes", "40000", "-Notes", "Release notes from make_release"],
                           capture_output=True, text=True, timeout=300)
        check("make_release.ps1 builds a release payload", r.returncode == 0 and os.path.exists(os.path.join(rel_out, "latest.json")), (r.stdout or r.stderr or "")[-300:])
        if r.returncode == 0:
            man = json.load(open(os.path.join(rel_out, "latest.json"), encoding="utf-8"))
            check("latest.json: legacy fields intact (version/tag/parts/archive/notes/published)",
                  man.get("version") == VERSION_NEW and man.get("tag") == "v" + VERSION_NEW and len(man.get("parts", [])) >= 2
                  and man.get("archive", {}).get("size", 0) > 0 and man.get("archive", {}).get("sha256")
                  and man.get("notes") == "Release notes from make_release" and man.get("published"),
                  "parts=%d" % len(man.get("parts", [])))
            check("latest.json: launcherVersion/launcherSha256/launcherSize + installer* + releaseNotes",
                  man.get("launcherVersion") == VERSION_OLD and man.get("launcherSha256") == sha256(LAUNCHER) and man.get("launcherSize") == os.path.getsize(LAUNCHER)
                  and man.get("installerVersion") == VERSION_OLD and man.get("installerSha256") == sha256(setup_exe) and man.get("installerSize") == os.path.getsize(setup_exe)
                  and man.get("releaseNotes") == "Release notes from make_release",
                  "launcher=%s installer=%s" % (man.get("launcherVersion"), man.get("installerVersion")))
            check("release folder contains launcher, installer and split parts",
                  os.path.exists(os.path.join(rel_out, "ExoWorldLauncher.exe")) and os.path.exists(os.path.join(rel_out, "ExoWorldLauncherSetup.exe"))
                  and any(n.endswith(".zip.001") for n in os.listdir(rel_out)) and any(n.endswith(".zip.002") for n in os.listdir(rel_out)),
                  sorted(os.listdir(rel_out)))
            srv2, base2 = start_server(rel_out)
            try:
                env2 = dict(os.environ)
                env2["EXO_LAUNCHER_DATA_DIR"] = os.path.join(data_root, "game_install")
                env2["EXO_LAUNCHER_MANIFEST_URL"] = base2 + "/latest.json"
                game_dir = os.path.join(TMP, "game_install_dir")
                logf2 = os.path.join(TMP, "selftest_update.log")
                r2 = subprocess.run([LAUNCHER, "--selftest-update", game_dir, logf2], capture_output=True, text=True, timeout=180, env=env2)
                txt2 = open(logf2, encoding="utf-8", errors="replace").read() if os.path.exists(logf2) else ""
                check("game install (--selftest-update) succeeds against the local release", r2.returncode == 0 and ("SELFTEST_OK version=" + VERSION_NEW) in txt2, txt2.strip().splitlines()[-1] if txt2.strip() else "no log")
                check("game installed: ExoWorld.exe, ExoWorld.version, paks, *.pdb excluded",
                      os.path.exists(os.path.join(game_dir, "ExoWorld.exe"))
                      and open(os.path.join(game_dir, "ExoWorld.version"), encoding="utf-8-sig").read().splitlines()[0] == VERSION_NEW
                      and os.path.exists(os.path.join(game_dir, "ExoWorld", "Content", "Paks", "ExoWorld-Windows.ucas"))
                      and not os.path.exists(os.path.join(game_dir, "ExoWorld", "debug.pdb")))
                logf3 = os.path.join(TMP, "check_only.log")
                r3 = subprocess.run([LAUNCHER, "--check-only", logf3], capture_output=True, text=True, timeout=60, env=env2)
                txt3 = open(logf3, encoding="utf-8", errors="replace").read() if os.path.exists(logf3) else ""
                check("--check-only still works (CHECK_OK)", r3.returncode == 0 and ("CHECK_OK version=" + VERSION_NEW) in txt3, txt3.strip().splitlines()[-1] if txt3.strip() else "no log")
            finally:
                try:
                    srv2.shutdown()
                    srv2.server_close()
                except Exception:
                    pass
    finally:
        try:
            srv.shutdown()
            srv.server_close()
        except Exception:
            pass
    return summary()


def summary():
    passed = sum(1 for r in results if r[1])
    failed = [r for r in results if not r[1]]
    print("\nSELF_UPDATE_TEST %d/%d passed" % (passed, len(results)))
    for n, _, d in failed:
        print("  FAILED:", n, "::", d)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
