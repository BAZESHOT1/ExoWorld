// ExoWorld Launcher Setup - per-user installer / uninstaller for ExoWorld Launcher (WinForms, .NET Framework 4.x, C# 5).
// Compiled by Launcher\build_launcher.ps1 with csc.exe. The launcher exe and icon are embedded as resources:
//   ExoWorldLauncher.Embedded.exe, ExoWorldLauncher.Embedded.ico
// plus a generated EmbeddedInfo class (EmbeddedInfo.LauncherSha256 / LauncherSize) used for the integrity check.
//
// Command line (silent / automation):
//   ExoWorldLauncherSetup.exe [/S | /silent] [/DIR=<path> | /D=<path>] [/nodesktop] [/nostartmenu] [/nolaunch] [/launch]
//   ExoWorldLauncherSetup.exe /uninstall [/S | /silent] [/DIR=<path>]
// Test overrides (redirect shortcuts / registry so automated tests never touch the real desktop / HKCU uninstall key):
//   /desktop=<dir>  /startmenu=<dir>  /regkey=<subkey under HKCU>
// Exit codes: 0 = success, 1 = error / cancelled.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyTitle("ExoWorld Launcher Setup")]
[assembly: AssemblyDescription("ExoWorld Launcher installer and uninstaller")]
[assembly: AssemblyConfiguration("")]
[assembly: AssemblyCompany("ExoWorld Project")]
[assembly: AssemblyProduct("ExoWorld Launcher")]
[assembly: AssemblyCopyright("Copyright (c) 2026 ExoWorld Project")]
[assembly: AssemblyTrademark("")]
[assembly: AssemblyCulture("")]
[assembly: ComVisible(false)]
[assembly: AssemblyVersion("0.11.0")]
[assembly: AssemblyFileVersion("0.11.0")]

namespace ExoWorldLauncherSetup
{
    internal static class SetupInfo
    {
        public const string Version = "0.11.0";
        public const string AppName = "ExoWorld Launcher";
        public const string Publisher = "ExoWorld Project";
        public const string ExeName = "ExoWorldLauncher.exe";
        public const string UninstallerName = "Uninstall.exe";
        public const string ShortcutName = "ExoWorld Launcher.lnk";
        public const string DefaultRegKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\ExoWorldLauncher";
        public const string ResLauncher = "ExoWorldLauncher.Embedded.exe";
        public const string ResIcon = "ExoWorldLauncher.Embedded.ico";
        public const string Url = "https://github.com/BAZESHOT1/ExoWorld";
    }

    internal static class SetupLog
    {
        private static readonly object Lock = new object();
        public static string LogFile
        {
            get { return Path.Combine(Path.GetTempPath(), "exoworld_launcher_setup.log"); }
        }
        public static void Log(string msg)
        {
            string line = "[" + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss") + "] " + msg;
            try
            {
                lock (Lock) File.AppendAllText(LogFile, line + "\r\n", Encoding.UTF8);
            }
            catch { }
            try { Console.WriteLine(line); } catch { }
        }
    }

    // ======================================================================================================== options
    internal sealed class SetupOptions
    {
        public bool Silent;
        public bool Uninstall;
        public bool NoDesktop;
        public bool NoStartMenu;
        public bool NoLaunch;
        public bool Launch;
        public bool ForceClose;
        public bool Help;
        public string Dir = "";
        public string DesktopDir = "";
        public string StartMenuDir = "";
        public string RegKey = "";

        public string RegPath
        {
            get { return string.IsNullOrEmpty(RegKey) ? SetupInfo.DefaultRegKey : RegKey; }
        }

        public static string DefaultDir
        {
            get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs", "ExoWorld Launcher"); }
        }

        public static SetupOptions Parse(string[] args)
        {
            SetupOptions o = new SetupOptions();
            for (int i = 0; i < args.Length; i++)
            {
                string raw = args[i] ?? "";
                string a = raw.StartsWith("/") || raw.StartsWith("-") ? raw.Substring(1) : raw;
                string key = a, val = null;
                int eq = a.IndexOf('=');
                if (eq >= 0) { key = a.Substring(0, eq); val = a.Substring(eq + 1); }
                string k = key.Trim().ToLowerInvariant();
                if (k == "s" || k == "silent") o.Silent = true;
                else if (k == "uninstall") o.Uninstall = true;
                else if (k == "nodesktop") o.NoDesktop = true;
                else if (k == "nostartmenu") o.NoStartMenu = true;
                else if (k == "nolaunch") o.NoLaunch = true;
                else if (k == "launch") o.Launch = true;
                else if (k == "forceclose") o.ForceClose = true;
                else if (k == "help" || k == "?") o.Help = true;
                else if (k == "dir" || k == "d")
                {
                    if (val == null && i + 1 < args.Length) { val = args[++i]; }
                    if (val != null) o.Dir = val.Trim().Trim('"');
                }
                else if (k == "desktop")
                {
                    if (val == null && i + 1 < args.Length) { val = args[++i]; }
                    if (val != null) o.DesktopDir = val.Trim().Trim('"');
                }
                else if (k == "startmenu")
                {
                    if (val == null && i + 1 < args.Length) { val = args[++i]; }
                    if (val != null) o.StartMenuDir = val.Trim().Trim('"');
                }
                else if (k == "regkey")
                {
                    if (val == null && i + 1 < args.Length) { val = args[++i]; }
                    if (val != null) o.RegKey = val.Trim();
                }
            }
            return o;
        }

        public string DesktopDirectory
        {
            get { return string.IsNullOrEmpty(DesktopDir) ? Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory) : DesktopDir; }
        }

        public string StartMenuDirectory
        {
            get { return string.IsNullOrEmpty(StartMenuDir) ? Environment.GetFolderPath(Environment.SpecialFolder.Programs) : StartMenuDir; }
        }
    }

    // ======================================================================================================== shortcut helpers
    internal static class Shortcut
    {
        private static object GetShell(out Type shellType)
        {
            shellType = Type.GetTypeFromProgID("WScript.Shell");
            if (shellType == null) throw new InvalidOperationException("WScript.Shell COM object is not available");
            return Activator.CreateInstance(shellType);
        }

        private static void SetProp(Type t, object obj, string name, object value)
        {
            t.InvokeMember(name, BindingFlags.SetProperty, null, obj, new object[] { value });
        }

        public static void Create(string lnkPath, string target, string workDir, string iconLocation, string description)
        {
            string parent = Path.GetDirectoryName(lnkPath);
            if (!string.IsNullOrEmpty(parent) && !Directory.Exists(parent)) Directory.CreateDirectory(parent);
            Type t;
            object shell = GetShell(out t);
            try
            {
                object sc = t.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, shell, new object[] { lnkPath });
                Type st = sc.GetType();
                SetProp(st, sc, "TargetPath", target);
                SetProp(st, sc, "WorkingDirectory", workDir);
                SetProp(st, sc, "IconLocation", iconLocation);
                SetProp(st, sc, "Description", description);
                SetProp(st, sc, "Arguments", "");
                st.InvokeMember("Save", BindingFlags.InvokeMethod, null, sc, null);
                Marshal.FinalReleaseComObject(sc);
            }
            finally { Marshal.FinalReleaseComObject(shell); }
            SetupLog.Log("Shortcut created: " + lnkPath + " -> " + target);
        }

        /// <summary>Returns the shortcut target path or null when it cannot be read.</summary>
        public static string ReadTarget(string lnkPath)
        {
            if (!File.Exists(lnkPath)) return null;
            try
            {
                Type t;
                object shell = GetShell(out t);
                try
                {
                    object sc = t.InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, shell, new object[] { lnkPath });
                    Type st = sc.GetType();
                    string target = Convert.ToString(st.InvokeMember("TargetPath", BindingFlags.GetProperty, null, sc, null));
                    Marshal.FinalReleaseComObject(sc);
                    return target ?? "";
                }
                finally { Marshal.FinalReleaseComObject(shell); }
            }
            catch { return null; }
        }

        /// <summary>Deletes a shortcut only when it points into allowedDir (ours). Returns true when deleted.</summary>
        public static bool DeleteIfOurs(string lnkPath, string allowedDir)
        {
            try
            {
                if (!File.Exists(lnkPath)) return false;
                string target = ReadTarget(lnkPath);
                bool ours = target == null || target.Length == 0;
                if (!ours && !string.IsNullOrEmpty(allowedDir))
                {
                    string full = Path.GetFullPath(target);
                    string dir = Path.GetFullPath(allowedDir).TrimEnd('\\') + "\\";
                    ours = full.StartsWith(dir, StringComparison.OrdinalIgnoreCase);
                }
                if (!ours)
                {
                    SetupLog.Log("Shortcut kept (points elsewhere): " + lnkPath + " -> " + target);
                    return false;
                }
                File.Delete(lnkPath);
                SetupLog.Log("Shortcut removed: " + lnkPath);
                return true;
            }
            catch (Exception ex)
            {
                SetupLog.Log("Shortcut delete failed: " + lnkPath + ": " + ex.Message);
                return false;
            }
        }
    }

    // ======================================================================================================== engine (install / uninstall)
    internal static class SetupEngine
    {
        public static string Sha256(byte[] data)
        {
            using (SHA256 sha = SHA256.Create())
            {
                byte[] h = sha.ComputeHash(data);
                StringBuilder sb = new StringBuilder(h.Length * 2);
                for (int i = 0; i < h.Length; i++) sb.Append(h[i].ToString("x2"));
                return sb.ToString();
            }
        }

        private static byte[] ReadResource(string name)
        {
            using (Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream(name))
            {
                if (s == null) throw new InvalidOperationException("Embedded resource missing: " + name);
                using (MemoryStream ms = new MemoryStream())
                {
                    byte[] buf = new byte[65536];
                    int n;
                    while ((n = s.Read(buf, 0, buf.Length)) > 0) ms.Write(buf, 0, n);
                    return ms.ToArray();
                }
            }
        }

        public static string NormalizeDir(string dir)
        {
            if (string.IsNullOrEmpty(dir) || dir.Trim().Length == 0) throw new ArgumentException("Install folder is empty");
            string full = Path.GetFullPath(dir.Trim().Trim('"'));
            if (full.Length <= 3) throw new ArgumentException("Install folder must not be a drive root: " + full);
            if (full.IndexOfAny(Path.GetInvalidPathChars()) >= 0) throw new ArgumentException("Invalid install folder: " + full);
            string win = Environment.GetFolderPath(Environment.SpecialFolder.Windows);
            if (full.TrimEnd('\\').Equals(win.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase)) throw new ArgumentException("Install folder must not be the Windows folder");
            return full.TrimEnd('\\');
        }

        public static List<int> RunningLauncherPids(string installDir)
        {
            List<int> pids = new List<int>();
            string target = Path.Combine(installDir, SetupInfo.ExeName);
            try
            {
                foreach (Process p in Process.GetProcessesByName("ExoWorldLauncher"))
                {
                    try
                    {
                        string path = p.MainModule.FileName;
                        if (string.Equals(Path.GetFullPath(path), Path.GetFullPath(target), StringComparison.OrdinalIgnoreCase)) pids.Add(p.Id);
                    }
                    catch { }
                }
            }
            catch { }
            return pids;
        }

        /// <summary>Closes launchers running from installDir. Without force only a polite close is attempted.</summary>
        public static bool CloseRunningLaunchers(string installDir, bool force)
        {
            List<int> pids = RunningLauncherPids(installDir);
            if (pids.Count == 0) return true;
            SetupLog.Log("Launcher is running from " + installDir + " (pids=" + string.Join(",", pids.ConvertAll(delegate(int v) { return v.ToString(); }).ToArray()) + "), closing (force=" + force + ")");
            foreach (int pid in pids)
            {
                try
                {
                    using (Process p = Process.GetProcessById(pid))
                    {
                        p.CloseMainWindow();
                        if (!p.WaitForExit(5000))
                        {
                            if (!force) return false;
                            p.Kill();
                            p.WaitForExit(5000);
                        }
                    }
                }
                catch { }
            }
            return RunningLauncherPids(installDir).Count == 0;
        }

        public static void Install(SetupOptions o, Action<int, string> progress, out string error)
        {
            error = null;
            try
            {
                string dir = NormalizeDir(string.IsNullOrEmpty(o.Dir) ? SetupOptions.DefaultDir : o.Dir);
                string launcherPath = Path.Combine(dir, SetupInfo.ExeName);
                string uninstallerPath = Path.Combine(dir, SetupInfo.UninstallerName);
                SetupLog.Log("Install start: dir=" + dir + " version=" + SetupInfo.Version + " silent=" + o.Silent + " desktop=" + !o.NoDesktop + " startmenu=" + !o.NoStartMenu);

                // 1. integrity of the embedded launcher
                progress(2, Ui.L("Проверка встроенных файлов…", "Checking embedded files…"));
                byte[] launcher = ReadResource(SetupInfo.ResLauncher);
                byte[] icon = ReadResource(SetupInfo.ResIcon);
                if (launcher.LongLength != EmbeddedInfo.LauncherSize)
                    throw new InvalidDataException(Ui.L("Встроенный файл лаунчера повреждён: размер " + launcher.LongLength + " вместо " + EmbeddedInfo.LauncherSize + ".", "Embedded launcher is corrupted: size " + launcher.LongLength + " instead of " + EmbeddedInfo.LauncherSize + "."));
                string sha = Sha256(launcher);
                if (!string.Equals(sha, EmbeddedInfo.LauncherSha256, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException(Ui.L("Встроенный файл лаунчера повреждён: не совпал SHA-256.", "Embedded launcher is corrupted: SHA-256 mismatch."));
                SetupLog.Log("Embedded launcher verified: size=" + launcher.LongLength + " sha256=" + sha);

                // 2. running launcher from this folder?
                if (RunningLauncherPids(dir).Count > 0)
                {
                    progress(-1, Ui.L("Закрытие запущенного лаунчера…", "Closing the running launcher…"));
                    if (!CloseRunningLaunchers(dir, o.ForceClose))
                        throw new IOException(Ui.L("ExoWorld Launcher запущен из папки установки. Закройте его и повторите установку.", "ExoWorld Launcher is running from the install folder. Close it and retry."));
                }

                // 3. create folder + free space check
                Directory.CreateDirectory(dir);
                try
                {
                    string root = Path.GetPathRoot(dir);
                    if (!string.IsNullOrEmpty(root))
                    {
                        DriveInfo di = new DriveInfo(root);
                        if (di.AvailableFreeSpace > 0 && di.AvailableFreeSpace < 16L * 1024 * 1024)
                            throw new IOException(Ui.L("Недостаточно свободного места на диске " + root + " (нужно не менее 16 МБ).", "Not enough free space on " + root + " (at least 16 MB required)."));
                    }
                }
                catch (IOException) { throw; }
                catch { }

                // 4. launcher exe (atomic-ish: temp file then replace)
                progress(25, Ui.L("Установка ExoWorldLauncher.exe…", "Installing ExoWorldLauncher.exe…"));
                string tmp = Path.Combine(dir, SetupInfo.ExeName + ".tmp");
                try
                {
                    File.WriteAllBytes(tmp, launcher);
                    if (File.Exists(launcherPath))
                    {
                        try { File.Replace(tmp, launcherPath, null, true); }
                        catch
                        {
                            try { File.Delete(launcherPath); } catch { }
                            File.Move(tmp, launcherPath);
                        }
                    }
                    else File.Move(tmp, launcherPath);
                }
                catch (Exception ex)
                {
                    try { if (File.Exists(tmp)) File.Delete(tmp); } catch { }
                    throw new IOException(Ui.L("Не удалось записать " + launcherPath + ": ", "Could not write " + launcherPath + ": ") + ex.Message);
                }
                SetupLog.Log("Launcher written: " + launcherPath + " (" + launcher.LongLength + " bytes)");

                // 5. uninstaller copy (this exe)
                progress(50, Ui.L("Установка деинсталлятора…", "Installing the uninstaller…"));
                string self = Process.GetCurrentProcess().MainModule.FileName;
                if (!string.Equals(Path.GetFullPath(self), Path.GetFullPath(uninstallerPath), StringComparison.OrdinalIgnoreCase))
                {
                    try
                    {
                        if (File.Exists(uninstallerPath)) File.Delete(uninstallerPath);
                        File.Copy(self, uninstallerPath, true);
                    }
                    catch (Exception ex)
                    {
                        throw new IOException(Ui.L("Не удалось скопировать деинсталлятор в " + uninstallerPath + ": ", "Could not copy the uninstaller to " + uninstallerPath + ": ") + ex.Message);
                    }
                }
                SetupLog.Log("Uninstaller ready: " + uninstallerPath);

                // 6. shortcuts
                progress(70, Ui.L("Создание ярлыков…", "Creating shortcuts…"));
                string iconLoc = launcherPath + ",0";
                string desc = Ui.L("ExoWorld Launcher — установка и запуск ExoWorld", "ExoWorld Launcher - install and play ExoWorld");
                if (!o.NoDesktop)
                {
                    string lnk = Path.Combine(o.DesktopDirectory, SetupInfo.ShortcutName);
                    try { Shortcut.Create(lnk, launcherPath, dir, iconLoc, desc); }
                    catch (Exception ex) { throw new IOException(Ui.L("Не удалось создать ярлык на рабочем столе: ", "Could not create the desktop shortcut: ") + ex.Message); }
                }
                else SetupLog.Log("Desktop shortcut skipped (/nodesktop)");
                if (!o.NoStartMenu)
                {
                    string lnk = Path.Combine(o.StartMenuDirectory, SetupInfo.ShortcutName);
                    try { Shortcut.Create(lnk, launcherPath, dir, iconLoc, desc); }
                    catch (Exception ex) { throw new IOException(Ui.L("Не удалось создать ярлык в меню «Пуск»: ", "Could not create the Start Menu shortcut: ") + ex.Message); }
                }
                else SetupLog.Log("Start Menu shortcut skipped (/nostartmenu)");

                // 7. per-user uninstall registry entry
                progress(88, Ui.L("Регистрация в списке программ…", "Registering in the Apps list…"));
                long sizeKb = (new FileInfo(launcherPath).Length + (File.Exists(uninstallerPath) ? new FileInfo(uninstallerPath).Length : 0) + 1023) / 1024;
                using (RegistryKey key = Registry.CurrentUser.CreateSubKey(o.RegPath))
                {
                    if (key == null) throw new IOException(Ui.L("Не удалось открыть раздел реестра HKCU\\", "Could not open registry key HKCU\\") + o.RegPath);
                    key.SetValue("DisplayName", SetupInfo.AppName, RegistryValueKind.String);
                    key.SetValue("DisplayVersion", SetupInfo.Version, RegistryValueKind.String);
                    key.SetValue("Publisher", SetupInfo.Publisher, RegistryValueKind.String);
                    key.SetValue("InstallLocation", dir, RegistryValueKind.String);
                    key.SetValue("DisplayIcon", launcherPath + ",0", RegistryValueKind.String);
                    key.SetValue("UninstallString", "\"" + uninstallerPath + "\" /uninstall", RegistryValueKind.String);
                    key.SetValue("QuietUninstallString", "\"" + uninstallerPath + "\" /uninstall /S", RegistryValueKind.String);
                    key.SetValue("EstimatedSize", (int)Math.Max(1, sizeKb), RegistryValueKind.DWord);
                    key.SetValue("NoModify", 1, RegistryValueKind.DWord);
                    key.SetValue("NoRepair", 1, RegistryValueKind.DWord);
                    key.SetValue("InstallDate", DateTime.Now.ToString("yyyyMMdd"), RegistryValueKind.String);
                    key.SetValue("URLInfoAbout", SetupInfo.Url, RegistryValueKind.String);
                    key.SetValue("Comments", Ui.L("Лаунчер, установщик и автообновление ExoWorld", "ExoWorld launcher, installer and updater"), RegistryValueKind.String);
                }
                SetupLog.Log("Registry entry written: HKCU\\" + o.RegPath);
                progress(100, Ui.L("Установка завершена", "Installation complete"));
                SetupLog.Log("INSTALL_OK dir=" + dir);
            }
            catch (Exception ex)
            {
                error = ex.Message;
                SetupLog.Log("INSTALL_FAILED " + ex.GetType().Name + ": " + ex.Message);
            }
        }

        public static string ResolveInstallLocation(SetupOptions o)
        {
            if (!string.IsNullOrEmpty(o.Dir)) return NormalizeDir(o.Dir);
            try
            {
                using (RegistryKey k = Registry.CurrentUser.OpenSubKey(o.RegPath))
                {
                    if (k != null)
                    {
                        string loc = Convert.ToString(k.GetValue("InstallLocation"));
                        if (!string.IsNullOrEmpty(loc)) return NormalizeDir(loc);
                    }
                }
            }
            catch { }
            return SetupOptions.DefaultDir;
        }

        public static void Uninstall(SetupOptions o, Action<int, string> progress, out string error)
        {
            error = null;
            try
            {
                string dir = ResolveInstallLocation(o);
                string launcherPath = Path.Combine(dir, SetupInfo.ExeName);
                string uninstallerPath = Path.Combine(dir, SetupInfo.UninstallerName);
                string self = Process.GetCurrentProcess().MainModule.FileName;
                bool selfInside = Path.GetFullPath(self).StartsWith(Path.GetFullPath(dir).TrimEnd('\\') + "\\", StringComparison.OrdinalIgnoreCase);
                SetupLog.Log("Uninstall start: dir=" + dir + " self=" + self + " selfInside=" + selfInside + " silent=" + o.Silent);

                progress(5, Ui.L("Закрытие запущенного лаунчера…", "Closing the running launcher…"));
                if (RunningLauncherPids(dir).Count > 0)
                {
                    if (!CloseRunningLaunchers(dir, o.ForceClose))
                        throw new IOException(Ui.L("ExoWorld Launcher запущен из папки установки. Закройте его и повторите удаление.", "ExoWorld Launcher is running from the install folder. Close it and retry uninstall."));
                }

                progress(25, Ui.L("Удаление ярлыков…", "Removing shortcuts…"));
                string lnkDesktop = Path.Combine(o.DesktopDirectory, SetupInfo.ShortcutName);
                string lnkStart = Path.Combine(o.StartMenuDirectory, SetupInfo.ShortcutName);
                bool removedAny = Shortcut.DeleteIfOurs(lnkDesktop, dir);
                removedAny = Shortcut.DeleteIfOurs(lnkStart, dir) || removedAny;
                // also clean shortcuts in the default locations if redirected dirs were not used
                if (!string.IsNullOrEmpty(o.DesktopDir)) Shortcut.DeleteIfOurs(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), SetupInfo.ShortcutName), dir);
                if (!string.IsNullOrEmpty(o.StartMenuDir)) Shortcut.DeleteIfOurs(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Programs), SetupInfo.ShortcutName), dir);

                progress(45, Ui.L("Удаление записи из списка программ…", "Removing the Apps list entry…"));
                try { Registry.CurrentUser.DeleteSubKeyTree(o.RegPath, false); SetupLog.Log("Registry key removed: HKCU\\" + o.RegPath); }
                catch (Exception ex) { SetupLog.Log("Registry key delete failed: " + ex.Message); }

                progress(65, Ui.L("Удаление файлов…", "Removing files…"));
                if (Directory.Exists(dir))
                {
                    if (selfInside)
                    {
                        // the running exe (Uninstall.exe) cannot delete itself: remove everything else now, schedule the rest
                        foreach (string f in Directory.GetFiles(dir))
                        {
                            if (string.Equals(Path.GetFullPath(f), Path.GetFullPath(self), StringComparison.OrdinalIgnoreCase)) continue;
                            try { File.Delete(f); } catch { }
                        }
                    }
                    else
                    {
                        try { Directory.Delete(dir, true); }
                        catch (Exception ex) { throw new IOException(Ui.L("Не удалось удалить папку " + dir + ": ", "Could not remove folder " + dir + ": ") + ex.Message); }
                    }
                }
                progress(85, Ui.L("Завершение удаления…", "Finishing uninstall…"));
                if (selfInside && Directory.Exists(dir))
                {
                    // self-delete: wait a little, then remove the folder (retry a few times in case a handle is still closing)
                    string cmd = "/c ping -n 3 127.0.0.1 >nul & rd /s /q \"" + dir + "\" & if exist \"" + dir + "\" (ping -n 3 127.0.0.1 >nul & rd /s /q \"" + dir + "\")";
                    ProcessStartInfo psi = new ProcessStartInfo("cmd.exe", cmd);
                    psi.CreateNoWindow = true;
                    psi.UseShellExecute = false;
                    psi.WorkingDirectory = Path.GetTempPath();
                    Process.Start(psi);
                    SetupLog.Log("Self-delete scheduled for " + dir);
                }
                progress(100, Ui.L("ExoWorld Launcher удалён", "ExoWorld Launcher removed"));
                SetupLog.Log("UNINSTALL_OK dir=" + dir);
            }
            catch (Exception ex)
            {
                error = ex.Message;
                SetupLog.Log("UNINSTALL_FAILED " + ex.GetType().Name + ": " + ex.Message);
            }
        }
    }

    // ======================================================================================================== UI helpers
    internal static class Ui
    {
        public static bool En;
        public static float Scale = 1f;
        public static readonly Color Bg = Color.FromArgb(11, 15, 20);
        public static readonly Color Card = Color.FromArgb(21, 27, 35);
        public static readonly Color Card2 = Color.FromArgb(15, 20, 27);
        public static readonly Color CardBorder = Color.FromArgb(38, 50, 64);
        public static readonly Color Accent = Color.FromArgb(255, 122, 26);
        public static readonly Color AccentHi = Color.FromArgb(255, 154, 72);
        public static readonly Color TextMain = Color.FromArgb(242, 245, 248);
        public static readonly Color TextDim = Color.FromArgb(139, 152, 168);
        public static readonly Color TextMute = Color.FromArgb(96, 110, 128);
        public static readonly Color Green = Color.FromArgb(56, 210, 122);
        public static readonly Color Red = Color.FromArgb(255, 96, 96);
        public static readonly Color Yellow = Color.FromArgb(255, 196, 64);

        public static string L(string ru, string en) { return En ? en : ru; }
        public static int Px(float designPx) { return (int)Math.Round(designPx * Scale); }
        public static Font F(float px, FontStyle style) { return new Font("Segoe UI", px, style, GraphicsUnit.Pixel); }

        public static Color A(Color c, int alpha)
        {
            if (alpha < 0) alpha = 0;
            if (alpha > 255) alpha = 255;
            return Color.FromArgb(alpha, c.R, c.G, c.B);
        }

        public static Color Blend(Color a, Color b, float t)
        {
            if (t < 0f) t = 0f;
            if (t > 1f) t = 1f;
            return Color.FromArgb((int)Math.Round(a.R + (b.R - a.R) * t), (int)Math.Round(a.G + (b.G - a.G) * t), (int)Math.Round(a.B + (b.B - a.B) * t));
        }

        public static GraphicsPath RoundRect(RectangleF r, float radius)
        {
            GraphicsPath gp = new GraphicsPath();
            float d = radius * 2f;
            if (d > r.Width) d = r.Width;
            if (d > r.Height) d = r.Height;
            if (d <= 0.01f) { gp.AddRectangle(r); return gp; }
            gp.AddArc(r.X, r.Y, d, d, 180, 90);
            gp.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            gp.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            gp.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            gp.CloseFigure();
            return gp;
        }

        public static void FillRound(Graphics g, RectangleF r, float radius, Color fill)
        {
            using (GraphicsPath gp = RoundRect(r, radius))
            using (SolidBrush b = new SolidBrush(fill)) g.FillPath(b, gp);
        }

        public static void FillRound(Graphics g, RectangleF r, float radius, Color fill, Color border, float borderWidth)
        {
            using (GraphicsPath gp = RoundRect(r, radius))
            {
                using (SolidBrush b = new SolidBrush(fill)) g.FillPath(b, gp);
                if (borderWidth > 0f) { using (Pen p = new Pen(border, borderWidth)) g.DrawPath(p, gp); }
            }
        }

        public static void Text(Graphics g, string text, Font f, Color c, float x, float y, float w, float h, StringAlignment hAlign, StringAlignment vAlign, bool wrap, bool ellipsis)
        {
            if (string.IsNullOrEmpty(text)) return;
            using (SolidBrush b = new SolidBrush(c))
            using (StringFormat sf = new StringFormat(StringFormat.GenericTypographic))
            {
                sf.Alignment = hAlign;
                sf.LineAlignment = vAlign;
                if (wrap) { if (ellipsis) sf.Trimming = StringTrimming.EllipsisCharacter; }
                else { sf.FormatFlags |= StringFormatFlags.NoWrap; sf.Trimming = ellipsis ? StringTrimming.EllipsisCharacter : StringTrimming.None; }
                g.DrawString(text, f, b, new RectangleF(x, y, w, h), sf);
            }
        }

        public static SizeF Measure(Graphics g, string text, Font f)
        {
            if (string.IsNullOrEmpty(text)) return SizeF.Empty;
            using (StringFormat sf = new StringFormat(StringFormat.GenericTypographic)) { sf.FormatFlags |= StringFormatFlags.NoWrap; return g.MeasureString(text, f, 10000, sf); }
        }

        public static void Glyph(Graphics g, string kind, float cx, float cy, float size, Color col)
        {
            float r = size / 2f;
            using (Pen p = new Pen(col, Math.Max(1.6f, size * 0.13f)))
            {
                p.StartCap = LineCap.Round; p.EndCap = LineCap.Round; p.LineJoin = LineJoin.Round;
                using (SolidBrush b = new SolidBrush(col))
                {
                    if (kind == "check")
                        g.DrawLines(p, new PointF[] { new PointF(cx - r * 0.8f, cy + r * 0.05f), new PointF(cx - r * 0.2f, cy + r * 0.65f), new PointF(cx + r * 0.85f, cy - r * 0.6f) });
                    else if (kind == "x")
                    {
                        g.DrawLine(p, cx - r * 0.7f, cy - r * 0.7f, cx + r * 0.7f, cy + r * 0.7f);
                        g.DrawLine(p, cx + r * 0.7f, cy - r * 0.7f, cx - r * 0.7f, cy + r * 0.7f);
                    }
                    else if (kind == "minus") g.DrawLine(p, cx - r * 0.75f, cy, cx + r * 0.75f, cy);
                    else if (kind == "down")
                    {
                        g.DrawLine(p, cx, cy - r * 0.9f, cx, cy + r * 0.35f);
                        g.DrawLines(p, new PointF[] { new PointF(cx - r * 0.6f, cy - r * 0.15f), new PointF(cx, cy + r * 0.45f), new PointF(cx + r * 0.6f, cy - r * 0.15f) });
                        g.DrawLine(p, cx - r * 0.85f, cy + r * 0.9f, cx + r * 0.85f, cy + r * 0.9f);
                    }
                    else if (kind == "folder")
                    {
                        g.DrawLines(p, new PointF[] { new PointF(cx - r * 0.9f, cy - r * 0.55f), new PointF(cx - r * 0.25f, cy - r * 0.55f), new PointF(cx - r * 0.05f, cy - r * 0.25f), new PointF(cx + r * 0.9f, cy - r * 0.25f) });
                        g.DrawRectangle(p, cx - r * 0.9f, cy - r * 0.25f, r * 1.8f, r * 0.95f);
                    }
                }
            }
        }

        public static void Logo(Graphics g, RectangleF r)
        {
            FillRound(g, r, r.Width * 0.26f, Color.FromArgb(24, 31, 41), Color.FromArgb(46, 60, 78), 1f);
            float s = r.Width * 0.62f, cx = r.X + r.Width / 2f, cy = r.Y + r.Height / 2f, pr = s * 0.36f;
            using (Pen ring = new Pen(Color.FromArgb(200, 255, 150, 70), Math.Max(1.3f, s * 0.08f)))
                g.DrawEllipse(ring, cx - s * 0.6f, cy - s * 0.2f, s * 1.2f, s * 0.4f);
            using (GraphicsPath pc = new GraphicsPath())
            {
                pc.AddEllipse(cx - pr, cy - pr, pr * 2f, pr * 2f);
                using (LinearGradientBrush pg = new LinearGradientBrush(new RectangleF(cx - pr, cy - pr, pr * 2f, pr * 2f), Color.FromArgb(255, 168, 82), Color.FromArgb(214, 84, 12), 55f)) g.FillPath(pg, pc);
            }
        }

        public static void Planet(Graphics g, float cx, float cy, float rad)
        {
            GraphicsState outer = g.Save();
            g.TranslateTransform(cx, cy);
            GraphicsState st = g.Save();
            g.RotateTransform(-20f);
            using (Pen ringBack = new Pen(Color.FromArgb(110, 255, 140, 56), Math.Max(1.6f, rad * 0.09f))) g.DrawArc(ringBack, -rad * 1.72f, -rad * 0.54f, rad * 3.44f, rad * 1.08f, 180f, 180f);
            g.Restore(st);
            using (GraphicsPath pc = new GraphicsPath())
            {
                pc.AddEllipse(-rad, -rad, rad * 2f, rad * 2f);
                using (LinearGradientBrush pg = new LinearGradientBrush(new RectangleF(-rad, -rad, rad * 2f, rad * 2f), Color.FromArgb(255, 182, 98), Color.FromArgb(184, 66, 10), 52f)) g.FillPath(pg, pc);
                GraphicsState sc = g.Save();
                g.SetClip(pc, CombineMode.Intersect);
                using (SolidBrush b1 = new SolidBrush(Color.FromArgb(42, 255, 232, 204))) g.FillEllipse(b1, -rad * 1.4f, -rad * 0.62f, rad * 2.8f, rad * 0.32f);
                using (SolidBrush b2 = new SolidBrush(Color.FromArgb(36, 90, 30, 8))) g.FillEllipse(b2, -rad * 1.0f, rad * 0.04f, rad * 2.6f, rad * 0.36f);
                using (LinearGradientBrush sh = new LinearGradientBrush(new RectangleF(-rad, -rad, rad * 2f, rad * 2f), Color.FromArgb(0, 8, 4, 2), Color.FromArgb(165, 8, 4, 2), 42f)) g.FillRectangle(sh, -rad, -rad, rad * 2f, rad * 2f);
                g.Restore(sc);
                using (Pen rim = new Pen(Color.FromArgb(130, 255, 214, 168), 1.1f)) g.DrawPath(rim, pc);
            }
            st = g.Save();
            g.RotateTransform(-20f);
            using (Pen ringFront = new Pen(Color.FromArgb(235, 255, 176, 104), Math.Max(1.6f, rad * 0.09f))) g.DrawArc(ringFront, -rad * 1.72f, -rad * 0.54f, rad * 3.44f, rad * 1.08f, 8f, 164f);
            g.Restore(st);
            using (SolidBrush moon = new SolidBrush(Color.FromArgb(235, 255, 228, 194))) g.FillEllipse(moon, rad * 1.06f, -rad * 1.3f, rad * 0.22f, rad * 0.22f);
            g.Restore(outer);
        }
    }

    // ======================================================================================================== flat button
    internal sealed class FlatBtn : Button
    {
        public bool Primary;
        public bool Danger;
        public float Radius = 10f;
        public float FontPx = 12.5f;
        public string GlyphKind = "";
        private float hoverT;
        private bool hover, pressed;
        private System.Windows.Forms.Timer _anim;

        public FlatBtn()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            FlatStyle = FlatStyle.Flat;
            FlatAppearance.BorderSize = 0;
            BackColor = Color.FromArgb(19, 25, 33);
            Cursor = Cursors.Hand;
            TabStop = false;
            _anim = new System.Windows.Forms.Timer();
            _anim.Interval = 15;
            _anim.Tick += delegate
            {
                float target = (hover && Enabled) ? 1f : 0f;
                if (hoverT < target) hoverT = Math.Min(target, hoverT + 0.14f);
                else if (hoverT > target) hoverT = Math.Max(target, hoverT - 0.14f);
                Invalidate();
                if (Math.Abs(hoverT - target) < 0.001f) _anim.Stop();
            };
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing && _anim != null) { try { _anim.Stop(); _anim.Dispose(); } catch { } _anim = null; }
            base.Dispose(disposing);
        }

        protected override void OnMouseEnter(EventArgs e) { hover = true; _anim.Start(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hover = false; pressed = false; _anim.Start(); base.OnMouseLeave(e); }
        protected override void OnMouseDown(MouseEventArgs mevent) { pressed = true; Invalidate(); base.OnMouseDown(mevent); }
        protected override void OnMouseUp(MouseEventArgs mevent) { pressed = false; Invalidate(); base.OnMouseUp(mevent); }
        protected override void OnEnabledChanged(EventArgs e) { if (!Enabled) pressed = false; Invalidate(); base.OnEnabledChanged(e); }

        protected override void OnPaint(PaintEventArgs pevent)
        {
            Graphics g = pevent.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
            g.Clear(BackColor);
            g.Clear(BackColor);
            g.ScaleTransform(Ui.Scale, Ui.Scale);
            float w = Width / Ui.Scale, h = Height / Ui.Scale;
            float t = hoverT, pr = (pressed && Enabled) ? 1f : 0f;
            Color top, bot, border, textCol;
            if (!Enabled)
            {
                top = bot = Primary ? Color.FromArgb(74, 54, 38) : Color.FromArgb(24, 30, 39);
                border = Ui.CardBorder; textCol = Color.FromArgb(120, 130, 142);
            }
            else if (Primary)
            {
                top = Ui.Blend(Ui.Blend(Color.FromArgb(255, 140, 52), Color.FromArgb(255, 162, 84), t), Color.FromArgb(232, 102, 18), pr);
                bot = Ui.Blend(Ui.Blend(Color.FromArgb(255, 112, 20), Color.FromArgb(255, 130, 38), t), Color.FromArgb(204, 82, 10), pr);
                border = Ui.Blend(Color.FromArgb(255, 168, 100), Color.FromArgb(255, 200, 150), t);
                textCol = Color.FromArgb(24, 14, 6);
            }
            else if (Danger)
            {
                top = bot = Ui.Blend(Color.FromArgb(46, 25, 27), Color.FromArgb(72, 34, 36), t);
                top = Ui.Blend(top, Color.FromArgb(120, 48, 50), pr);
                border = Ui.Blend(Color.FromArgb(84, 44, 46), Color.FromArgb(170, 72, 74), Math.Max(t, pr));
                textCol = Color.FromArgb(255, 190, 190);
            }
            else
            {
                top = bot = Ui.Blend(Color.FromArgb(28, 37, 49), Color.FromArgb(40, 53, 70), t);
                top = Ui.Blend(top, Color.FromArgb(22, 30, 40), pr);
                border = Ui.Blend(Color.FromArgb(48, 63, 82), Color.FromArgb(88, 112, 142), Math.Max(t, pr));
                textCol = Ui.TextMain;
            }
            RectangleF r = new RectangleF(0.5f, 0.5f, w - 1f, h - 1f);
            using (GraphicsPath gp = Ui.RoundRect(r, Radius))
            {
                if (top == bot) { using (SolidBrush b = new SolidBrush(top)) g.FillPath(b, gp); }
                else { using (LinearGradientBrush lg = new LinearGradientBrush(new RectangleF(0, 0, w, h + 1f), top, bot, 90f)) g.FillPath(lg, gp); }
                using (Pen p = new Pen(border, 1f)) g.DrawPath(p, gp);
            }
            using (Font f = Ui.F(FontPx, FontStyle.Bold))
            using (StringFormat sf = new StringFormat(StringFormat.GenericTypographic))
            {
                sf.FormatFlags |= StringFormatFlags.NoWrap;
                sf.Trimming = StringTrimming.EllipsisCharacter;
                string txt = Text ?? "";
                SizeF ts = g.MeasureString(txt, f, 10000, sf);
                float glyphW = string.IsNullOrEmpty(GlyphKind) ? 0f : 18f + 8f;
                float total = ts.Width + glyphW;
                float maxW = w - 24f;
                if (total > maxW) { ts.Width = Math.Max(10f, maxW - glyphW); total = ts.Width + glyphW; }
                float x0 = (w - total) / 2f, cy = h / 2f + pr;
                if (!string.IsNullOrEmpty(GlyphKind)) Ui.Glyph(g, GlyphKind, x0 + 9f, cy, 16f, textCol);
                using (SolidBrush tb = new SolidBrush(textCol))
                {
                    sf.LineAlignment = StringAlignment.Center;
                    sf.Alignment = StringAlignment.Near;
                    g.DrawString(txt, f, tb, new RectangleF(x0 + glyphW, pr, ts.Width + 2f, h), sf);
                }
            }
        }
    }

    // ======================================================================================================== setup window
    internal sealed class SetupForm : Form
    {
        private const int WM_NCLBUTTONDOWN = 0xA1;
        private const int HTCAPTION = 2;
        [DllImport("user32.dll")] private static extern bool ReleaseCapture();
        [DllImport("user32.dll")] private static extern IntPtr SendMessage(IntPtr hWnd, int msg, int wParam, int lParam);

        private const float DW = 680f, DH = 460f;
        private SetupOptions _opt;
        private string _page; // install | progress | done | error | confirm_uninstall | uninstalled
        private readonly bool _uninstallMode;
        private string _dir;
        private string _status = "";
        private int _percent;
        private string _error = "";
        private bool _busy;
        private float _fade;
        private string _hover = "";
        private RectangleF _rcClose;

        private TextBox _txtDir;
        private CheckBox _chkDesktop, _chkStartMenu, _chkLaunch;
        private FlatBtn _btnPrimary, _btnSecondary, _btnBrowse;

        private Font fTitle, fSub, fIntro, fLabel, fSmall, fVal, fBig, fErr, fTiny;

        public SetupForm(SetupOptions opt)
        {
            _opt = opt;
            _uninstallMode = opt.Uninstall;
            _page = _uninstallMode ? "confirm_uninstall" : "install";
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.CenterScreen;
            AutoScaleMode = AutoScaleMode.None;
            ClientSize = new Size(Ui.Px(DW), Ui.Px(DH));
            BackColor = Ui.Bg;
            DoubleBuffered = true;
            Text = Ui.L("Установка ExoWorld Launcher", "ExoWorld Launcher Setup");
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            fTitle = Ui.F(26f, FontStyle.Bold);
            fSub = Ui.F(10.5f, FontStyle.Bold);
            fIntro = Ui.F(11.5f, FontStyle.Regular);
            fLabel = Ui.F(9f, FontStyle.Bold);
            fSmall = Ui.F(10.5f, FontStyle.Regular);
            fVal = Ui.F(13f, FontStyle.Bold);
            fBig = Ui.F(19f, FontStyle.Bold);
            fErr = Ui.F(11f, FontStyle.Regular);
            fTiny = Ui.F(9.2f, FontStyle.Regular);

            _dir = _uninstallMode ? SafeResolveDir(opt) : (string.IsNullOrEmpty(opt.Dir) ? SetupOptions.DefaultDir : opt.Dir);

            _txtDir = new TextBox();
            _txtDir.BorderStyle = BorderStyle.FixedSingle;
            _txtDir.BackColor = Ui.Card2;
            _txtDir.ForeColor = Ui.TextMain;
            _txtDir.Font = new Font("Segoe UI", Ui.Px(11.5f), FontStyle.Regular, GraphicsUnit.Pixel);
            _txtDir.Text = _dir;
            _txtDir.TextChanged += delegate { _dir = _txtDir.Text; };
            Controls.Add(_txtDir);

            _chkDesktop = MakeCheck(Ui.L("Создать ярлык на рабочем столе", "Create a desktop shortcut"), !opt.NoDesktop, new Point(Ui.Px(32f), Ui.Px(244f)));
            _chkStartMenu = MakeCheck(Ui.L("Создать ярлык в меню «Пуск»", "Create a Start Menu shortcut"), !opt.NoStartMenu, new Point(Ui.Px(32f), Ui.Px(272f)));
            _chkLaunch = MakeCheck(Ui.L("Запустить ExoWorld Launcher после установки", "Launch ExoWorld Launcher after installation"), !opt.NoLaunch, new Point(Ui.Px(32f), Ui.Px(300f)));

            _btnBrowse = MakeBtn(Ui.L("Обзор…", "Browse…"), false, 10.2f, "folder");
            _btnBrowse.Radius = 8f;
            _btnBrowse.BackColor = Color.FromArgb(26, 33, 44);
            _btnBrowse.Click += delegate { OnBrowse(); };
            _btnPrimary = MakeBtn(Ui.L("Установить", "Install"), true, 13f, "");
            _btnPrimary.Click += delegate { OnPrimary(); };
            _btnSecondary = MakeBtn(Ui.L("Отмена", "Cancel"), false, 12f, "");
            _btnSecondary.Click += delegate { OnSecondary(); };

            _rcClose = new RectangleF(DW - 46f, 8f, 34f, 28f);
            Shown += delegate
            {
                try { Opacity = 0.0; _fade = 0f; } catch { }
                System.Windows.Forms.Timer t = new System.Windows.Forms.Timer();
                t.Interval = 25;
                t.Tick += delegate
                {
                    _fade += 0.16f;
                    try { Opacity = Math.Min(1.0, _fade); } catch { }
                    if (_fade >= 1f) { t.Stop(); t.Dispose(); }
                };
                t.Start();
            };
            KeyPreview = true;
            KeyDown += delegate(object s, KeyEventArgs e) { if (e.KeyCode == Keys.Escape && !_busy) Close(); };
            LayoutControls();
            ApplyPageVisibility();
        }

        private static string SafeResolveDir(SetupOptions opt)
        {
            try { return SetupEngine.ResolveInstallLocation(opt); } catch { return SetupOptions.DefaultDir; }
        }

        private CheckBox MakeCheck(string text, bool isChecked, Point location)
        {
            CheckBox c = new CheckBox();
            c.Text = text;
            c.AutoSize = true;
            c.Checked = isChecked;
            c.Location = location;
            c.ForeColor = Ui.TextMain;
            c.BackColor = Ui.Card;
            c.Font = new Font("Segoe UI", Ui.Px(11f), FontStyle.Regular, GraphicsUnit.Pixel);
            c.TabStop = false;
            Controls.Add(c);
            return c;
        }

        private FlatBtn MakeBtn(string text, bool primary, float fontPx, string glyph)
        {
            FlatBtn b = new FlatBtn();
            b.Text = text;
            b.Primary = primary;
            b.FontPx = fontPx;
            b.GlyphKind = glyph;
            Controls.Add(b);
            return b;
        }

        private void LayoutControls()
        {
            _btnPrimary.Bounds = new Rectangle(Ui.Px(DW - 32f - 180f), Ui.Px(DH - 74f), Ui.Px(180f), Ui.Px(44f));
            _btnSecondary.Bounds = new Rectangle(Ui.Px(DW - 32f - 180f - 12f - 140f), Ui.Px(DH - 74f), Ui.Px(140f), Ui.Px(44f));
            _btnBrowse.Bounds = new Rectangle(Ui.Px(DW - 32f - 104f), Ui.Px(199f), Ui.Px(104f), Ui.Px(30f));
            _txtDir.Bounds = new Rectangle(Ui.Px(32f), Ui.Px(200f), Ui.Px(DW - 32f - 32f - 104f - 12f), Ui.Px(28f));
        }

        private void ApplyPageVisibility()
        {
            bool install = _page == "install";
            _txtDir.Visible = install;
            _btnBrowse.Visible = install;
            _chkDesktop.Visible = install;
            _chkStartMenu.Visible = install;
            _chkLaunch.Visible = install || (_page == "done" && !_uninstallMode);
            _chkLaunch.Location = new Point(Ui.Px(32f), Ui.Px(install ? 300f : 304f));
            if (_page == "install")
            {
                _chkLaunch.Text = Ui.L("Запустить ExoWorld Launcher после установки", "Launch ExoWorld Launcher after installation");
                _chkLaunch.BackColor = Ui.Card;
            }
            else if (_page == "done" && !_uninstallMode)
            {
                _chkLaunch.Text = Ui.L("Запустить ExoWorld Launcher", "Launch ExoWorld Launcher");
                _chkLaunch.BackColor = Color.FromArgb(18, 25, 34);
            }
            bool two = _page == "install" || _page == "confirm_uninstall" || _page == "done" || _page == "error";
            _btnPrimary.Visible = _page != "progress" && _page != "uninstalling";
            _btnSecondary.Visible = two;
            _btnPrimary.Primary = !(_page == "confirm_uninstall");
            _btnPrimary.Danger = _page == "confirm_uninstall";
            _btnPrimary.Enabled = !_busy;
            _btnSecondary.Enabled = !_busy;
            if (_page == "install") { _btnPrimary.Text = Ui.L("Установить", "Install"); _btnSecondary.Text = Ui.L("Отмена", "Cancel"); }
            else if (_page == "confirm_uninstall") { _btnPrimary.Text = Ui.L("Удалить", "Uninstall"); _btnSecondary.Text = Ui.L("Отмена", "Cancel"); }
            else if (_page == "done") { _btnPrimary.Text = Ui.L("Готово", "Finish"); _btnSecondary.Text = Ui.L("Открыть папку", "Open folder"); }
            else if (_page == "uninstalled") { _btnPrimary.Text = Ui.L("Готово", "Finish"); }
            else if (_page == "error") { _btnPrimary.Text = _uninstallMode ? Ui.L("Повторить", "Retry") : Ui.L("Повторить", "Retry"); _btnSecondary.Text = Ui.L("Закрыть", "Close"); }
            _btnPrimary.GlyphKind = _page == "done" || _page == "uninstalled" ? "check" : (_page == "confirm_uninstall" ? "" : (_uninstallMode ? "" : "down"));
            Invalidate();
        }

        private void OnBrowse()
        {
            using (FolderBrowserDialog d = new FolderBrowserDialog())
            {
                d.Description = Ui.L("Выберите папку для установки ExoWorld Launcher", "Choose the folder to install ExoWorld Launcher into");
                d.ShowNewFolderButton = true;
                try { if (Directory.Exists(_txtDir.Text)) d.SelectedPath = _txtDir.Text; } catch { }
                if (d.ShowDialog(this) == DialogResult.OK && !string.IsNullOrEmpty(d.SelectedPath))
                {
                    string sel = d.SelectedPath;
                    if (!sel.TrimEnd('\\').EndsWith("ExoWorld Launcher", StringComparison.OrdinalIgnoreCase)) sel = Path.Combine(sel, "ExoWorld Launcher");
                    _txtDir.Text = sel;
                }
            }
        }

        private void OnPrimary()
        {
            if (_busy) return;
            if (_page == "install") StartInstall();
            else if (_page == "confirm_uninstall") StartUninstall();
            else if (_page == "error") { _page = _uninstallMode ? "confirm_uninstall" : "install"; ApplyPageVisibility(); }
            else if (_page == "done") { FinishAndMaybeLaunch(); }
            else if (_page == "uninstalled") { Close(); }
        }

        private void OnSecondary()
        {
            if (_busy) return;
            if (_page == "install" || _page == "confirm_uninstall" || _page == "error") { Close(); return; }
            if (_page == "done")
            {
                try { Process.Start("explorer.exe", "\"" + _dir + "\""); } catch { }
                Close();
            }
        }

        private void StartInstall()
        {
            SetupOptions o = SetupOptions.Parse(new string[0]);
            o.Dir = _dir;
            o.DesktopDir = _opt.DesktopDir; o.StartMenuDir = _opt.StartMenuDir; o.RegKey = _opt.RegKey;
            o.NoDesktop = !_chkDesktop.Checked; o.NoStartMenu = !_chkStartMenu.Checked; o.NoLaunch = !_chkLaunch.Checked;
            o.Launch = _chkLaunch.Checked;
            o.ForceClose = _opt.ForceClose;
            try { o.Dir = SetupEngine.NormalizeDir(o.Dir); }
            catch (Exception ex)
            {
                _page = "error"; _error = ex.Message; ApplyPageVisibility(); return;
            }
            _dir = o.Dir;
            try
            {
                if (SetupEngine.RunningLauncherPids(o.Dir).Count > 0 && !o.ForceClose)
                {
                    DialogResult r = MessageBox.Show(this, Ui.L("ExoWorld Launcher уже запущен из этой папки.\nЗакрыть его и продолжить установку?", "ExoWorld Launcher is running from this folder.\nClose it and continue the installation?"), "ExoWorld Launcher Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Question);
                    if (r != DialogResult.Yes) return;
                    o.ForceClose = true;
                }
            }
            catch { }
            _opt = o;
            _page = "progress";
            _percent = 0;
            _status = Ui.L("Подготовка…", "Preparing…");
            _busy = true;
            ApplyPageVisibility();
            Thread t = new Thread(delegate()
            {
                string err;
                try { SetupEngine.Install(o, ReportProgress, out err); }
                catch (Exception ex) { err = ex.Message; }
                try
                {
                    BeginInvoke((MethodInvoker)delegate
                    {
                        _busy = false;
                        if (err == null) { _page = "done"; _percent = 100; }
                        else { _page = "error"; _error = err; }
                        ApplyPageVisibility();
                    });
                }
                catch { }
            });
            t.IsBackground = true;
            t.Start();
        }

        private void StartUninstall()
        {
            SetupOptions o = SetupOptions.Parse(new string[0]);
            o.Dir = _dir;
            o.DesktopDir = _opt.DesktopDir; o.StartMenuDir = _opt.StartMenuDir; o.RegKey = _opt.RegKey;
            o.ForceClose = _opt.ForceClose;
            try
            {
                if (SetupEngine.RunningLauncherPids(_dir).Count > 0 && !o.ForceClose)
                {
                    DialogResult r = MessageBox.Show(this, Ui.L("ExoWorld Launcher запущен.\nЗакрыть его и продолжить удаление?", "ExoWorld Launcher is running.\nClose it and continue uninstalling?"), "ExoWorld Launcher Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Question);
                    if (r != DialogResult.Yes) return;
                    o.ForceClose = true;
                }
            }
            catch { }
            _page = "uninstalling";
            _percent = 0;
            _status = Ui.L("Удаление…", "Uninstalling…");
            _busy = true;
            ApplyPageVisibility();
            Thread t = new Thread(delegate()
            {
                string err;
                try { SetupEngine.Uninstall(o, ReportProgress, out err); }
                catch (Exception ex) { err = ex.Message; }
                try
                {
                    BeginInvoke((MethodInvoker)delegate
                    {
                        _busy = false;
                        if (err == null) _page = "uninstalled";
                        else { _page = "error"; _error = err; }
                        ApplyPageVisibility();
                    });
                }
                catch { }
            });
            t.IsBackground = true;
            t.Start();
        }

        private void ReportProgress(int percent, string text)
        {
            try
            {
                if (!IsHandleCreated) return;
                BeginInvoke((MethodInvoker)delegate
                {
                    if (percent >= 0) _percent = percent;
                    _status = text;
                    Invalidate();
                });
            }
            catch { }
        }

        private void FinishAndMaybeLaunch()
        {
            if (!_uninstallMode && _chkLaunch.Checked)
            {
                try
                {
                    string exe = Path.Combine(_dir, SetupInfo.ExeName);
                    ProcessStartInfo psi = new ProcessStartInfo(exe);
                    psi.WorkingDirectory = _dir;
                    psi.UseShellExecute = true;
                    Process.Start(psi);
                }
                catch (Exception ex)
                {
                    MessageBox.Show(this, Ui.L("Не удалось запустить ExoWorld Launcher: ", "Could not start ExoWorld Launcher: ") + ex.Message, "ExoWorld Launcher Setup", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                }
            }
            Close();
        }

        // ---- window chrome
        protected override void OnResize(EventArgs e)
        {
            base.OnResize(e);
            try { using (GraphicsPath gp = Ui.RoundRect(new RectangleF(0, 0, Width, Height), 13f * Ui.Scale)) Region = new Region(gp); } catch { }
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            float x = e.X / Ui.Scale, y = e.Y / Ui.Scale;
            string h = _rcClose.Contains(x, y) ? "close" : "";
            if (h != _hover) { _hover = h; Invalidate(); }
        }

        protected override void OnMouseLeave(EventArgs e) { base.OnMouseLeave(e); if (_hover != "") { _hover = ""; Invalidate(); } }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            if (e.Button != MouseButtons.Left) return;
            float x = e.X / Ui.Scale, y = e.Y / Ui.Scale;
            if (_rcClose.Contains(x, y)) { if (!_busy) Close(); return; }
            if (y < 44f)
            {
                ReleaseCapture();
                SendMessage(Handle, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            }
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if (_busy && e.CloseReason == CloseReason.UserClosing) { e.Cancel = true; return; }
            base.OnFormClosing(e);
        }

        // ---- painting
        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
            g.ScaleTransform(Ui.Scale, Ui.Scale);
            float w = ClientSize.Width / Ui.Scale, h = ClientSize.Height / Ui.Scale;
            int tick = Environment.TickCount & 0x7fffffff;

            using (LinearGradientBrush lg = new LinearGradientBrush(new RectangleF(0, 0, w + 1f, h + 1f), Color.FromArgb(13, 18, 26), Color.FromArgb(7, 10, 15), 90f)) g.FillRectangle(lg, 0, 0, w, h);
            using (GraphicsPath gp = new GraphicsPath())
            {
                gp.AddEllipse(-220f, -250f, 640f, 480f);
                using (PathGradientBrush pg = new PathGradientBrush(gp))
                {
                    pg.CenterColor = Color.FromArgb(52, 255, 122, 26);
                    pg.SurroundColors = new Color[] { Color.FromArgb(0, 255, 122, 26) };
                    g.FillPath(pg, gp);
                }
            }
            using (GraphicsPath gp = new GraphicsPath())
            {
                gp.AddEllipse(w - 330f, -170f, 480f, 360f);
                using (PathGradientBrush pg = new PathGradientBrush(gp))
                {
                    pg.CenterColor = Color.FromArgb(32, 56, 120, 220);
                    pg.SurroundColors = new Color[] { Color.FromArgb(0, 56, 120, 220) };
                    g.FillPath(pg, gp);
                }
            }

            // title bar
            Ui.Logo(g, new RectangleF(20f, 9f, 26f, 26f));
            Ui.Text(g, "ExoWorld Launcher Setup", Ui.F(12.5f, FontStyle.Bold), Ui.TextMain, 54f, 9f, 320f, 26f, StringAlignment.Near, StringAlignment.Center, false, false);
            if (_hover == "close") Ui.FillRound(g, new RectangleF(_rcClose.X, _rcClose.Y, _rcClose.Width, _rcClose.Height), 8f, Color.FromArgb(196, 43, 28));
            Ui.Glyph(g, "x", _rcClose.X + _rcClose.Width / 2f, _rcClose.Y + _rcClose.Height / 2f, 14f, _hover == "close" ? Color.White : Ui.TextDim);

            // hero
            Ui.Planet(g, w - 78f, 72f, 30f);
            Ui.Text(g, "EXO", fTitle, Ui.TextMain, 32f, 48f, 120f, 38f, StringAlignment.Near, StringAlignment.Center, false, false);
            float wexo = Ui.Measure(g, "EXO", fTitle).Width;
            Ui.Text(g, "WORLD", fTitle, Ui.Accent, 32f + wexo + 1f, 48f, 180f, 38f, StringAlignment.Near, StringAlignment.Center, false, false);
            string sub = _uninstallMode
                ? Ui.L("УДАЛЕНИЕ ЛАУНЧЕРА  ·  v" + SetupInfo.Version, "LAUNCHER UNINSTALL  ·  v" + SetupInfo.Version)
                : Ui.L("УСТАНОВКА ЛАУНЧЕРА  ·  v" + SetupInfo.Version, "LAUNCHER SETUP  ·  v" + SetupInfo.Version);
            Ui.Text(g, sub, fSub, Ui.TextDim, 33f, 86f, 420f, 18f, StringAlignment.Near, StringAlignment.Center, false, false);

            // content panel
            RectangleF card = new RectangleF(24f, 118f, w - 48f, h - 118f - 82f);
            using (GraphicsPath sh = Ui.RoundRect(new RectangleF(card.X + 1f, card.Y + 3f, card.Width - 2f, card.Height), 14f))
            using (SolidBrush sb = new SolidBrush(Color.FromArgb(70, 0, 0, 0))) g.FillPath(sb, sh);
            using (GraphicsPath gp = Ui.RoundRect(card, 14f))
            {
                using (LinearGradientBrush cg = new LinearGradientBrush(new RectangleF(card.X, card.Y - 1f, card.Width, card.Height + 2f), Color.FromArgb(27, 35, 46), Color.FromArgb(19, 25, 33), 90f)) g.FillPath(cg, gp);
                using (Pen p = new Pen(Ui.CardBorder, 1f)) g.DrawPath(p, gp);
            }

            if (_page == "install") PaintInstall(g, card);
            else if (_page == "progress" || _page == "uninstalling") PaintProgress(g, card);
            else if (_page == "done") PaintDone(g, card);
            else if (_page == "uninstalled") PaintUninstalled(g, card);
            else if (_page == "error") PaintError(g, card);
            else if (_page == "confirm_uninstall") PaintConfirmUninstall(g, card);

            // footer
            Ui.Text(g, "ExoWorld Project  ·  Windows 10/11 x64  ·  " + Ui.L("права администратора не требуются", "no administrator rights required"), fTiny, Ui.TextMute, 32f, h - 28f, w - 64f, 18f, StringAlignment.Near, StringAlignment.Center, false, true);

            // frame
            using (GraphicsPath op = Ui.RoundRect(new RectangleF(0.5f, 0.5f, w - 1f, h - 1f), 12.5f))
            using (Pen ob = new Pen(Color.FromArgb(44, 58, 76), 1f)) g.DrawPath(ob, op);
            using (LinearGradientBrush al = new LinearGradientBrush(new RectangleF(0f, 0f, Math.Max(1f, w), 2f), Ui.A(Ui.Accent, 0), Ui.A(Ui.Accent, 150), 0f))
            {
                ColorBlend cb = new ColorBlend(3);
                cb.Colors = new Color[] { Color.FromArgb(0, 255, 122, 26), Color.FromArgb(150, 255, 122, 26), Color.FromArgb(0, 255, 122, 26) };
                cb.Positions = new float[] { 0f, 0.5f, 1f };
                al.InterpolationColors = cb;
                g.FillRectangle(al, 12f, 0f, Math.Max(1f, w - 24f), 1.6f);
            }
            GC.KeepAlive(tick);
        }

        private void PaintInstall(Graphics g, RectangleF c)
        {
            Ui.Text(g, Ui.L("Установщик установит ExoWorld Launcher в папку пользователя и создаст ярлыки для быстрого запуска. Права администратора не требуются.",
                "Setup installs ExoWorld Launcher into your user profile and creates shortcuts for quick access. Administrator rights are not required."),
                fIntro, Ui.TextMain, c.X + 20f, c.Y + 16f, c.Width - 40f, 42f, StringAlignment.Near, StringAlignment.Near, true, true);
            Ui.Text(g, Ui.L("ПАПКА УСТАНОВКИ", "INSTALL FOLDER"), fLabel, Ui.TextMute, c.X + 20f, c.Y + 64f, 200f, 16f, StringAlignment.Near, StringAlignment.Center, false, false);
            string disk = "";
            try
            {
                string full = SetupEngine.NormalizeDir(_dir);
                DriveInfo di = new DriveInfo(Path.GetPathRoot(full));
                disk = Ui.L("Свободно на диске " + di.Name.TrimEnd('\\') + ": " + (di.AvailableFreeSpace / 1073741824.0).ToString("0.0", CultureInfo.InvariantCulture) + " ГБ  ·  требуется ~5 МБ",
                    "Free on drive " + di.Name.TrimEnd('\\') + ": " + (di.AvailableFreeSpace / 1073741824.0).ToString("0.0", CultureInfo.InvariantCulture) + " GB  ·  ~5 MB required");
            }
            catch { }
            Ui.Text(g, disk, fTiny, Ui.TextDim, c.X + 20f, c.Y + 214f, c.Width - 40f, 18f, StringAlignment.Near, StringAlignment.Center, false, true);
            Ui.Text(g, Ui.L("Ярлыки и запись в списке «Программы и компоненты» создаются только для текущего пользователя.", "Shortcuts and the Apps & features entry are created for the current user only."), fTiny, Ui.TextMute, c.X + 20f, c.Y + 240f, c.Width - 40f, 18f, StringAlignment.Near, StringAlignment.Center, false, true);
        }

        private void PaintProgress(Graphics g, RectangleF c)
        {
            Ui.Planet(g, c.X + 52f, c.Y + 68f, 22f);
            Ui.Text(g, _page == "uninstalling" ? Ui.L("Удаление ExoWorld Launcher", "Removing ExoWorld Launcher") : Ui.L("Установка ExoWorld Launcher", "Installing ExoWorld Launcher"), fBig, Ui.TextMain, c.X + 96f, c.Y + 44f, c.Width - 120f, 30f, StringAlignment.Near, StringAlignment.Center, false, true);
            Ui.Text(g, _status, fIntro, Ui.TextDim, c.X + 96f, c.Y + 76f, c.Width - 120f, 22f, StringAlignment.Near, StringAlignment.Center, false, true);
            RectangleF bar = new RectangleF(c.X + 28f, c.Y + 128f, c.Width - 56f, 10f);
            Ui.FillRound(g, bar, 5f, Color.FromArgb(24, 32, 42), Color.FromArgb(40, 52, 68), 1f);
            double frac = _percent < 0 ? -1 : Math.Max(0.0, Math.Min(1.0, _percent / 100.0));
            int tick = Environment.TickCount & 0x7fffffff;
            float fillW = frac < 0 ? bar.Width * 0.28f : (float)(bar.Width * Math.Max(0.02, frac));
            float fillX = frac < 0 ? bar.X + (float)((tick % 1400) / 1400.0) * (bar.Width - fillW) : bar.X;
            using (GraphicsPath clip = Ui.RoundRect(new RectangleF(bar.X + 1f, bar.Y + 1f, bar.Width - 2f, bar.Height - 2f), 4f))
            {
                GraphicsState st = g.Save();
                g.SetClip(clip, CombineMode.Intersect);
                using (LinearGradientBrush fb = new LinearGradientBrush(new RectangleF(bar.X, bar.Y, bar.Width, bar.Height), Ui.Accent, Color.FromArgb(255, 176, 84), 0f))
                    g.FillRectangle(fb, fillX, bar.Y + 1f, Math.Max(4f, fillW), bar.Height - 2f);
                g.Restore(st);
            }
            string pctTxt = frac < 0 ? "…" : _percent + " %";
            Ui.Text(g, pctTxt, fVal, Ui.TextMain, c.X + 28f, c.Y + 148f, c.Width - 56f, 24f, StringAlignment.Far, StringAlignment.Center, false, false);
        }

        private void PaintDone(Graphics g, RectangleF c)
        {
            using (SolidBrush b = new SolidBrush(Ui.A(Ui.Green, 36))) g.FillEllipse(b, c.X + 28f, c.Y + 30f, 48f, 48f);
            using (Pen p = new Pen(Ui.Green, 2f)) g.DrawEllipse(p, c.X + 28f, c.Y + 30f, 48f, 48f);
            Ui.Glyph(g, "check", c.X + 52f, c.Y + 54f, 22f, Ui.Green);
            Ui.Text(g, Ui.L("ExoWorld Launcher установлен", "ExoWorld Launcher is installed"), fBig, Ui.TextMain, c.X + 92f, c.Y + 34f, c.Width - 116f, 30f, StringAlignment.Near, StringAlignment.Center, false, true);
            Ui.Text(g, Ui.L("Версия " + SetupInfo.Version + "  ·  " + _dir, "Version " + SetupInfo.Version + "  ·  " + _dir), fSmall, Ui.TextDim, c.X + 92f, c.Y + 66f, c.Width - 116f, 22f, StringAlignment.Near, StringAlignment.Center, false, true);
            string lines = Ui.L("Что сделано:", "Done:") + "\r\n"
                + "  •  ExoWorldLauncher.exe " + Ui.L("и Uninstall.exe скопированы в папку установки", "and Uninstall.exe copied to the install folder") + "\r\n"
                + (_chkDesktop.Checked ? "  •  " + Ui.L("Ярлык на рабочем столе: ExoWorld Launcher", "Desktop shortcut: ExoWorld Launcher") + "\r\n" : "")
                + (_chkStartMenu.Checked ? "  •  " + Ui.L("Ярлык в меню «Пуск»: ExoWorld Launcher", "Start Menu shortcut: ExoWorld Launcher") + "\r\n" : "")
                + "  •  " + Ui.L("Запись в списке «Программы и компоненты» (удаление — через параметры Windows)", "Entry in Apps & features (uninstall via Windows Settings)");
            Ui.Text(g, lines, fSmall, Ui.TextDim, c.X + 32f, c.Y + 100f, c.Width - 64f, c.Height - 110f, StringAlignment.Near, StringAlignment.Near, true, true);
        }

        private void PaintUninstalled(Graphics g, RectangleF c)
        {
            using (SolidBrush b = new SolidBrush(Ui.A(Ui.Green, 36))) g.FillEllipse(b, c.X + 28f, c.Y + 40f, 48f, 48f);
            using (Pen p = new Pen(Ui.Green, 2f)) g.DrawEllipse(p, c.X + 28f, c.Y + 40f, 48f, 48f);
            Ui.Glyph(g, "check", c.X + 52f, c.Y + 64f, 22f, Ui.Green);
            Ui.Text(g, Ui.L("ExoWorld Launcher удалён", "ExoWorld Launcher has been removed"), fBig, Ui.TextMain, c.X + 92f, c.Y + 44f, c.Width - 116f, 30f, StringAlignment.Near, StringAlignment.Center, false, true);
            Ui.Text(g, Ui.L("Ярлыки, запись в списке программ и файлы лаунчера удалены. Установленная игра ExoWorld не затрагивается.", "Shortcuts, the Apps list entry and launcher files were removed. Your installed ExoWorld game is not touched."), fIntro, Ui.TextDim, c.X + 32f, c.Y + 112f, c.Width - 64f, 60f, StringAlignment.Near, StringAlignment.Near, true, true);
        }

        private void PaintError(Graphics g, RectangleF c)
        {
            using (SolidBrush b = new SolidBrush(Ui.A(Ui.Red, 36))) g.FillEllipse(b, c.X + 28f, c.Y + 30f, 48f, 48f);
            using (Pen p = new Pen(Ui.Red, 2f)) g.DrawEllipse(p, c.X + 28f, c.Y + 30f, 48f, 48f);
            Ui.Glyph(g, "x", c.X + 52f, c.Y + 54f, 20f, Ui.Red);
            Ui.Text(g, _uninstallMode ? Ui.L("Не удалось удалить лаунчер", "Could not uninstall the launcher") : Ui.L("Не удалось установить лаунчер", "Could not install the launcher"), fBig, Ui.TextMain, c.X + 92f, c.Y + 34f, c.Width - 116f, 30f, StringAlignment.Near, StringAlignment.Center, false, true);
            Ui.Text(g, _error, fErr, Color.FromArgb(255, 190, 190), c.X + 32f, c.Y + 102f, c.Width - 64f, 92f, StringAlignment.Near, StringAlignment.Near, true, true);
            Ui.Text(g, Ui.L("Журнал установки: " + SetupLog.LogFile, "Setup log: " + SetupLog.LogFile), fTiny, Ui.TextMute, c.X + 32f, c.Bottom - 30f, c.Width - 64f, 18f, StringAlignment.Near, StringAlignment.Center, false, true);
        }

        private void PaintConfirmUninstall(Graphics g, RectangleF c)
        {
            using (SolidBrush b = new SolidBrush(Ui.A(Ui.Red, 32))) g.FillEllipse(b, c.X + 28f, c.Y + 30f, 48f, 48f);
            using (Pen p = new Pen(Ui.Red, 2f)) g.DrawEllipse(p, c.X + 28f, c.Y + 30f, 48f, 48f);
            Ui.Glyph(g, "x", c.X + 52f, c.Y + 54f, 20f, Ui.Red);
            Ui.Text(g, Ui.L("Удалить ExoWorld Launcher?", "Uninstall ExoWorld Launcher?"), fBig, Ui.TextMain, c.X + 92f, c.Y + 34f, c.Width - 116f, 30f, StringAlignment.Near, StringAlignment.Center, false, true);
            Ui.Text(g, Ui.L("Будут удалены: ярлыки (рабочий стол и меню «Пуск»), запись в списке программ и файлы лаунчера в папке:", "This removes the shortcuts (desktop and Start Menu), the Apps list entry and the launcher files in:"), fIntro, Ui.TextDim, c.X + 32f, c.Y + 100f, c.Width - 64f, 44f, StringAlignment.Near, StringAlignment.Near, true, true);
            Ui.FillRound(g, new RectangleF(c.X + 32f, c.Y + 150f, c.Width - 64f, 34f), 8f, Ui.Card2, Ui.CardBorder, 1f);
            Ui.Text(g, _dir, fSmall, Ui.TextMain, c.X + 44f, c.Y + 150f, c.Width - 88f, 34f, StringAlignment.Near, StringAlignment.Center, false, true);
            Ui.Text(g, Ui.L("Установленная игра ExoWorld и её сохранения не затрагиваются.", "Your installed ExoWorld game and saves are not touched."), fTiny, Ui.TextMute, c.X + 32f, c.Y + 196f, c.Width - 64f, 18f, StringAlignment.Near, StringAlignment.Center, false, true);
        }
    }

    // ======================================================================================================== entry point
    internal static class Program
    {
        [DllImport("user32.dll")] private static extern bool SetProcessDPIAware();

        [STAThread]
        private static int Main(string[] args)
        {
            SetupOptions o = SetupOptions.Parse(args);
            if (o.Help)
            {
                try
                {
                    Console.WriteLine("ExoWorld Launcher Setup " + SetupInfo.Version);
                    Console.WriteLine("Usage: ExoWorldLauncherSetup.exe [/S | /silent] [/DIR=<path> | /D=<path>] [/nodesktop] [/nostartmenu] [/nolaunch] [/launch]");
                    Console.WriteLine("       ExoWorldLauncherSetup.exe /uninstall [/S | /silent] [/DIR=<path>]");
                    Console.WriteLine("Test overrides: /desktop=<dir> /startmenu=<dir> /regkey=<subkey under HKCU>");
                }
                catch { }
                return 0;
            }
            bool en;
            CultureInfo ci = CultureInfo.CurrentUICulture;
            en = !ci.TwoLetterISOLanguageName.Equals("ru", StringComparison.OrdinalIgnoreCase);
            Ui.En = en;
            try { SetProcessDPIAware(); } catch { }
            try
            {
                using (Graphics sg = Graphics.FromHwnd(IntPtr.Zero))
                {
                    float dpi = sg.DpiX;
                    if (dpi >= 72f && dpi <= 480f) Ui.Scale = dpi / 96f;
                }
            }
            catch { Ui.Scale = 1f; }

            SetupLog.Log("Setup start: version=" + SetupInfo.Version + " args=" + string.Join(" ", args) + " silent=" + o.Silent + " uninstall=" + o.Uninstall + " scale=" + Ui.Scale.ToString("0.00", CultureInfo.InvariantCulture));

            if (o.Silent)
            {
                string err;
                if (o.Uninstall) SetupEngine.Uninstall(o, delegate(int p, string t) { }, out err);
                else SetupEngine.Install(o, delegate(int p, string t) { }, out err);
                if (err != null)
                {
                    SetupLog.Log("SILENT_RESULT FAILED: " + err);
                    try { Console.Error.WriteLine("ERROR: " + err); } catch { }
                    return 1;
                }
                SetupLog.Log("SILENT_RESULT OK");
                return 0;
            }

            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new SetupForm(o));
            return 0;
        }
    }
}
