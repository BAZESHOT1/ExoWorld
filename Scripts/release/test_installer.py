"""End-to-end test of ExoWorldLauncherSetup.exe (per-user installer / uninstaller) in an isolated sandbox under
%TEMP%\\exo_install_test. Shortcuts and the uninstall registry entry are redirected with the documented test
overrides (/desktop=, /startmenu=, /regkey=) so the real Desktop / Start Menu / HKCU uninstall key are never touched.

Covers:
  1. silent install: files, embedded launcher SHA-256, registry values, Desktop + Start Menu .lnk (read back via WScript.Shell)
  2. silent upgrade (re-install over the existing installation)
  3. silent install with /nodesktop /nostartmenu; silent /uninstall from the setup exe itself
  4. silent uninstall via the installed Uninstall.exe (self-delete of the install folder)
  5. uninstall keeps shortcuts that do not belong to the install (only ours are removed)
  6. upgrade / uninstall while the installed launcher is running (graceful close)
  7. error handling (invalid install folder -> exit code 1)
  8. optional UI flow (captured screenshots): install page -> Install -> done page -> Finish; Uninstall.exe /uninstall
     confirm page -> Uninstall -> removed page -> Finish
Usage: python Scripts/release/test_installer.py [--no-ui]
"""
import ctypes
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
import winreg
from ctypes import wintypes

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import capture_window as cap

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SETUP = os.path.join(ROOT, "Launcher", "ExoWorldLauncherSetup.exe")
LAUNCHER = os.path.join(ROOT, "Launcher", "ExoWorldLauncher.exe")
BASE = os.path.join(os.environ.get("TEMP", os.path.join(ROOT, "Saved")), "exo_install_test")
SHOTS = os.path.join(ROOT, "Docs", "Screenshots")
VERSION = "0.10.4"
results = []

user32 = ctypes.windll.user32
WM_CLOSE = 0x0010
BM_CLICK = 0x00F5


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


def wait_for(pred, timeout_s, step=0.25):
    t0 = time.time()
    while time.time() - t0 < timeout_s:
        if pred():
            return True
        time.sleep(step)
    return False


def read_lnk(path):
    if not os.path.exists(path):
        return None
    ps = ("$s=(New-Object -ComObject WScript.Shell).CreateShortcut('%s'); "
          "Write-Output ($s.TargetPath + '|' + $s.WorkingDirectory + '|' + $s.IconLocation + '|' + $s.Description + '|' + $s.Arguments)") % path.replace("'", "''")
    r = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True, timeout=60)
    parts = r.stdout.strip().split("|")
    if len(parts) < 5:
        return {"raw": r.stdout, "err": r.stderr}
    return {"target": parts[0], "workdir": parts[1], "icon": parts[2], "desc": parts[3], "args": parts[4]}


def make_lnk(path, target, workdir=""):
    ps = ("$s=(New-Object -ComObject WScript.Shell).CreateShortcut('%s'); $s.TargetPath='%s'; $s.WorkingDirectory='%s'; $s.Save()" % (path, target, workdir))
    subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, timeout=60)


def reg_values(subkey):
    out = {}
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, subkey, 0, winreg.KEY_READ) as k:
            i = 0
            while True:
                try:
                    n, v, t = winreg.EnumValue(k, i)
                except OSError:
                    break
                out[n] = (v, t)
                i += 1
    except FileNotFoundError:
        return None
    return out


def reg_exists(subkey):
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, subkey, 0, winreg.KEY_READ):
            return True
    except OSError:
        return False


def run(args, env=None, timeout=180):
    e = dict(os.environ)
    if env:
        e.update(env)
    r = subprocess.run(args, capture_output=True, text=True, timeout=timeout, env=e)
    return r.returncode, (r.stdout or "") + (r.stderr or "")


def verify_install(prefix, installdir, desktop, startmenu, regkey, expect_shortcuts=True):
    exe = os.path.join(installdir, "ExoWorldLauncher.exe")
    un = os.path.join(installdir, "Uninstall.exe")
    ok = True
    ok &= check(prefix + ": ExoWorldLauncher.exe installed with the build's SHA-256", os.path.exists(exe) and sha256(exe) == sha256(LAUNCHER))
    ok &= check(prefix + ": Uninstall.exe is a copy of the setup exe", os.path.exists(un) and sha256(un) == sha256(SETUP))
    ok &= check(prefix + ": no *.tmp leftovers", not any(n.endswith(".tmp") for n in os.listdir(installdir)))
    if not ok:
        return False
    v = reg_values(regkey)
    if not check(prefix + ": uninstall registry key exists", v is not None, "HKCU\\" + regkey):
        return False
    def s(name):
        return v.get(name, (None, None))[0]
    check(prefix + ": registry DisplayName/DisplayVersion/Publisher",
          s("DisplayName") == "ExoWorld Launcher" and s("DisplayVersion") == VERSION and s("Publisher") == "ExoWorld Project",
          "%s / %s / %s" % (s("DisplayName"), s("DisplayVersion"), s("Publisher")))
    check(prefix + ": registry InstallLocation/DisplayIcon",
          str(s("InstallLocation")).lower() == os.path.abspath(installdir).lower() and str(s("DisplayIcon")).lower() == (exe + ",0").lower(),
          "%s | %s" % (s("InstallLocation"), s("DisplayIcon")))
    check(prefix + ": registry UninstallString/QuietUninstallString",
          s("UninstallString") == '"%s" /uninstall' % un and s("QuietUninstallString") == '"%s" /uninstall /S' % un,
          "%s | %s" % (s("UninstallString"), s("QuietUninstallString")))
    check(prefix + ": registry EstimatedSize(DWORD>0) NoModify=1 NoRepair=1 InstallDate/URLInfoAbout",
          isinstance(s("EstimatedSize"), int) and s("EstimatedSize") > 0 and v.get("EstimatedSize", (0, 0))[1] == winreg.REG_DWORD
          and s("NoModify") == 1 and s("NoRepair") == 1 and isinstance(s("InstallDate"), str) and len(s("InstallDate")) == 8
          and "github.com/BAZESHOT1/ExoWorld" in str(s("URLInfoAbout")),
          "size=%s modify=%s repair=%s date=%s" % (s("EstimatedSize"), s("NoModify"), s("NoRepair"), s("InstallDate")))
    dl = os.path.join(desktop, "ExoWorld Launcher.lnk")
    sl = os.path.join(startmenu, "ExoWorld Launcher.lnk")
    if expect_shortcuts:
        d = read_lnk(dl)
        check(prefix + ": Desktop shortcut points to installed exe (WorkingDirectory/Icon/Description)",
              d is not None and d.get("target", "").lower() == exe.lower() and d.get("workdir", "").lower() == os.path.abspath(installdir).lower()
              and d.get("icon", "").lower() == (exe + ",0").lower() and len(d.get("desc", "")) > 3, d)
        m = read_lnk(sl)
        check(prefix + ": Start Menu shortcut points to installed exe",
              m is not None and m.get("target", "").lower() == exe.lower() and m.get("workdir", "").lower() == os.path.abspath(installdir).lower(), m)
    else:
        check(prefix + ": no shortcuts created (/nodesktop /nostartmenu)", not os.path.exists(dl) and not os.path.exists(sl))
    return ok


def cleanup_test_registry():
    def del_tree(path):
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path, 0, winreg.KEY_ALL_ACCESS) as k:
                while True:
                    try:
                        sub = winreg.EnumKey(k, 0)
                    except OSError:
                        break
                    del_tree(path + "\\" + sub)
            winreg.DeleteKey(winreg.HKEY_CURRENT_USER, path)
        except OSError:
            pass
    del_tree(r"Software\ExoWorldSetupTest")


def main():
    no_ui = "--no-ui" in sys.argv
    cleanup_test_registry()
    if os.path.exists(BASE):
        shutil.rmtree(BASE, ignore_errors=True)
    os.makedirs(BASE, exist_ok=True)
    sysdir = os.path.join(BASE, "sys")
    desktop = os.path.join(sysdir, "Desktop")
    startmenu = os.path.join(sysdir, "StartMenu")
    os.makedirs(desktop, exist_ok=True)
    os.makedirs(startmenu, exist_ok=True)
    regkey = r"Software\ExoWorldSetupTest\Uninstall\ExoWorldLauncher"

    check("setup exe exists", os.path.exists(SETUP), SETUP)
    check("launcher exe exists", os.path.exists(LAUNCHER), LAUNCHER)
    if not (os.path.exists(SETUP) and os.path.exists(LAUNCHER)):
        return 1
    ve = subprocess.run(["powershell", "-NoProfile", "-Command", "(Get-Item '%s').VersionInfo.FileVersion" % SETUP], capture_output=True, text=True).stdout.strip()
    check("setup FileVersion is %s" % VERSION, ve == VERSION, ve)
    lve = subprocess.run(["powershell", "-NoProfile", "-Command", "(Get-Item '%s').VersionInfo.FileVersion" % LAUNCHER], capture_output=True, text=True).stdout.strip()
    check("launcher FileVersion is %s" % VERSION, lve == VERSION, lve)

    common = ["/desktop=" + desktop, "/startmenu=" + startmenu, "/regkey=" + regkey]

    # ---------------- 1. silent install
    d1 = os.path.join(BASE, "Programs", "ExoWorld Launcher")
    rc, out = run([SETUP, "/S", "/DIR=" + d1, "/nolaunch"] + common)
    check("silent install: exit code 0", rc == 0, "rc=%s %s" % (rc, out.strip()[-300:]))
    verify_install("silent install", d1, desktop, startmenu, regkey)

    # ---------------- 2. silent upgrade over existing install
    rc, out = run([SETUP, "/silent", "/D=" + d1, "/nolaunch"] + common)
    check("silent reinstall (upgrade): exit code 0", rc == 0, "rc=%s" % rc)
    verify_install("silent upgrade", d1, desktop, startmenu, regkey)

    # ---------------- 3. /nodesktop /nostartmenu + /uninstall from the setup exe
    d2 = os.path.join(BASE, "Programs2", "ExoWorld Launcher")
    desk2 = os.path.join(sysdir, "Desktop2")
    menu2 = os.path.join(sysdir, "StartMenu2")
    os.makedirs(desk2, exist_ok=True)
    os.makedirs(menu2, exist_ok=True)
    reg2 = regkey + "2"
    rc, out = run([SETUP, "/S", "/DIR=" + d2, "/nodesktop", "/nostartmenu", "/nolaunch",
                   "/desktop=" + desk2, "/startmenu=" + menu2, "/regkey=" + reg2])
    check("silent install /nodesktop /nostartmenu: exit code 0", rc == 0, "rc=%s" % rc)
    verify_install("no shortcuts", d2, desk2, menu2, reg2, expect_shortcuts=False)
    rc, out = run([SETUP, "/uninstall", "/S", "/DIR=" + d2, "/desktop=" + desk2, "/startmenu=" + menu2, "/regkey=" + reg2])
    check("silent /uninstall (setup exe outside install dir): exit code 0", rc == 0, "rc=%s %s" % (rc, out.strip()[-200:]))
    check("silent /uninstall: install folder removed immediately", not os.path.exists(d2))
    check("silent /uninstall: registry key removed", not reg_exists(reg2))

    # ---------------- 4. uninstall via installed Uninstall.exe (self-delete)
    un1 = os.path.join(d1, "Uninstall.exe")
    rc, out = run([un1, "/uninstall", "/S"] + common)
    check("Uninstall.exe /uninstall /S: exit code 0", rc == 0, "rc=%s %s" % (rc, out.strip()[-200:]))
    gone = wait_for(lambda: not os.path.exists(d1), 25)
    check("Uninstall.exe: install folder (incl. Uninstall.exe) self-deleted", gone, d1)
    check("uninstall: registry key removed", not reg_exists(regkey))
    check("uninstall: Desktop & Start Menu shortcuts removed",
          not os.path.exists(os.path.join(desktop, "ExoWorld Launcher.lnk")) and not os.path.exists(os.path.join(startmenu, "ExoWorld Launcher.lnk")))

    # ---------------- 5. uninstall keeps foreign shortcuts
    d3 = os.path.join(BASE, "Programs3", "ExoWorld Launcher")
    desk3 = os.path.join(sysdir, "Desktop3")
    menu3 = os.path.join(sysdir, "StartMenu3")
    os.makedirs(desk3, exist_ok=True)
    os.makedirs(menu3, exist_ok=True)
    reg3 = regkey + "3"
    rc, out = run([SETUP, "/S", "/DIR=" + d3, "/nolaunch", "/desktop=" + desk3, "/startmenu=" + menu3, "/regkey=" + reg3])
    check("install for shortcut-ownership test: exit code 0", rc == 0, rc)
    # replace the Start Menu shortcut with a foreign one (points to notepad) + add an unrelated shortcut
    shutil.copyfile(os.path.join(desk3, "ExoWorld Launcher.lnk"), os.path.join(desk3, "ExoWorld Launcher.lnk.bak"))
    os.remove(os.path.join(menu3, "ExoWorld Launcher.lnk"))
    make_lnk(os.path.join(menu3, "ExoWorld Launcher.lnk"), r"C:\Windows\System32\notepad.exe")
    make_lnk(os.path.join(desk3, "Other App.lnk"), r"C:\Windows\System32\notepad.exe")
    rc, out = run([os.path.join(d3, "Uninstall.exe"), "/uninstall", "/S", "/desktop=" + desk3, "/startmenu=" + menu3, "/regkey=" + reg3])
    check("uninstall (ownership test): exit code 0", rc == 0, rc)
    wait_for(lambda: not os.path.exists(d3), 25)
    check("uninstall keeps foreign shortcuts (Start Menu lnk -> notepad, Other App.lnk)",
          os.path.exists(os.path.join(menu3, "ExoWorld Launcher.lnk")) and os.path.exists(os.path.join(desk3, "Other App.lnk"))
          and (read_lnk(os.path.join(menu3, "ExoWorld Launcher.lnk")) or {}).get("target", "").lower().endswith("notepad.exe"))
    check("uninstall still removes our own Desktop shortcut", not os.path.exists(os.path.join(desk3, "ExoWorld Launcher.lnk")))
    check("uninstall (ownership test): registry key removed", not reg_exists(reg3))

    # ---------------- 7. error handling: invalid folder
    rc, out = run([SETUP, "/S", "/DIR=C:\\", "/nolaunch"] + common)
    check("silent install to drive root fails with exit code 1", rc == 1, "rc=%s %s" % (rc, out.strip()[-160:]))

    # ---------------- 6. upgrade / uninstall while the installed launcher is running
    d4 = os.path.join(BASE, "Programs4", "ExoWorld Launcher")
    desk4 = os.path.join(sysdir, "Desktop4")
    menu4 = os.path.join(sysdir, "StartMenu4")
    os.makedirs(desk4, exist_ok=True)
    os.makedirs(menu4, exist_ok=True)
    reg4 = regkey + "4"
    rc, out = run([SETUP, "/S", "/DIR=" + d4, "/nolaunch", "/desktop=" + desk4, "/startmenu=" + menu4, "/regkey=" + reg4])
    check("install for running-launcher test: exit code 0", rc == 0, rc)
    env = dict(os.environ)
    env["EXO_LAUNCHER_DATA_DIR"] = os.path.join(BASE, "data_run")
    env["EXO_LAUNCHER_MANIFEST_URL"] = "http://127.0.0.1:9/latest.json"
    p = subprocess.Popen([os.path.join(d4, "ExoWorldLauncher.exe")], env=env)
    have_win = wait_for(lambda: cap.find_window(p.pid) is not None, 15)
    check("installed launcher GUI started (for running-process test)", have_win)
    rc, out = run([SETUP, "/S", "/DIR=" + d4, "/nolaunch", "/desktop=" + desk4, "/startmenu=" + menu4, "/regkey=" + reg4])
    check("silent upgrade while launcher is running: exit code 0", rc == 0, "rc=%s %s" % (rc, out.strip()[-200:]))
    try:
        p.wait(timeout=8)
        closed = True
    except Exception:
        closed = False
        p.terminate()
    check("silent upgrade closed the running launcher gracefully", closed)
    p = subprocess.Popen([os.path.join(d4, "ExoWorldLauncher.exe")], env=env)
    wait_for(lambda: cap.find_window(p.pid) is not None, 15)
    rc, out = run([os.path.join(d4, "Uninstall.exe"), "/uninstall", "/S", "/desktop=" + desk4, "/startmenu=" + menu4, "/regkey=" + reg4])
    check("silent uninstall while launcher is running: exit code 0", rc == 0, "rc=%s %s" % (rc, out.strip()[-200:]))
    try:
        p.wait(timeout=8)
        closed = True
    except Exception:
        closed = False
        p.terminate()
    check("silent uninstall closed the running launcher gracefully", closed)
    check("running-launcher uninstall removed the install folder", wait_for(lambda: not os.path.exists(d4), 25))
    check("running-launcher uninstall removed the registry key", not reg_exists(reg4))

    # ---------------- 8. optional UI flow
    if not no_ui:
        ui_error = run_ui_flow(sysdir, regkey)
        if ui_error:
            check("UI flow", False, ui_error)

    cleanup_test_registry()
    passed = sum(1 for r in results if r[1])
    failed = [r for r in results if not r[1]]
    print("\nINSTALLER_TEST %d/%d passed" % (passed, len(results)))
    for n, _, d in failed:
        print("  FAILED:", n, "::", d)
    return 0 if not failed else 1


# ------------------------------------------------------------------------------------------------ UI automation helpers
def enum_child_buttons(hwnd):
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, wintypes.HWND, wintypes.LPARAM)
    def cb(h, lparam):
        cls = ctypes.create_unicode_buffer(128)
        user32.GetClassNameW(h, cls, 128)
        if "BUTTON" in cls.value.upper():
            buf = ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(h, buf, 256)
            found.append((h, buf.value))
        return True

    user32.EnumChildWindows(hwnd, cb, 0)
    return found


def click_button(pid, text):
    hwnd = cap.find_window(pid)
    if not hwnd:
        return False
    for h, t in enum_child_buttons(hwnd):
        if t.strip() == text:
            user32.PostMessageW(h, BM_CLICK, 0, 0)
            return True
    return False


def wait_pid_exit(p, timeout_s=25):
    try:
        p.wait(timeout=timeout_s)
        return True
    except Exception:
        return False


def run_ui_flow(sysdir, regkey):
    """Drives the real setup UI with BM_CLICK: install -> done -> finish, then Uninstall.exe -> confirm -> removed."""
    if shutil.which("python") is None:
        return None
    desk = os.path.join(sysdir, "DesktopUI")
    menu = os.path.join(sysdir, "StartMenuUI")
    os.makedirs(desk, exist_ok=True)
    os.makedirs(menu, exist_ok=True)
    reg = regkey + "UI"
    d = os.path.join(BASE, "ProgramsUI", "ExoWorld Launcher UI")
    if os.path.exists(d):
        shutil.rmtree(d, ignore_errors=True)
    env = dict(os.environ)
    data = os.path.join(BASE, "data_ui")
    os.makedirs(data, exist_ok=True)
    os.makedirs(join(SHOTS), exist_ok=True)
    env["EXO_LAUNCHER_DATA_DIR"] = data
    env["EXO_LAUNCHER_MANIFEST_URL"] = "http://127.0.0.1:9/latest.json"
    outdir = os.path.join(ROOT, "Saved", "QA", "installer_test")
    os.makedirs(outdir, exist_ok=True)

    p = subprocess.Popen([SETUP, "/DIR=" + d, "/nolaunch", "/desktop=" + desk, "/startmenu=" + menu, "/regkey=" + reg], env=env)
    if not wait_for(lambda: cap.find_window(p.pid) is not None, 15):
        p.kill()
        return "installer UI window not found"
    time.sleep(1.0)
    cap.capture(p.pid, os.path.join(outdir, "setup_install.png"))
    shutil.copyfile(os.path.join(outdir, "setup_install.png"), os.path.join(SHOTS, "stage58_setup_install.png"))
    if not click_button(p.pid, "Установить"):
        p.kill()
        return "Install button not found"
    # wait for the done page (files present + a moment for the worker + paint)
    ok = wait_for(lambda: os.path.exists(os.path.join(d, "ExoWorldLauncher.exe")) and os.path.exists(os.path.join(d, "Uninstall.exe")), 20)
    if not ok:
        try:
            cap.capture(p.pid, os.path.join(outdir, "setup_ui_error.png"))
        except Exception:
            pass
        p.kill()
        return "UI install did not produce files"
    time.sleep(1.2)
    cap.capture(p.pid, os.path.join(outdir, "setup_done.png"))
    shutil.copyfile(os.path.join(outdir, "setup_done.png"), os.path.join(SHOTS, "stage58_setup_done.png"))
    check("UI install: files, registry and shortcuts created",
          os.path.exists(os.path.join(desk, "ExoWorld Launcher.lnk")) and os.path.exists(os.path.join(menu, "ExoWorld Launcher.lnk")) and reg_exists(reg))
    if not click_button(p.pid, "Готово"):
        p.kill()
        return "Finish button not found"
    if not wait_pid_exit(p, 20):
        p.kill()
        return "installer did not exit after Finish"
    check("UI install: installer exited after Finish (no launcher auto-start with /nolaunch)", p.returncode == 0, p.returncode)

    # uninstall UI (confirm page)
    p = subprocess.Popen([os.path.join(d, "Uninstall.exe"), "/uninstall", "/desktop=" + desk, "/startmenu=" + menu, "/regkey=" + reg], env=env)
    if not wait_for(lambda: cap.find_window(p.pid) is not None, 15):
        p.kill()
        return "uninstaller UI window not found"
    time.sleep(1.0)
    cap.capture(p.pid, os.path.join(outdir, "setup_uninstall_confirm.png"))
    shutil.copyfile(os.path.join(outdir, "setup_uninstall_confirm.png"), os.path.join(SHOTS, "stage58_setup_uninstall_confirm.png"))
    if not click_button(p.pid, "Удалить"):
        p.kill()
        return "Uninstall (Удалить) button not found"
    time.sleep(2.0)
    cap.capture(p.pid, os.path.join(outdir, "setup_uninstalled.png"))
    shutil.copyfile(os.path.join(outdir, "setup_uninstalled.png"), os.path.join(SHOTS, "stage58_setup_uninstalled.png"))
    if not click_button(p.pid, "Готово"):
        p.kill()
        return "Finish button not found on uninstalled page"
    if not wait_pid_exit(p, 20):
        p.kill()
        return "uninstaller did not exit after Finish"
    gone = wait_for(lambda: not os.path.exists(d), 25)
    check("UI uninstall: install folder self-deleted, registry key and shortcuts removed",
          gone and not reg_exists(reg) and not os.path.exists(os.path.join(desk, "ExoWorld Launcher.lnk")) and not os.path.exists(os.path.join(menu, "ExoWorld Launcher.lnk")))
    return None


def join(p):
    return os.path.join(ROOT, p)


if __name__ == "__main__":
    sys.exit(main())
