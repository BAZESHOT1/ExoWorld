// ExoWorld Launcher — installer / updater / game launcher for ExoWorld PC builds.
// Target: .NET Framework 4.x (C# 5), compiled with the in-box csc.exe into a single small WinForms EXE.
// Flow: on start it reads latest.json from the GitHub Release (releases/latest/download/latest.json), compares the
// version with <installDir>\ExoWorld.version, shows an Update / Install / Play button, downloads the release parts
// (with resume + SHA-256 verification), extracts them to a staging folder and atomically swaps the installation,
// then (optionally) launches ExoWorld.exe. It also checks latest.json for a newer launcher build (launcherVersion /
// launcherSha256 / launcherSize) and self-updates in the background (verify SHA-256, atomic replace, restart).
//
// Command line (for QA / automation):
//   ExoWorldLauncher.exe [--install-dir <dir>] [--data-dir <dir>] [--manifest=<url>] [--lang ru|en] [--updated]
//   ExoWorldLauncher.exe --version
//   ExoWorldLauncher.exe --version-out <file>
//   ExoWorldLauncher.exe --check-only <outFile>
//   ExoWorldLauncher.exe --selftest-update <dir> <outLogFile>
//   ExoWorldLauncher.exe --self-update <outLogFile>
// Environment overrides (tests): EXO_LAUNCHER_MANIFEST_URL, EXO_LAUNCHER_DATA_DIR, EXO_LAUNCHER_RESTART_ARGS.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

[assembly: AssemblyTitle("ExoWorld Launcher")]
[assembly: AssemblyDescription("ExoWorld Launcher - game installer, updater and launcher")]
[assembly: AssemblyConfiguration("")]
[assembly: AssemblyCompany("ExoWorld Project")]
[assembly: AssemblyProduct("ExoWorld Launcher")]
[assembly: AssemblyCopyright("Copyright (c) 2026 ExoWorld Project")]
[assembly: AssemblyTrademark("")]
[assembly: AssemblyCulture("")]
[assembly: ComVisible(false)]
[assembly: Guid("7c1f3a52-9a4e-4f0e-9a57-6f0e2b1d8c11")]
#if TEST_FAKE_VERSION
[assembly: AssemblyVersion("0.10.4")]
[assembly: AssemblyFileVersion("0.10.4")]
#else
[assembly: AssemblyVersion("0.10.3")]
[assembly: AssemblyFileVersion("0.10.3")]
#endif

namespace ExoWorldLauncher
{
    // ======================================================================================================== version
    internal static class LauncherInfo
    {
        public const string Name = "ExoWorld Launcher";
        // Single source of truth for the launcher version (keep in sync with AssemblyFileVersion above).
        public const string Version =
#if TEST_FAKE_VERSION
            "0.10.4";
#else
            "0.10.3";
#endif
    }

    // ======================================================================================================== paths / log / config
    internal static class AppPaths
    {
        public static readonly string DataDir;
        public static readonly string ConfigFile;
        public static readonly string LogFile;
        public static readonly string DefaultInstallDir;

        // persisted settings (config.txt, key=value lines; backwards compatible with the old "installDir=" file)
        public static string SavedInstallDir = "";
        public static string Lang = "";               // "", "ru", "en"
        public static bool AutoUpdateLauncher = true;
        public static int WinX = int.MinValue;
        public static int WinY = int.MinValue;
        public static int WinW = 0;
        public static int WinH = 0;
        private static readonly object LogLock = new object();

        static AppPaths()
        {
            string data = null;
            try
            {
                string o = Environment.GetEnvironmentVariable("EXO_LAUNCHER_DATA_DIR");
                if (!string.IsNullOrEmpty(o)) data = o;
            }
            catch { }
            if (string.IsNullOrEmpty(data))
            {
                data = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "ExoWorldLauncher");
            }
            DataDir = data;
            ConfigFile = Path.Combine(DataDir, "config.txt");
            LogFile = Path.Combine(DataDir, "launcher.log");
            DefaultInstallDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "ExoWorld");
            LoadConfig();
        }

        public static void EnsureDir()
        {
            try { Directory.CreateDirectory(DataDir); } catch { }
        }

        public static void Log(string msg)
        {
            try
            {
                EnsureDir();
                lock (LogLock)
                {
                    File.AppendAllText(LogFile, "[" + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss") + "] " + msg + "\r\n", Encoding.UTF8);
                    // keep the log small
                    FileInfo fi = new FileInfo(LogFile);
                    if (fi.Length > 300 * 1024)
                    {
                        string tail = File.ReadAllText(LogFile, Encoding.UTF8);
                        File.WriteAllText(LogFile, tail.Substring(tail.Length / 2), Encoding.UTF8);
                    }
                }
            }
            catch { }
        }

        private static void LoadConfig()
        {
            try
            {
                if (!File.Exists(ConfigFile)) return;
                foreach (string raw in File.ReadAllLines(ConfigFile, Encoding.UTF8))
                {
                    string line = raw.Trim();
                    int eq = line.IndexOf('=');
                    if (eq <= 0) continue;
                    string k = line.Substring(0, eq).Trim().ToLowerInvariant();
                    string v = line.Substring(eq + 1).Trim();
                    if (k == "installdir") SavedInstallDir = v;
                    else if (k == "lang") Lang = v.ToLowerInvariant();
                    else if (k == "autoupdatelauncher") AutoUpdateLauncher = !(v == "0" || v.Equals("false", StringComparison.OrdinalIgnoreCase));
                    else if (k == "windowx") { int n; if (int.TryParse(v, out n)) WinX = n; }
                    else if (k == "windowy") { int n; if (int.TryParse(v, out n)) WinY = n; }
                    else if (k == "windoww") { int n; if (int.TryParse(v, out n)) WinW = n; }
                    else if (k == "windowh") { int n; if (int.TryParse(v, out n)) WinH = n; }
                }
            }
            catch { }
        }

        public static void SaveConfig()
        {
            try
            {
                EnsureDir();
                StringBuilder sb = new StringBuilder();
                sb.Append("installDir=").Append(SavedInstallDir ?? "").Append("\r\n");
                sb.Append("lang=").Append(Lang ?? "").Append("\r\n");
                sb.Append("autoUpdateLauncher=").Append(AutoUpdateLauncher ? "1" : "0").Append("\r\n");
                if (WinX != int.MinValue && WinY != int.MinValue) sb.Append("windowX=").Append(WinX).Append("\r\n").Append("windowY=").Append(WinY).Append("\r\n");
                if (WinW > 0 && WinH > 0) sb.Append("windowW=").Append(WinW).Append("\r\n").Append("windowH=").Append(WinH).Append("\r\n");
                File.WriteAllText(ConfigFile, sb.ToString(), new UTF8Encoding(false));
            }
            catch { }
        }

        public static string LoadInstallDir()
        {
            return string.IsNullOrEmpty(SavedInstallDir) ? DefaultInstallDir : SavedInstallDir;
        }

        public static void SaveInstallDir(string dir)
        {
            SavedInstallDir = dir ?? "";
            SaveConfig();
        }
    }

    // ======================================================================================================== mini JSON
    internal static class MiniJson
    {
        public static object Parse(string s)
        {
            int i = 0;
            object v = ParseValue(s, ref i);
            return v;
        }

        private static void SkipWs(string s, ref int i)
        {
            while (i < s.Length && char.IsWhiteSpace(s[i])) i++;
        }

        private static object ParseValue(string s, ref int i)
        {
            SkipWs(s, ref i);
            if (i >= s.Length) throw new FormatException("Unexpected end of JSON");
            char c = s[i];
            if (c == '{')
            {
                Dictionary<string, object> d = new Dictionary<string, object>(StringComparer.OrdinalIgnoreCase);
                i++;
                SkipWs(s, ref i);
                if (i < s.Length && s[i] == '}') { i++; return d; }
                while (true)
                {
                    SkipWs(s, ref i);
                    string key = ParseString(s, ref i);
                    SkipWs(s, ref i);
                    if (i >= s.Length || s[i] != ':') throw new FormatException("Expected ':' in JSON");
                    i++;
                    object val = ParseValue(s, ref i);
                    d[key] = val;
                    SkipWs(s, ref i);
                    if (i >= s.Length) throw new FormatException("Unexpected end of JSON object");
                    if (s[i] == ',') { i++; continue; }
                    if (s[i] == '}') { i++; return d; }
                    throw new FormatException("Expected ',' or '}' in JSON");
                }
            }
            if (c == '[')
            {
                List<object> a = new List<object>();
                i++;
                SkipWs(s, ref i);
                if (i < s.Length && s[i] == ']') { i++; return a; }
                while (true)
                {
                    a.Add(ParseValue(s, ref i));
                    SkipWs(s, ref i);
                    if (i >= s.Length) throw new FormatException("Unexpected end of JSON array");
                    if (s[i] == ',') { i++; continue; }
                    if (s[i] == ']') { i++; return a; }
                    throw new FormatException("Expected ',' or ']' in JSON");
                }
            }
            if (c == '"') return ParseString(s, ref i);
            if (string.CompareOrdinal(s, i, "true", 0, 4) == 0) { i += 4; return true; }
            if (string.CompareOrdinal(s, i, "false", 0, 5) == 0) { i += 5; return false; }
            if (string.CompareOrdinal(s, i, "null", 0, 4) == 0) { i += 4; return null; }
            int start = i;
            while (i < s.Length && ("+-0123456789.eE".IndexOf(s[i]) >= 0)) i++;
            if (i == start) throw new FormatException("Invalid JSON token");
            return double.Parse(s.Substring(start, i - start), CultureInfo.InvariantCulture);
        }

        private static string ParseString(string s, ref int i)
        {
            if (i >= s.Length || s[i] != '"') throw new FormatException("Expected string in JSON");
            i++;
            StringBuilder sb = new StringBuilder();
            while (i < s.Length)
            {
                char c = s[i++];
                if (c == '"') return sb.ToString();
                if (c == '\\')
                {
                    if (i >= s.Length) break;
                    char e = s[i++];
                    switch (e)
                    {
                        case '"': sb.Append('"'); break;
                        case '\\': sb.Append('\\'); break;
                        case '/': sb.Append('/'); break;
                        case 'b': sb.Append('\b'); break;
                        case 'f': sb.Append('\f'); break;
                        case 'n': sb.Append('\n'); break;
                        case 'r': sb.Append('\r'); break;
                        case 't': sb.Append('\t'); break;
                        case 'u':
                            if (i + 4 <= s.Length)
                            {
                                sb.Append((char)int.Parse(s.Substring(i, 4), NumberStyles.HexNumber, CultureInfo.InvariantCulture));
                                i += 4;
                            }
                            break;
                        default: sb.Append(e); break;
                    }
                }
                else sb.Append(c);
            }
            throw new FormatException("Unterminated JSON string");
        }

        public static Dictionary<string, object> AsObj(object o) { return o as Dictionary<string, object>; }
        public static List<object> AsArr(object o) { return o as List<object>; }

        public static string GetStr(Dictionary<string, object> o, string key, string def)
        {
            if (o == null) return def;
            object v;
            if (!o.TryGetValue(key, out v) || v == null) return def;
            return Convert.ToString(v, CultureInfo.InvariantCulture);
        }

        public static double GetNum(Dictionary<string, object> o, string key, double def)
        {
            if (o == null) return def;
            object v;
            if (!o.TryGetValue(key, out v) || v == null) return def;
            try { return Convert.ToDouble(v, CultureInfo.InvariantCulture); } catch { return def; }
        }

        public static Dictionary<string, object> GetObj(Dictionary<string, object> o, string key)
        {
            if (o == null) return null;
            object v;
            if (!o.TryGetValue(key, out v)) return null;
            return v as Dictionary<string, object>;
        }

        public static List<object> GetArr(Dictionary<string, object> o, string key)
        {
            if (o == null) return null;
            object v;
            if (!o.TryGetValue(key, out v)) return null;
            return v as List<object>;
        }
    }

    // ======================================================================================================== release model
    internal sealed class ReleasePart
    {
        public string Name = "";
        public long Size;
        public string Sha256 = "";
    }

    internal sealed class ReleaseInfo
    {
        public const string Repo = "BAZESHOT1/ExoWorld";
        public const string DefaultManifestUrl = "https://github.com/" + Repo + "/releases/latest/download/latest.json";
        // Set by Program.Main from --manifest=<url> or EXO_LAUNCHER_MANIFEST_URL (tests / mirrors).
        public static string ManifestUrlOverride = "";
        public string Version = "";
        public string Tag = "";
        public string Exe = "ExoWorld.exe";
        public string ArchiveName = "";
        public long ArchiveSize;
        public string ArchiveSha256 = "";
        public long InstallBytes;
        public string Notes = "";
        // launcher self-update fields (optional in old manifests)
        public string LauncherVersion = "";
        public string LauncherSha256 = "";
        public long LauncherSize;
        public string InstallerVersion = "";
        public string InstallerSha256 = "";
        public long InstallerSize;
        public List<ReleasePart> Parts = new List<ReleasePart>();

        /// <summary>Directory URL that contains latest.json; all release assets are resolved relative to it.</summary>
        public static string BaseUrl(string manifestUrl)
        {
            string b = manifestUrl ?? "";
            int q = b.IndexOf('?');
            if (q >= 0) b = b.Substring(0, q);
            int slash = b.LastIndexOf('/');
            return slash > 0 ? b.Substring(0, slash + 1) : b;
        }

        public static string AssetUrl(string manifestUrl, string name)
        {
            return BaseUrl(manifestUrl) + Uri.EscapeDataString(name);
        }

        public static string ResolveUrl(string manifestUrl, string maybeRelative)
        {
            if (string.IsNullOrEmpty(maybeRelative)) return "";
            if (maybeRelative.StartsWith("http://", StringComparison.OrdinalIgnoreCase) || maybeRelative.StartsWith("https://", StringComparison.OrdinalIgnoreCase)) return maybeRelative;
            return AssetUrl(manifestUrl, maybeRelative.TrimStart('/'));
        }

        public string PartUrl(ReleasePart p)
        {
            if (!string.IsNullOrEmpty(ManifestUrlOverride)) return AssetUrl(ManifestUrlOverride, p.Name);
            string tag = string.IsNullOrEmpty(Tag) ? ("v" + Version) : Tag;
            return "https://github.com/" + Repo + "/releases/download/" + Uri.EscapeDataString(tag) + "/" + Uri.EscapeDataString(p.Name);
        }

        public string ManifestUrl
        {
            get { return string.IsNullOrEmpty(ManifestUrlOverride) ? DefaultManifestUrl : ManifestUrlOverride; }
        }

        public string ReleasePageUrl
        {
            get { return "https://github.com/" + Repo + "/releases"; }
        }

        public static ReleaseInfo Parse(string json)
        {
            Dictionary<string, object> root = MiniJson.AsObj(MiniJson.Parse(json));
            if (root == null) throw new FormatException("latest.json: root is not an object");
            ReleaseInfo r = new ReleaseInfo();
            r.Version = MiniJson.GetStr(root, "version", "").Trim().TrimStart('v', 'V');
            r.Tag = MiniJson.GetStr(root, "tag", "").Trim();
            if (r.Tag.Length == 0 && r.Version.Length > 0) r.Tag = "v" + r.Version;
            r.Exe = MiniJson.GetStr(root, "exe", "ExoWorld.exe");
            r.Notes = MiniJson.GetStr(root, "notes", "");
            if (r.Notes.Trim().Length == 0) r.Notes = MiniJson.GetStr(root, "releaseNotes", "");
            r.InstallBytes = (long)MiniJson.GetNum(root, "installBytes", 0);
            r.LauncherVersion = MiniJson.GetStr(root, "launcherVersion", "").Trim().TrimStart('v', 'V');
            r.LauncherSha256 = MiniJson.GetStr(root, "launcherSha256", "").Trim().ToLowerInvariant();
            r.LauncherSize = (long)MiniJson.GetNum(root, "launcherSize", 0);
            r.InstallerVersion = MiniJson.GetStr(root, "installerVersion", "").Trim().TrimStart('v', 'V');
            r.InstallerSha256 = MiniJson.GetStr(root, "installerSha256", "").Trim().ToLowerInvariant();
            r.InstallerSize = (long)MiniJson.GetNum(root, "installerSize", 0);
            Dictionary<string, object> arch = MiniJson.GetObj(root, "archive");
            if (arch != null)
            {
                r.ArchiveName = MiniJson.GetStr(arch, "name", "");
                r.ArchiveSize = (long)MiniJson.GetNum(arch, "size", 0);
                r.ArchiveSha256 = MiniJson.GetStr(arch, "sha256", "");
            }
            List<object> parts = MiniJson.GetArr(root, "parts");
            if (parts != null)
            {
                foreach (object po in parts)
                {
                    Dictionary<string, object> pd = po as Dictionary<string, object>;
                    if (pd == null) continue;
                    ReleasePart p = new ReleasePart();
                    p.Name = MiniJson.GetStr(pd, "name", "");
                    p.Size = (long)MiniJson.GetNum(pd, "size", 0);
                    p.Sha256 = MiniJson.GetStr(pd, "sha256", "");
                    if (p.Name.Length > 0) r.Parts.Add(p);
                }
            }
            if (r.Version.Length == 0 || r.Parts.Count == 0)
            {
                throw new FormatException("latest.json: missing version or parts");
            }
            return r;
        }
    }

    internal sealed class UpdateProgress
    {
        public string Stage = "";
        public string Text = "";
        public double Fraction; // 0..1 (or -1 for indeterminate)
        public long Done;       // bytes processed in the current stage (download: whole archive)
        public long Total;      // bytes expected in the current stage (0 = unknown)
        public long Speed;      // bytes/sec (0 = unknown)
        public int EtaSeconds = -1; // -1 = unknown
    }

    internal sealed class ReleaseHttpException : Exception
    {
        public readonly int Status;
        public ReleaseHttpException(int status, string msg) : base(msg) { Status = status; }
    }

    // ======================================================================================================== update service
    internal static class UpdateService
    {
        public const string UserAgent = "ExoWorldLauncher/1.0";

        public static HttpClient MakeClient()
        {
            ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
            HttpClientHandler h = new HttpClientHandler();
            h.AllowAutoRedirect = true;
            h.AutomaticDecompression = DecompressionMethods.GZip | DecompressionMethods.Deflate;
            HttpClient c = new HttpClient(h);
            c.Timeout = Timeout.InfiniteTimeSpan;
            c.DefaultRequestHeaders.UserAgent.ParseAdd(UserAgent);
            c.DefaultRequestHeaders.Accept.ParseAdd("*/*");
            return c;
        }

        public static string GetString(string url, int timeoutSec)
        {
            using (HttpClient c = MakeClient())
            using (CancellationTokenSource cts = new CancellationTokenSource(timeoutSec * 1000))
            {
                string sep = url.IndexOf('?') >= 0 ? "&" : "?";
                string u = url + sep + "_=" + DateTime.UtcNow.Ticks;
                using (HttpResponseMessage r = c.GetAsync(u, HttpCompletionOption.ResponseHeadersRead, cts.Token).GetAwaiter().GetResult())
                {
                    if (!r.IsSuccessStatusCode)
                    {
                        throw new ReleaseHttpException((int)r.StatusCode, "HTTP " + (int)r.StatusCode + " " + r.ReasonPhrase);
                    }
                    return r.Content.ReadAsStringAsync().GetAwaiter().GetResult();
                }
            }
        }

        public static ReleaseInfo FetchLatest()
        {
            ReleaseInfo probe = new ReleaseInfo();
            string json = GetString(probe.ManifestUrl, 25);
            ReleaseInfo rel = ReleaseInfo.Parse(json);
            AppPaths.Log("FetchLatest ok: version=" + rel.Version + " tag=" + rel.Tag + " parts=" + rel.Parts.Count + " archive=" + rel.ArchiveSize);
            return rel;
        }

        public static string InstalledVersion(string installDir)
        {
            try
            {
                if (string.IsNullOrEmpty(installDir)) return null;
                string vf = Path.Combine(installDir, "ExoWorld.version");
                string exe = Path.Combine(installDir, "ExoWorld.exe");
                if (!File.Exists(exe)) return null; // no game binary -> not installed
                if (File.Exists(vf))
                {
                    string[] lines = File.ReadAllLines(vf, Encoding.UTF8);
                    if (lines.Length > 0 && lines[0].Trim().Length > 0) return lines[0].Trim().TrimStart('v', 'V');
                }
                return "0.0.0";
            }
            catch { return null; }
        }

        public static int CompareVersions(string a, string b)
        {
            int[] va = ParseVer(a);
            int[] vb = ParseVer(b);
            for (int i = 0; i < Math.Max(va.Length, vb.Length); i++)
            {
                int x = i < va.Length ? va[i] : 0;
                int y = i < vb.Length ? vb[i] : 0;
                if (x != y) return x < y ? -1 : 1;
            }
            return 0;
        }

        private static int[] ParseVer(string s)
        {
            if (string.IsNullOrEmpty(s)) return new int[] { 0 };
            s = s.Trim().TrimStart('v', 'V');
            int dash = s.IndexOfAny(new char[] { '-', '+' });
            if (dash >= 0) s = s.Substring(0, dash);
            string[] p = s.Split('.');
            int[] r = new int[p.Length];
            for (int i = 0; i < p.Length; i++)
            {
                int n = 0;
                int.TryParse(p[i], NumberStyles.Integer, CultureInfo.InvariantCulture, out n);
                r[i] = n;
            }
            return r;
        }

        public static string GameExePath(string installDir) { return Path.Combine(installDir, "ExoWorld.exe"); }

        public static bool IsInstalled(string installDir)
        {
            try { return !string.IsNullOrEmpty(installDir) && File.Exists(GameExePath(installDir)); } catch { return false; }
        }

        public static bool LaunchGame(string installDir)
        {
            string exe = GameExePath(installDir);
            if (!File.Exists(exe))
            {
                AppPaths.Log("LaunchGame: missing " + exe);
                return false;
            }
            // Stage 5.6: no forced -windowed / -ResX / -WinX args. The game starts in borderless fullscreen at the
            // desktop resolution by default and restores the user's saved display settings (GameUserSettings.ini).
            ProcessStartInfo psi = new ProcessStartInfo(exe);
            psi.WorkingDirectory = installDir;
            psi.UseShellExecute = true;
            Process.Start(psi);
            AppPaths.Log("LaunchGame: started " + exe + " (no windowed override; game uses saved/default borderless fullscreen)");
            return true;
        }

        public static string Sha256File(string path)
        {
            using (SHA256 sha = SHA256.Create())
            using (FileStream fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 20))
            {
                byte[] hash = sha.ComputeHash(fs);
                return Hex(hash);
            }
        }

        public static string Sha256Bytes(byte[] data)
        {
            using (SHA256 sha = SHA256.Create()) return Hex(sha.ComputeHash(data));
        }

        private static string Hex(byte[] hash)
        {
            StringBuilder sb = new StringBuilder(hash.Length * 2);
            for (int i = 0; i < hash.Length; i++) sb.Append(hash[i].ToString("x2"));
            return sb.ToString();
        }

        private static void Report(Action<UpdateProgress> cb, string stage, string text, double fraction)
        {
            ReportEx(cb, stage, text, fraction, 0, 0, 0, -1);
        }

        private static void ReportEx(Action<UpdateProgress> cb, string stage, string text, double fraction, long done, long total, long speed, int eta)
        {
            if (cb == null) return;
            UpdateProgress p = new UpdateProgress();
            p.Stage = stage;
            p.Text = text;
            p.Fraction = fraction;
            p.Done = done;
            p.Total = total;
            p.Speed = speed;
            p.EtaSeconds = eta;
            cb(p);
        }

        private static void DownloadPart(HttpClient http, string url, string partPath, ReleasePart part, long baseDone, long totalBytes,
            int partIndex, int partCount, Action<UpdateProgress> progress, CancellationToken ct)
        {
            long existing = File.Exists(partPath) ? new FileInfo(partPath).Length : 0;
            if (existing > 0 && part.Size > 0 && existing > part.Size)
            {
                File.Delete(partPath);
                existing = 0;
            }
            if (existing > 0 && part.Size > 0 && existing == part.Size) return; // caller verifies the hash

            HttpRequestMessage req = new HttpRequestMessage(HttpMethod.Get, url);
            if (existing > 0) req.Headers.Range = new RangeHeaderValue(existing, null);
            using (HttpResponseMessage resp = http.SendAsync(req, HttpCompletionOption.ResponseHeadersRead, ct).GetAwaiter().GetResult())
            {
                if (existing > 0 && resp.StatusCode != HttpStatusCode.PartialContent)
                {
                    existing = 0; // server ignored the range: restart the part
                }
                if (!resp.IsSuccessStatusCode)
                {
                    throw new IOException("HTTP " + (int)resp.StatusCode + " " + resp.ReasonPhrase + " (" + url + ")");
                }
                long contentLen = resp.Content.Headers.ContentLength.HasValue ? resp.Content.Headers.ContentLength.Value : -1;
                long partTotal = part.Size > 0 ? part.Size : existing + contentLen;
                using (Stream stream = resp.Content.ReadAsStreamAsync().GetAwaiter().GetResult())
                using (FileStream fs = new FileStream(partPath, existing > 0 ? FileMode.Append : FileMode.Create, FileAccess.Write, FileShare.None, 1 << 20))
                {
                    byte[] buf = new byte[1 << 17];
                    long local = existing;
                    Stopwatch sw = Stopwatch.StartNew();
                    Stopwatch totalSw = Stopwatch.StartNew();
                    long sessionStart = existing;
                    while (true)
                    {
                        ct.ThrowIfCancellationRequested();
                        int n = stream.ReadAsync(buf, 0, buf.Length, ct).GetAwaiter().GetResult();
                        if (n <= 0) break;
                        fs.Write(buf, 0, n);
                        local += n;
                        if (sw.ElapsedMilliseconds >= 120)
                        {
                            sw.Restart();
                            double frac = totalBytes > 0 ? Math.Min(0.80, 0.80 * (double)(baseDone + local) / (double)totalBytes) : -1;
                            double secs = totalSw.Elapsed.TotalSeconds;
                            long speed = secs > 0.05 ? (long)((local - sessionStart) / secs) : 0;
                            long remain = totalBytes > 0 ? Math.Max(0, totalBytes - (baseDone + local)) : 0;
                            int eta = (speed > 0 && totalBytes > 0) ? (int)Math.Min(int.MaxValue, remain / speed) : -1;
                            ReportEx(progress, "download", (Ui.En ? "Downloading: part " : "Скачивание: часть ") + (partIndex + 1) + (Ui.En ? " of " : " из ") + partCount + "  ·  " + FmtMb(local) + " / " + FmtMb(partTotal) + (Ui.En ? " MB" : " МБ"),
                                frac, baseDone + local, totalBytes, speed, eta);
                        }
                    }
                }
            }
        }

        public static string FmtMb(long bytes)
        {
            return (bytes / (1024.0 * 1024.0)).ToString("0", CultureInfo.InvariantCulture);
        }

        private static void DeleteDirSafe(string dir)
        {
            try { if (Directory.Exists(dir)) Directory.Delete(dir, true); } catch { }
        }

        private static void DeleteFileSafe(string path)
        {
            try { if (File.Exists(path)) File.Delete(path); } catch { }
        }

        /// <summary>Downloads, verifies and installs the release into installDir. Blocking; call from a worker thread.</summary>
        public static void Install(ReleaseInfo rel, string installDir, Action<UpdateProgress> progress, CancellationToken ct)
        {
            AppPaths.Log("Install start: version=" + rel.Version + " dir=" + installDir);
            Directory.CreateDirectory(installDir);
            // Per-process temp folder: two launcher instances (or a launcher + an automated install) downloading the same
            // release at the same time must never write into the same part files.
            string tempRoot = Path.Combine(Path.GetTempPath(), "ExoWorldSetup-" + rel.Version + "-" + Process.GetCurrentProcess().Id);
            Directory.CreateDirectory(tempRoot);
            long totalBytes = rel.ArchiveSize > 0 ? rel.ArchiveSize : 0;
            if (totalBytes <= 0)
            {
                foreach (ReleasePart p in rel.Parts) totalBytes += p.Size;
            }
            long doneBytes = 0;

            using (HttpClient http = MakeClient())
            {
                for (int i = 0; i < rel.Parts.Count; i++)
                {
                    ct.ThrowIfCancellationRequested();
                    ReleasePart part = rel.Parts[i];
                    string partPath = Path.Combine(tempRoot, part.Name);
                    bool cached = false;
                    if (File.Exists(partPath) && (part.Size <= 0 || new FileInfo(partPath).Length == part.Size))
                    {
                        if (part.Sha256.Length == 0 || string.Equals(Sha256File(partPath), part.Sha256, StringComparison.OrdinalIgnoreCase))
                        {
                            cached = true;
                        }
                        else
                        {
                            DeleteFileSafe(partPath);
                        }
                    }
                    if (!cached)
                    {
                        AppPaths.Log("Downloading part " + (i + 1) + "/" + rel.Parts.Count + ": " + part.Name + " (" + part.Size + " bytes)");
                        ReportEx(progress, "download", (Ui.En ? "Downloading: part " : "Скачивание: часть ") + (i + 1) + (Ui.En ? " of " : " из ") + rel.Parts.Count + (Ui.En ? "  ·  preparing…" : "  ·  подготовка…"),
                            totalBytes > 0 ? Math.Min(0.80, 0.80 * (double)doneBytes / (double)totalBytes) : -1, doneBytes, totalBytes, 0, -1);
                        DownloadPart(http, rel.PartUrl(part), partPath, part, doneBytes, totalBytes, i, rel.Parts.Count, progress, ct);
                        long got = new FileInfo(partPath).Length;
                        if (part.Size > 0 && got != part.Size)
                        {
                            DeleteFileSafe(partPath);
                            throw new IOException(Ui.L("Размер части " + part.Name + " не совпал: получено " + got + " из " + part.Size + " байт. Проверьте соединение и повторите.",
                                "Size of part " + part.Name + " mismatch: got " + got + " of " + part.Size + " bytes. Check your connection and retry."));
                        }
                        if (part.Sha256.Length > 0)
                        {
                            ReportEx(progress, "verify", (Ui.En ? "Verifying integrity: part " : "Проверка целостности: часть ") + (i + 1) + (Ui.En ? " of " : " из ") + rel.Parts.Count + "…",
                                totalBytes > 0 ? Math.Min(0.82, 0.80 + 0.02 * (i + 1) / rel.Parts.Count) : -1, doneBytes + got, totalBytes, 0, -1);
                            string sha = Sha256File(partPath);
                            if (!string.Equals(sha, part.Sha256, StringComparison.OrdinalIgnoreCase))
                            {
                                DeleteFileSafe(partPath);
                                throw new IOException(Ui.L("Хэш SHA-256 части " + part.Name + " не совпал — файл повреждён, скачайте заново.",
                                    "SHA-256 hash of part " + part.Name + " mismatch - the file is corrupted, download it again."));
                            }
                        }
                    }
                    doneBytes += part.Size;
                }
            }

            // ---- merge parts -> archive (hash while copying)
            ct.ThrowIfCancellationRequested();
            string archiveName = rel.ArchiveName.Length > 0 ? rel.ArchiveName : ("ExoWorld-PC-" + rel.Version + ".zip");
            string archivePath = Path.Combine(tempRoot, archiveName);
            if (File.Exists(archivePath)) File.Delete(archivePath);
            ReportEx(progress, "merge", (Ui.En ? "Assembling archive from " : "Сборка архива из ") + rel.Parts.Count + (Ui.En ? " part(s)…" : " част(ей)…"), 0.83, doneBytes, totalBytes, 0, -1);
            using (FileStream outFs = new FileStream(archivePath, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 20))
            {
                foreach (ReleasePart part in rel.Parts)
                {
                    ct.ThrowIfCancellationRequested();
                    using (FileStream inFs = new FileStream(Path.Combine(tempRoot, part.Name), FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 20))
                    {
                        byte[] buf = new byte[1 << 20];
                        int n;
                        while ((n = inFs.Read(buf, 0, buf.Length)) > 0)
                        {
                            ct.ThrowIfCancellationRequested();
                            outFs.Write(buf, 0, n);
                        }
                    }
                }
            }
            if (rel.ArchiveSize > 0 && new FileInfo(archivePath).Length != rel.ArchiveSize)
            {
                throw new IOException(Ui.L("Размер собранного архива не совпал с манифестом (" + new FileInfo(archivePath).Length + " вместо " + rel.ArchiveSize + ").",
                    "Assembled archive size does not match the manifest (" + new FileInfo(archivePath).Length + " instead of " + rel.ArchiveSize + ")."));
            }
            if (rel.ArchiveSha256.Length > 0)
            {
                ReportEx(progress, "verify", Ui.L("Проверка SHA-256 архива…", "Verifying archive SHA-256…"), 0.85, doneBytes, totalBytes, 0, -1);
                string sha = Sha256File(archivePath);
                if (!string.Equals(sha, rel.ArchiveSha256, StringComparison.OrdinalIgnoreCase))
                {
                    throw new IOException(Ui.L("Хэш SHA-256 архива не совпал — архив повреждён.", "Archive SHA-256 hash mismatch - the archive is corrupted."));
                }
            }
            AppPaths.Log("Archive merged and verified: " + archivePath + " (" + new FileInfo(archivePath).Length + " bytes)");

            // ---- extract to staging
            string staging = installDir.TrimEnd('\\', '/') + ".staging";
            DeleteDirSafe(staging);
            Directory.CreateDirectory(staging);
            ReportEx(progress, "extract", Ui.L("Распаковка…", "Extracting…"), 0.86, 0, 0, 0, -1);
            long totalUncomp = 0;
            using (ZipArchive zip = ZipFile.OpenRead(archivePath))
            {
                foreach (ZipArchiveEntry e in zip.Entries) totalUncomp += e.Length;
                long doneUncomp = 0;
                string stagingRoot = Path.GetFullPath(staging);
                if (!stagingRoot.EndsWith(Path.DirectorySeparatorChar.ToString())) stagingRoot += Path.DirectorySeparatorChar;
                Stopwatch sw = Stopwatch.StartNew();
                foreach (ZipArchiveEntry e in zip.Entries)
                {
                    ct.ThrowIfCancellationRequested();
                    string full = Path.GetFullPath(Path.Combine(staging, e.FullName.Replace('/', Path.DirectorySeparatorChar)));
                    if (!full.StartsWith(stagingRoot, StringComparison.OrdinalIgnoreCase)) throw new IOException(Ui.L("Небезопасный путь в архиве: ", "Unsafe path in archive: ") + e.FullName);
                    if (e.FullName.EndsWith("/") || e.FullName.EndsWith("\\"))
                    {
                        Directory.CreateDirectory(full);
                        continue;
                    }
                    Directory.CreateDirectory(Path.GetDirectoryName(full));
                    using (Stream es = e.Open())
                    using (FileStream fs = new FileStream(full, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 20))
                    {
                        byte[] buf = new byte[1 << 17];
                        int n;
                        while ((n = es.Read(buf, 0, buf.Length)) > 0)
                        {
                            ct.ThrowIfCancellationRequested();
                            fs.Write(buf, 0, n);
                        }
                    }
                    doneUncomp += e.Length;
                    if (sw.ElapsedMilliseconds >= 150)
                    {
                        sw.Restart();
                        double frac = totalUncomp > 0 ? 0.86 + 0.12 * (double)doneUncomp / (double)totalUncomp : 0.93;
                        ReportEx(progress, "extract", (Ui.En ? "Extracting: " : "Распаковка: ") + FmtMb(doneUncomp) + " / " + FmtMb(totalUncomp) + (Ui.En ? " MB" : " МБ"),
                            frac, doneUncomp, totalUncomp, 0, -1);
                    }
                }
            }

            // ---- validate staging
            ct.ThrowIfCancellationRequested();
            string stagedExe = Path.Combine(staging, rel.Exe);
            if (!File.Exists(stagedExe))
            {
                throw new IOException(Ui.L("В архиве нет " + rel.Exe + " — установка отменена, старая версия не тронута.",
                    rel.Exe + " is missing in the archive - installation cancelled, the old version was not touched."));
            }

            // ---- swap into installDir
            ReportEx(progress, "commit", Ui.L("Установка файлов…", "Installing files…"), 0.985, 0, 0, 0, -1);
            string[] oldNames = new string[] { "ExoWorld", "Engine", "ExoWorld.exe", "Play_ExoWorld.bat", "ExoWorld.version", "NOTICES.txt", "Manifest_DebugFiles_Win64.txt", "Manifest_NonUFSFiles_Win64.txt", "Manifest_UFSFiles_Win64.txt" };
            foreach (string name in oldNames)
            {
                string p = Path.Combine(installDir, name);
                try
                {
                    if (Directory.Exists(p)) Directory.Delete(p, true);
                    else if (File.Exists(p)) File.Delete(p);
                }
                catch (Exception ex)
                {
                    AppPaths.Log("Swap: could not remove old " + p + ": " + ex.Message);
                    throw new IOException(Ui.L("Не удалось удалить старый файл " + p + " (возможно, игра ещё запущена). Закройте ExoWorld и повторите.\n",
                        "Could not remove the old file " + p + " (the game may still be running). Close ExoWorld and try again.\n") + ex.Message);
                }
            }
            foreach (string d in Directory.GetDirectories(staging))
            {
                Directory.Move(d, Path.Combine(installDir, Path.GetFileName(d)));
            }
            foreach (string f in Directory.GetFiles(staging))
            {
                string dst = Path.Combine(installDir, Path.GetFileName(f));
                if (File.Exists(dst)) File.Delete(dst);
                File.Move(f, dst);
            }
            File.WriteAllText(Path.Combine(installDir, "ExoWorld.version"), rel.Version + "\r\n" + rel.Tag + "\r\n", Encoding.UTF8);
            File.WriteAllText(Path.Combine(installDir, "Play_ExoWorld.bat"),
                "@echo off\r\nrem ExoWorld launcher (installed by ExoWorldLauncher)\r\nrem Stage 5.6: starts without -windowed/-ResX so the game uses its saved settings (default: borderless fullscreen)\r\ncd /d \"%~dp0\"\r\nstart \"\" \"ExoWorld.exe\"\r\n", Encoding.ASCII);
            DeleteDirSafe(staging);
            DeleteDirSafe(tempRoot);
            AppPaths.Log("Install done: version=" + rel.Version + " dir=" + installDir);
            ReportEx(progress, "done", Ui.L("Установлено: ExoWorld " + rel.Version, "Installed: ExoWorld " + rel.Version), 1.0, totalBytes, totalBytes, 0, -1);
        }
    }

    // ======================================================================================================== launcher self-update
    internal sealed class LauncherUpdateInfo
    {
        public string Version = "";
        public string Sha256 = "";
        public string Url = "";
        public long Size;

        /// <summary>Returns null when the manifest has no launcherVersion (old manifest -> skip silently).</summary>
        public static LauncherUpdateInfo FromManifest(string json, string manifestUrl)
        {
            Dictionary<string, object> root = MiniJson.AsObj(MiniJson.Parse(json));
            if (root == null) return null;
            string ver = MiniJson.GetStr(root, "launcherVersion", "").Trim().TrimStart('v', 'V');
            if (ver.Length == 0) return null;
            LauncherUpdateInfo i = new LauncherUpdateInfo();
            i.Version = ver;
            i.Sha256 = MiniJson.GetStr(root, "launcherSha256", "").Trim().ToLowerInvariant();
            i.Size = (long)MiniJson.GetNum(root, "launcherSize", 0);
            string url = MiniJson.GetStr(root, "launcherUrl", "").Trim();
            if (url.Length > 0) i.Url = ReleaseInfo.ResolveUrl(manifestUrl, url);
            else i.Url = ReleaseInfo.AssetUrl(manifestUrl, "ExoWorldLauncher.exe");
            return i;
        }
    }

    internal static class LauncherUpdater
    {
        public static LauncherUpdateInfo Fetch(string manifestUrl)
        {
            string json = UpdateService.GetString(manifestUrl, 20);
            return LauncherUpdateInfo.FromManifest(json, manifestUrl);
        }

        public static bool IsNewer(LauncherUpdateInfo info)
        {
            return info != null && info.Version.Length > 0 && UpdateService.CompareVersions(info.Version, LauncherInfo.Version) > 0;
        }

        /// <summary>Downloads the new launcher exe and verifies size + SHA-256. Throws on any mismatch / IO error.</summary>
        public static void Download(LauncherUpdateInfo info, string destPath, Action<long, long, long, int> progress, CancellationToken ct)
        {
            if (string.IsNullOrEmpty(info.Sha256) || info.Sha256.Length != 64)
            {
                throw new InvalidDataException(Ui.L("в манифесте нет корректного launcherSha256", "manifest has no valid launcherSha256"));
            }
            if (string.IsNullOrEmpty(info.Url)) throw new InvalidDataException("launcher URL is empty");
            AppPaths.Log("SelfUpdate: downloading " + info.Url + " -> " + destPath);
            try { if (File.Exists(destPath)) File.Delete(destPath); } catch { }
            using (HttpClient http = UpdateService.MakeClient())
            using (CancellationTokenSource cts = CancellationTokenSource.CreateLinkedTokenSource(ct))
            {
                cts.CancelAfter(TimeSpan.FromMinutes(10));
                using (HttpResponseMessage resp = http.GetAsync(info.Url, HttpCompletionOption.ResponseHeadersRead, cts.Token).GetAwaiter().GetResult())
                {
                    if (!resp.IsSuccessStatusCode)
                    {
                        throw new IOException("HTTP " + (int)resp.StatusCode + " " + resp.ReasonPhrase);
                    }
                    long total = info.Size > 0 ? info.Size : (resp.Content.Headers.ContentLength.HasValue ? resp.Content.Headers.ContentLength.Value : 0);
                    long done = 0;
                    using (Stream s = resp.Content.ReadAsStreamAsync().GetAwaiter().GetResult())
                    using (FileStream fs = new FileStream(destPath, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 16))
                    {
                        byte[] buf = new byte[1 << 16];
                        Stopwatch sw = Stopwatch.StartNew();
                        Stopwatch totalSw = Stopwatch.StartNew();
                        while (true)
                        {
                            cts.Token.ThrowIfCancellationRequested();
                            int n = s.ReadAsync(buf, 0, buf.Length, cts.Token).GetAwaiter().GetResult();
                            if (n <= 0) break;
                            fs.Write(buf, 0, n);
                            done += n;
                            if (done > (long)256 * 1024 * 1024) throw new IOException("launcher file is unexpectedly large");
                            if (sw.ElapsedMilliseconds >= 100)
                            {
                                sw.Restart();
                                long speed = totalSw.Elapsed.TotalSeconds > 0.05 ? (long)(done / totalSw.Elapsed.TotalSeconds) : 0;
                                int eta = (speed > 0 && total > 0) ? (int)Math.Max(0, (total - done) / speed) : -1;
                                if (progress != null) progress(done, total, speed, eta);
                            }
                        }
                    }
                    long actualLen = new FileInfo(destPath).Length;
                    if (info.Size > 0 && actualLen != info.Size)
                    {
                        try { File.Delete(destPath); } catch { }
                        throw new InvalidDataException(Ui.L("размер загруженного лаунчера не совпал: " + actualLen + " вместо " + info.Size, "downloaded launcher size mismatch: " + actualLen + " instead of " + info.Size));
                    }
                    string sha = UpdateService.Sha256File(destPath);
                    if (!string.Equals(sha, info.Sha256, StringComparison.OrdinalIgnoreCase))
                    {
                        try { File.Delete(destPath); } catch { }
                        throw new InvalidDataException(Ui.L("SHA-256 загруженного лаунчера не совпал", "downloaded launcher SHA-256 mismatch"));
                    }
                    AppPaths.Log("SelfUpdate: verified " + info.Version + " size=" + info.Size + " sha256=" + sha);
                    if (progress != null) progress(done, total > 0 ? total : done, 0, 0);
                }
            }
        }

        public static string CurrentExePath()
        {
            try { return Process.GetCurrentProcess().MainModule.FileName; } catch { }
            try { return Application.ExecutablePath; } catch { }
            return Assembly.GetExecutingAssembly().Location;
        }

        private static string RestartArgs()
        {
            string args = "--updated";
            try
            {
                string extra = Environment.GetEnvironmentVariable("EXO_LAUNCHER_RESTART_ARGS");
                if (!string.IsNullOrEmpty(extra)) args += " " + extra;
            }
            catch { }
            return args;
        }

        private static void StartDetached(string exe, string args, string workDir)
        {
            ProcessStartInfo psi = new ProcessStartInfo(exe, args);
            psi.WorkingDirectory = workDir;
            psi.UseShellExecute = true;
            Process.Start(psi);
        }

        /// <summary>
        /// Replaces the running launcher exe with the verified downloaded file (atomic rename in the same folder,
        /// rollback on failure). If the exe folder is not writable (e.g. Program Files) a per-user fallback copy is
        /// installed to %LOCALAPPDATA%\Programs\ExoWorld Launcher and started instead. Starts the new process and
        /// returns its path, or null with error set.
        /// </summary>
        public static string Apply(string downloadedExe, out bool fallback, out string error)
        {
            fallback = false;
            error = null;
            string cur = CurrentExePath();
            string dir = Path.GetDirectoryName(cur);
            string name = Path.GetFileName(cur);
            string staged = Path.Combine(dir, name + ".new");
            string old = Path.Combine(dir, Path.GetFileNameWithoutExtension(cur) + ".old.exe");
            try
            {
                try { if (File.Exists(old)) File.Delete(old); } catch { }
                File.Copy(downloadedExe, staged, true);
            }
            catch (Exception ex)
            {
                AppPaths.Log("SelfUpdate: cannot stage in " + dir + ": " + ex.Message);
                return InstallFallback(downloadedExe, cur, out fallback, out error);
            }
            try
            {
                File.Move(cur, old);
                try
                {
                    File.Move(staged, cur);
                }
                catch (Exception exMove)
                {
                    try { File.Move(old, cur); } catch { }
                    try { if (File.Exists(staged)) File.Delete(staged); } catch { }
                    AppPaths.Log("SelfUpdate: replace failed, rolled back: " + exMove.Message);
                    return InstallFallback(downloadedExe, cur, out fallback, out error);
                }
                try { if (File.Exists(downloadedExe) && !string.Equals(downloadedExe, cur, StringComparison.OrdinalIgnoreCase)) File.Delete(downloadedExe); } catch { }
                AppPaths.Log("SelfUpdate: replaced " + cur + " (old kept as " + old + " until next start)");
                StartDetached(cur, RestartArgs(), dir);
                return cur;
            }
            catch (Exception ex)
            {
                AppPaths.Log("SelfUpdate: rename failed in " + dir + ": " + ex.Message);
                try { if (File.Exists(staged)) File.Delete(staged); } catch { }
                return InstallFallback(downloadedExe, cur, out fallback, out error);
            }
        }

        private static string InstallFallback(string downloadedExe, string cur, out bool fallback, out string error)
        {
            fallback = true;
            error = null;
            try
            {
                string fbDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs", "ExoWorld Launcher");
                string fbExe = Path.Combine(fbDir, "ExoWorldLauncher.exe");
                if (string.Equals(Path.GetFullPath(fbExe), Path.GetFullPath(cur), StringComparison.OrdinalIgnoreCase))
                {
                    error = Ui.L("нет прав на запись в папку лаунчера: ", "no write access to the launcher folder: ") + Path.GetDirectoryName(cur);
                    return null;
                }
                Directory.CreateDirectory(fbDir);
                try { File.Copy(downloadedExe, fbExe, true); } catch { File.Copy(downloadedExe, fbExe, true); }
                AppPaths.Log("SelfUpdate: fallback install to " + fbExe);
                StartDetached(fbExe, RestartArgs(), fbDir);
                return fbExe;
            }
            catch (Exception ex)
            {
                error = ex.Message;
                AppPaths.Log("SelfUpdate: fallback failed: " + ex.Message);
                return null;
            }
        }

        /// <summary>Best-effort cleanup of leftovers: &lt;name&gt;.old.exe, &lt;name&gt;.exe.new and ExoWorldLauncher-*.exe in TEMP.</summary>
        public static void CleanupLeftovers()
        {
            try
            {
                string cur = CurrentExePath();
                string dir = Path.GetDirectoryName(cur);
                string old = Path.Combine(dir, Path.GetFileNameWithoutExtension(cur) + ".old.exe");
                if (File.Exists(old)) { File.Delete(old); AppPaths.Log("SelfUpdate: removed leftover " + old); }
                string staged = Path.Combine(dir, Path.GetFileName(cur) + ".new");
                if (File.Exists(staged)) File.Delete(staged);
            }
            catch { }
            try
            {
                string pattern = "ExoWorldLauncher-*.exe";
                foreach (string f in Directory.GetFiles(Path.GetTempPath(), pattern))
                {
                    try
                    {
                        if ((DateTime.UtcNow - File.GetLastWriteTimeUtc(f)).TotalHours < 12) continue;
                        File.Delete(f);
                    }
                    catch { }
                }
            }
            catch { }
        }
    }

    // ======================================================================================================== UI helpers
    internal static class Ui
    {
        public static bool En;
        public static float Scale = 1f; // device pixels per design pixel (96 DPI = 1.0)

        public static readonly Color Bg = Color.FromArgb(11, 15, 20);
        public static readonly Color Bg2 = Color.FromArgb(17, 23, 32);
        public static readonly Color Card = Color.FromArgb(21, 27, 35);
        public static readonly Color Card2 = Color.FromArgb(15, 20, 27);
        public static readonly Color CardBorder = Color.FromArgb(38, 50, 64);
        public static readonly Color CardBorderHi = Color.FromArgb(62, 82, 106);
        public static readonly Color Accent = Color.FromArgb(255, 122, 26);
        public static readonly Color AccentHi = Color.FromArgb(255, 154, 72);
        public static readonly Color AccentDeep = Color.FromArgb(214, 88, 12);
        public static readonly Color AccentDim = Color.FromArgb(120, 62, 20);
        public static readonly Color TextMain = Color.FromArgb(242, 245, 248);
        public static readonly Color TextDim = Color.FromArgb(139, 152, 168);
        public static readonly Color TextMute = Color.FromArgb(96, 110, 128);
        public static readonly Color Green = Color.FromArgb(56, 210, 122);
        public static readonly Color Yellow = Color.FromArgb(255, 196, 64);
        public static readonly Color Red = Color.FromArgb(255, 96, 96);
        public static readonly Color Blue = Color.FromArgb(96, 165, 250);
        public static readonly Color BtnDark = Color.FromArgb(28, 37, 49);

        public static string L(string ru, string en) { return En ? en : ru; }

        public static int Px(float designPx) { return (int)Math.Round(designPx * Scale); }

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
            return Color.FromArgb(
                (int)Math.Round(a.R + (b.R - a.R) * t),
                (int)Math.Round(a.G + (b.G - a.G) * t),
                (int)Math.Round(a.B + (b.B - a.B) * t));
        }

        /// <summary>Design-pixel font (render with a Graphics transformed by Ui.Scale, or real pixels when unscaled).</summary>
        public static Font F(float px, FontStyle style)
        {
            return new Font("Segoe UI", px, style, GraphicsUnit.Pixel);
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
                if (borderWidth > 0f)
                {
                    using (Pen p = new Pen(border, borderWidth)) g.DrawPath(p, gp);
                }
            }
        }

        /// <summary>Card with subtle top highlight line and drop shadow (drawn as a soft offset rectangle).</summary>
        public static void CardBox(Graphics g, RectangleF r, float radius)
        {
            using (GraphicsPath sh = RoundRect(new RectangleF(r.X + 1f, r.Y + 3f, r.Width - 2f, r.Height), radius))
            using (SolidBrush sb = new SolidBrush(Color.FromArgb(70, 0, 0, 0))) g.FillPath(sb, sh);
            using (GraphicsPath gp = RoundRect(r, radius))
            {
                using (LinearGradientBrush lg = new LinearGradientBrush(new RectangleF(r.X, r.Y - 1f, r.Width, r.Height + 2f), Color.FromArgb(27, 35, 46), Color.FromArgb(19, 25, 33), 90f))
                    g.FillPath(lg, gp);
                using (Pen p = new Pen(CardBorder, 1f)) g.DrawPath(p, gp);
            }
            // faint top highlight
            using (Pen hl = new Pen(Color.FromArgb(26, 255, 255, 255), 1f))
            {
                g.DrawLine(hl, r.X + radius, r.Y + 1f, r.Right - radius, r.Y + 1f);
            }
        }

        public static void Text(Graphics g, string text, Font f, Color c, float x, float y, float w, float h,
            StringAlignment hAlign, StringAlignment vAlign, bool wrap, bool ellipsis)
        {
            if (string.IsNullOrEmpty(text)) return;
            using (SolidBrush b = new SolidBrush(c))
            using (StringFormat sf = new StringFormat(StringFormat.GenericTypographic))
            {
                sf.Alignment = hAlign;
                sf.LineAlignment = vAlign;
                if (wrap)
                {
                    if (ellipsis) sf.Trimming = StringTrimming.EllipsisCharacter;
                }
                else
                {
                    sf.FormatFlags |= StringFormatFlags.NoWrap;
                    sf.Trimming = ellipsis ? StringTrimming.EllipsisCharacter : StringTrimming.None;
                }
                g.DrawString(text, f, b, new RectangleF(x, y, w, h), sf);
            }
        }

        public static SizeF Measure(Graphics g, string text, Font f)
        {
            if (string.IsNullOrEmpty(text)) return SizeF.Empty;
            using (StringFormat sf = new StringFormat(StringFormat.GenericTypographic))
            {
                sf.FormatFlags |= StringFormatFlags.NoWrap;
                return g.MeasureString(text, f, 10000, sf);
            }
        }

        public static void Pill(Graphics g, float x, float y, float h, string text, Font f, Color col, Color fill, Color border)
        {
            SizeF ts = Measure(g, text, f);
            float w = ts.Width + h + 6f;
            FillRound(g, new RectangleF(x, y, w, h), h / 2f, fill, border, 1f);
            Text(g, text, f, col, x + h * 0.55f, y, w, h, StringAlignment.Near, StringAlignment.Center, false, false);
        }

        /// <summary>Small vector icons drawn with GDI+ (crisp at any DPI).</summary>
        public static void Glyph(Graphics g, string kind, float cx, float cy, float size, Color col)
        {
            float r = size / 2f;
            using (Pen p = new Pen(col, Math.Max(1.6f, size * 0.13f)))
            {
                p.StartCap = LineCap.Round; p.EndCap = LineCap.Round; p.LineJoin = LineJoin.Round;
                using (SolidBrush b = new SolidBrush(col))
                {
                    switch (kind)
                    {
                        case "play":
                            {
                                PointF[] tri = new PointF[] { new PointF(cx - r * 0.55f, cy - r * 0.85f), new PointF(cx + r * 0.95f, cy), new PointF(cx - r * 0.55f, cy + r * 0.85f) };
                                g.FillPolygon(b, tri);
                                break;
                            }
                        case "down":
                            {
                                g.DrawLine(p, cx, cy - r * 0.9f, cx, cy + r * 0.35f);
                                g.DrawLines(p, new PointF[] { new PointF(cx - r * 0.6f, cy - r * 0.15f), new PointF(cx, cy + r * 0.45f), new PointF(cx + r * 0.6f, cy - r * 0.15f) });
                                g.DrawLine(p, cx - r * 0.85f, cy + r * 0.9f, cx + r * 0.85f, cy + r * 0.9f);
                                break;
                            }
                        case "up":
                            {
                                g.DrawLine(p, cx, cy + r * 0.9f, cx, cy - r * 0.35f);
                                g.DrawLines(p, new PointF[] { new PointF(cx - r * 0.6f, cy + r * 0.15f), new PointF(cx, cy - r * 0.45f), new PointF(cx + r * 0.6f, cy + r * 0.15f) });
                                g.DrawLine(p, cx - r * 0.85f, cy + r * 0.9f, cx + r * 0.85f, cy + r * 0.9f);
                                break;
                            }
                        case "check":
                            {
                                g.DrawLines(p, new PointF[] { new PointF(cx - r * 0.8f, cy + r * 0.05f), new PointF(cx - r * 0.2f, cy + r * 0.65f), new PointF(cx + r * 0.85f, cy - r * 0.6f) });
                                break;
                            }
                        case "x":
                            {
                                g.DrawLine(p, cx - r * 0.7f, cy - r * 0.7f, cx + r * 0.7f, cy + r * 0.7f);
                                g.DrawLine(p, cx + r * 0.7f, cy - r * 0.7f, cx - r * 0.7f, cy + r * 0.7f);
                                break;
                            }
                        case "minus":
                            {
                                g.DrawLine(p, cx - r * 0.75f, cy, cx + r * 0.75f, cy);
                                break;
                            }
                        case "retry":
                            {
                                RectangleF arc = new RectangleF(cx - r * 0.8f, cy - r * 0.8f, r * 1.6f, r * 1.6f);
                                g.DrawArc(p, arc, -50f, 300f);
                                g.DrawLines(p, new PointF[] { new PointF(cx + r * 0.15f, cy - r * 0.95f), new PointF(cx + r * 0.72f, cy - r * 0.55f), new PointF(cx + r * 0.1f, cy - r * 0.22f) });
                                break;
                            }
                        case "refresh":
                            {
                                RectangleF arc = new RectangleF(cx - r * 0.8f, cy - r * 0.8f, r * 1.6f, r * 1.6f);
                                g.DrawArc(p, arc, -70f, 250f);
                                g.DrawArc(p, arc, 110f, 250f);
                                g.DrawLines(p, new PointF[] { new PointF(cx + r * 0.35f, cy - r * 1.0f), new PointF(cx + r * 0.86f, cy - r * 0.5f), new PointF(cx + r * 0.2f, cy - r * 0.32f) });
                                g.DrawLines(p, new PointF[] { new PointF(cx - r * 0.35f, cy + r * 1.0f), new PointF(cx - r * 0.86f, cy + r * 0.5f), new PointF(cx - r * 0.2f, cy + r * 0.32f) });
                                break;
                            }
                        case "folder":
                            {
                                g.DrawLines(p, new PointF[] { new PointF(cx - r * 0.9f, cy - r * 0.55f), new PointF(cx - r * 0.25f, cy - r * 0.55f), new PointF(cx - r * 0.05f, cy - r * 0.25f), new PointF(cx + r * 0.9f, cy - r * 0.25f) });
                                g.DrawRectangle(p, cx - r * 0.9f, cy - r * 0.25f, r * 1.8f, r * 0.95f);
                                break;
                            }
                    }
                }
            }
        }

        /// <summary>Vector ExoWorld mark: rounded dark tile, orange planet with ring and a small moon.</summary>
        public static void Logo(Graphics g, RectangleF r, bool withTile)
        {
            if (withTile)
            {
                FillRound(g, r, r.Width * 0.26f, Color.FromArgb(24, 31, 41), Color.FromArgb(46, 60, 78), 1f);
            }
            float s = r.Width * (withTile ? 0.62f : 0.9f);
            float cx = r.X + r.Width / 2f, cy = r.Y + r.Height / 2f;
            float pr = s * 0.36f;
            // ring (behind)
            GraphicsState st = g.Save();
            g.TranslateTransform(cx, cy);
            g.RotateTransform(-22f);
            using (Pen ring = new Pen(Color.FromArgb(200, 255, 150, 70), Math.Max(1.4f, s * 0.075f)))
            {
                g.DrawEllipse(ring, -s * 0.62f, -s * 0.2f, s * 1.24f, s * 0.4f);
            }
            g.Restore(st);
            using (GraphicsPath pc = new GraphicsPath())
            {
                pc.AddEllipse(cx - pr, cy - pr, pr * 2f, pr * 2f);
                using (LinearGradientBrush pg = new LinearGradientBrush(new RectangleF(cx - pr, cy - pr, pr * 2f, pr * 2f), Color.FromArgb(255, 168, 82), Color.FromArgb(214, 84, 12), 55f))
                    g.FillPath(pg, pc);
                using (Pen rim = new Pen(Color.FromArgb(255, 190, 130), 1f)) g.DrawPath(rim, pc);
            }
            using (SolidBrush sh = new SolidBrush(Color.FromArgb(46, 10, 6, 2)))
            {
                g.FillEllipse(sh, cx - pr * 0.35f, cy - pr * 0.25f, pr * 1.1f, pr * 0.55f);
            }
            // ring (front arc)
            st = g.Save();
            g.TranslateTransform(cx, cy);
            g.RotateTransform(-22f);
            using (Pen ring = new Pen(Color.FromArgb(235, 255, 170, 100), Math.Max(1.4f, s * 0.075f)))
            {
                g.DrawArc(ring, -s * 0.62f, -s * 0.2f, s * 1.24f, s * 0.4f, 15f, 150f);
            }
            g.Restore(st);
            using (SolidBrush moon = new SolidBrush(Color.FromArgb(235, 255, 226, 190)))
            {
                g.FillEllipse(moon, cx + s * 0.36f, cy - s * 0.5f, s * 0.11f, s * 0.11f);
            }
        }
    }

    // ======================================================================================================== flat animated button
    internal sealed class FlatBtn : Button
    {
        public bool Primary;
        public bool Danger;
        public float Radius = 10f;
        public float FontPx = 13f;
        public string GlyphKind = "";
        private float hoverT;
        private bool hover, pressed;
        private System.Windows.Forms.Timer _anim;

        public FlatBtn()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            FlatStyle = FlatStyle.Flat;
            FlatAppearance.BorderSize = 0;
            BackColor = Color.FromArgb(8, 11, 16);
            ForeColor = Ui.TextMain;
            Cursor = Cursors.Hand;
            TabStop = false;
            _anim = new System.Windows.Forms.Timer();
            _anim.Interval = 15;
            _anim.Tick += delegate
            {
                float target = (hover && Enabled) ? 1f : 0f;
                float step = 0.14f;
                if (hoverT < target) hoverT = Math.Min(target, hoverT + step);
                else if (hoverT > target) hoverT = Math.Max(target, hoverT - step);
                Invalidate();
                if (Math.Abs(hoverT - target) < 0.001f) _anim.Stop();
            };
        }

        public void SetText(string text)
        {
            if (Text != text) { Text = text; Invalidate(); }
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
            g.ScaleTransform(Ui.Scale, Ui.Scale);
            float w = Width / Ui.Scale, h = Height / Ui.Scale;
            float t = hoverT;
            float pr = (pressed && Enabled) ? 1f : 0f;

            Color top, bot, border, textCol;
            if (!Enabled)
            {
                top = Primary ? Color.FromArgb(74, 54, 38) : Color.FromArgb(24, 30, 39);
                bot = top;
                border = Ui.CardBorder;
                textCol = Color.FromArgb(120, 130, 142);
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
                Color b0 = Color.FromArgb(46, 25, 27);
                Color b1 = Color.FromArgb(72, 34, 36);
                bot = top = Ui.Blend(b0, b1, t);
                top = Ui.Blend(top, Color.FromArgb(120, 48, 50), pr);
                border = Ui.Blend(Color.FromArgb(84, 44, 46), Color.FromArgb(170, 72, 74), Math.Max(t, pr));
                textCol = Color.FromArgb(255, 190, 190);
            }
            else
            {
                bot = top = Ui.Blend(Color.FromArgb(28, 37, 49), Color.FromArgb(40, 53, 70), t);
                top = Ui.Blend(top, Color.FromArgb(22, 30, 40), pr);
                border = Ui.Blend(Color.FromArgb(48, 63, 82), Color.FromArgb(88, 112, 142), Math.Max(t, pr));
                textCol = Ui.TextMain;
            }

            RectangleF r = new RectangleF(0.5f, 0.5f, w - 1f, h - 1f);
            if (Enabled && Primary)
            {
                // soft outer glow on hover
                using (GraphicsPath glow = Ui.RoundRect(new RectangleF(-1.5f, -0.5f, w + 3f, h + 3f), Radius + 2f))
                using (Pen gp = new Pen(Ui.A(Ui.Accent, (int)(22 + 46 * t)), 2.5f)) g.DrawPath(gp, glow);
            }
            using (GraphicsPath gp = Ui.RoundRect(r, Radius))
            {
                if (top == bot)
                {
                    using (SolidBrush b = new SolidBrush(top)) g.FillPath(b, gp);
                }
                else
                {
                    using (LinearGradientBrush lg = new LinearGradientBrush(new RectangleF(0, 0, w, h + 1f), top, bot, 90f)) g.FillPath(lg, gp);
                }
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
                float x0 = (w - total) / 2f;
                float cy = h / 2f + pr;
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

    // ======================================================================================================== main window
    internal sealed class MainForm : Form
    {
        private const int WM_NCLBUTTONDOWN = 0xA1;
        private const int WM_NCHITTEST = 0x84;
        private const int WM_GETMINMAXINFO = 0x24;
        private const int HTCAPTION = 2, HTCLIENT = 1, HTLEFT = 10, HTRIGHT = 11, HTTOP = 12, HTTOPLEFT = 13, HTTOPRIGHT = 14, HTBOTTOM = 15, HTBOTTOMLEFT = 16, HTBOTTOMRIGHT = 17;
        [StructLayout(LayoutKind.Sequential)] private struct POINT { public int X, Y; }
        [StructLayout(LayoutKind.Sequential)] private struct MINMAXINFO { public POINT ptReserved, ptMaxSize, ptMaxPosition, ptMinTrackSize, ptMaxTrackSize; }
        [DllImport("user32.dll")] private static extern bool ReleaseCapture();
        [DllImport("user32.dll")] private static extern IntPtr SendMessage(IntPtr hWnd, int msg, int wParam, int lParam);
        [DllImport("uxtheme.dll", CharSet = CharSet.Unicode)] private static extern int SetWindowTheme(IntPtr hWnd, string subAppName, string subIdList);

        // design-space minimum window size
        private const float MinW = 900f, MinH = 712f, DefaultW = 980f, DefaultH = 720f;

        private bool _en;
        private readonly bool _skipLauncherUpdate;
        private string _installDir;
        private string _installedVersion; // null = not installed
        private ReleaseInfo _latest;
        private string _checkError = "";
        private bool _checking;
        private bool _busy;
        private UpdateProgress _progress;
        private string _statusText = "";
        private Color _statusColor = Ui.TextDim;
        private string _installError = "";
        private DateTime _lastUiUpdate = DateTime.MinValue;
        private CancellationTokenSource _cts;
        private System.Windows.Forms.Timer _retryTimer;
        private System.Windows.Forms.Timer _animTimer;
        private int _autoTries;
        private const int MaxAutoTries = 120; // 120 x 5 s = 10 min of automatic retries while the release is not published yet
        private float _fade;
        private string _diskLine = "";
        private bool _diskWarn;
        private DateTime _diskLineAt = DateTime.MinValue;
        private bool _closingForUpdate;

        // launcher self-update state
        private LauncherUpdateInfo _luInfo;
        private string _luState = "none"; // none | checking | available | downloading | ready | applying | failed
        private string _luError = "";
        private double _luFrac;
        private long _luDone, _luTotal, _luSpeed;
        private int _luEta = -1;
        private string _luTempFile = "";
        private DateTime _luReadyUtc;
        private bool _luApplyStarted;
        private bool _bannerShown;

        // custom title bar hit areas (design coords)
        private RectangleF _rcClose, _rcMin, _rcLang;
        private string _hoverBtn = "";

        // design-space card rects
        private RectangleF _rcBanner, _rcStatus, _rcFolder, _rcOptions, _rcNotes;

        private FlatBtn _btnPrimary;
        private FlatBtn _btnPlay;
        private FlatBtn _btnCheck;
        private FlatBtn _btnCancel;
        private FlatBtn _btnFolder;
        private FlatBtn _btnBanner;
        private CheckBox _chkAutoLaunch;
        private CheckBox _chkAutoUpdate;
        private TextBox _txtNotes;
        private LinkLabel _linkReleases;
        private LinkLabel _linkReadme;

        // cached fonts (design-pixel sizes, rendered through the Graphics scale transform)
        private Font fTitle, fTag, fBadge, fPill, fLbl, fVal, fValSm, fMsg, fInfo, fTiny, fCardTitle, fBanner, fPath, fIcon;
        private readonly float[][] _stars = new float[44][];

        public MainForm(string installDirArg, bool en, bool updated)
        {
            _en = en; Ui.En = en;
            _skipLauncherUpdate = updated;
            _installDir = !string.IsNullOrEmpty(installDirArg) ? installDirArg : AppPaths.LoadInstallDir();
            _installedVersion = UpdateService.InstalledVersion(_installDir);
            Text = "ExoWorld Launcher";
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.Manual;
            AutoScaleMode = AutoScaleMode.None;
            BackColor = Ui.Bg;
            DoubleBuffered = true;
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            fTitle = Ui.F(33f, FontStyle.Bold);
            fTag = Ui.F(9.5f, FontStyle.Bold);
            fBadge = Ui.F(8.5f, FontStyle.Bold);
            fPill = Ui.F(8.8f, FontStyle.Bold);
            fLbl = Ui.F(8.4f, FontStyle.Bold);
            fVal = Ui.F(19f, FontStyle.Bold);
            fValSm = Ui.F(12f, FontStyle.Bold);
            fMsg = Ui.F(11f, FontStyle.Regular);
            fInfo = Ui.F(9.6f, FontStyle.Regular);
            fTiny = Ui.F(9.2f, FontStyle.Regular);
            fCardTitle = Ui.F(11.5f, FontStyle.Bold);
            fBanner = Ui.F(10.8f, FontStyle.Bold);
            fPath = Ui.F(11.5f, FontStyle.Regular);
            fIcon = Ui.F(12.5f, FontStyle.Bold);

            Random rng = new Random(103);
            for (int i = 0; i < _stars.Length; i++)
            {
                _stars[i] = new float[] { (float)rng.NextDouble(), (float)rng.NextDouble(), 0.8f + (float)rng.NextDouble() * 1.3f, 40f + rng.Next(150) };
            }

            // ---- window size / position (remembered between runs)
            Rectangle wa = Screen.PrimaryScreen.WorkingArea;
            int cw = Ui.Px(DefaultW), ch = Ui.Px(DefaultH);
            if (AppPaths.WinW > 0 && AppPaths.WinH > 0)
            {
                cw = Math.Max(Ui.Px(MinW), Math.Min(AppPaths.WinW, wa.Width));
                ch = Math.Max(Ui.Px(MinH), Math.Min(AppPaths.WinH, wa.Height));
            }
            ClientSize = new Size(cw, ch);
            int lx = wa.Left + (wa.Width - Width) / 2, ly = wa.Top + (wa.Height - Height) / 2;
            if (AppPaths.WinX != int.MinValue && AppPaths.WinY != int.MinValue)
            {
                Rectangle test = new Rectangle(AppPaths.WinX, AppPaths.WinY, Width, Height);
                if (Screen.PrimaryScreen.WorkingArea.IntersectsWith(test)) { lx = AppPaths.WinX; ly = AppPaths.WinY; }
            }
            Location = new Point(lx, ly);

            // ---- child controls
            _btnPrimary = NewBtn("", true, 14.5f, "");
            _btnPrimary.Click += delegate { OnPrimary(); };
            _btnPlay = NewBtn(T("Играть", "Play"), false, 13f, "play");
            _btnPlay.Click += delegate { OnPlay(); };
            _btnCheck = NewBtn(T("Проверить обновления", "Check for updates"), false, 11.2f, "refresh");
            _btnCheck.Click += delegate { _autoTries = 0; StartCheck(); };
            _btnCancel = NewBtn(T("Отмена", "Cancel"), false, 12f, "x");
            _btnCancel.Danger = true;
            _btnCancel.Click += delegate { OnCancel(); };
            _btnFolder = NewBtn(T("Обзор…", "Browse…"), false, 10.2f, "folder");
            _btnFolder.Radius = 8f;
            _btnFolder.BackColor = Color.FromArgb(26, 33, 44);
            _btnFolder.Click += delegate { OnChooseFolder(); };
            _btnBanner = NewBtn("", true, 10.5f, "");
            _btnBanner.Radius = 8f;
            _btnBanner.BackColor = Color.FromArgb(40, 30, 21);
            _btnBanner.Visible = false;
            _btnBanner.Click += delegate { OnBannerClick(); };

            _chkAutoLaunch = MakeCheck(T("Запустить игру после установки", "Launch the game after installation"), true);
            _chkAutoLaunch.CheckedChanged += delegate { Invalidate(); };
            _chkAutoUpdate = MakeCheck(T("Автообновление лаунчера", "Auto-update launcher"), AppPaths.AutoUpdateLauncher);
            _chkAutoUpdate.CheckedChanged += delegate
            {
                AppPaths.AutoUpdateLauncher = _chkAutoUpdate.Checked;
                AppPaths.SaveConfig();
                if (_chkAutoUpdate.Checked && _luState == "available") StartLauncherUpdateDownload();
            };

            _txtNotes = new TextBox();
            _txtNotes.Multiline = true;
            _txtNotes.ReadOnly = true;
            _txtNotes.BorderStyle = BorderStyle.None;
            _txtNotes.ScrollBars = ScrollBars.Vertical;
            _txtNotes.BackColor = Ui.Card;
            _txtNotes.ForeColor = Ui.TextDim;
            _txtNotes.TabStop = false;
            _txtNotes.WordWrap = true;
            _txtNotes.Font = new Font("Segoe UI", Ui.Px(11.5f), FontStyle.Regular, GraphicsUnit.Pixel);
            _txtNotes.HandleCreated += delegate { try { SetWindowTheme(_txtNotes.Handle, "DarkMode_Explorer", null); } catch { } };
            Controls.Add(_txtNotes);

            _linkReleases = MakeLink(T("Релизы GitHub ↗", "GitHub releases ↗"), "https://github.com/" + ReleaseInfo.Repo + "/releases");
            _linkReadme = MakeLink("README ↗", "https://github.com/" + ReleaseInfo.Repo + "#readme");

            _retryTimer = new System.Windows.Forms.Timer();
            _retryTimer.Interval = 5000;
            _retryTimer.Tick += delegate
            {
                if (_busy || _checking) return;
                if (_latest != null) { _retryTimer.Stop(); return; }
                if (_autoTries >= MaxAutoTries) { _retryTimer.Stop(); UpdateStatusFromState(); UpdateButtons(); Invalidate(); return; }
                _autoTries++;
                StartCheck();
            };
            _animTimer = new System.Windows.Forms.Timer();
            _animTimer.Interval = 33;
            _animTimer.Tick += OnAnimTick;

            Shown += delegate
            {
                _autoTries = 0;
                try { Opacity = 0.0; _fade = 0f; } catch { }
                _animTimer.Start();
                RefreshDiskLine();
                StartCheck();
                if (!_skipLauncherUpdate) StartLauncherUpdateCheck();
                UpdateButtons();
            };
            KeyPreview = true;
            KeyDown += delegate(object s, KeyEventArgs e)
            {
                if (e.KeyCode == Keys.Escape)
                {
                    if (_busy) OnCancel();
                    else Close();
                }
            };
        }

        private string T(string ru, string en) { return _en ? en : ru; }

        private CheckBox MakeCheck(string text, bool isChecked)
        {
            CheckBox c = new CheckBox();
            c.Text = text;
            c.AutoSize = true;
            c.Checked = isChecked;
            c.ForeColor = Ui.TextMain;
            c.BackColor = Color.FromArgb(24, 31, 41);
            c.Font = new Font("Segoe UI", Ui.Px(10.6f), FontStyle.Regular, GraphicsUnit.Pixel);
            c.TabStop = false;
            Controls.Add(c);
            return c;
        }

        private LinkLabel MakeLink(string text, string url)
        {
            LinkLabel l = new LinkLabel();
            l.Text = text;
            l.AutoSize = true;
            l.LinkColor = Ui.Accent;
            l.ActiveLinkColor = Ui.AccentHi;
            l.VisitedLinkColor = Ui.Accent;
            l.LinkBehavior = LinkBehavior.HoverUnderline;
            l.BackColor = Color.FromArgb(8, 11, 16);
            l.Font = new Font("Segoe UI", Ui.Px(9.6f), FontStyle.Regular, GraphicsUnit.Pixel);
            l.TabStop = false;
            l.LinkClicked += delegate { try { Process.Start(url); } catch { } };
            Controls.Add(l);
            return l;
        }

        private FlatBtn NewBtn(string text, bool primary, float fontPx, string glyph)
        {
            FlatBtn b = new FlatBtn();
            b.Text = text;
            b.Primary = primary;
            b.FontPx = fontPx;
            b.GlyphKind = glyph;
            Controls.Add(b);
            return b;
        }

        private bool IsBannerVisible()
        {
            return _luState == "available" || _luState == "downloading" || _luState == "ready" || _luState == "applying" || _luState == "failed";
        }

        // ------------------------------------------------------------------------------------------------ layout
        private void LayoutAll()
        {
            if (ClientSize.Width <= 0 || ClientSize.Height <= 0) return;
            if (_btnPrimary == null || _btnPlay == null || _btnCheck == null || _btnCancel == null || _btnFolder == null || _btnBanner == null) return;
            if (_chkAutoLaunch == null || _chkAutoUpdate == null || _txtNotes == null || _linkReleases == null || _linkReadme == null) return;
            float dw = ClientSize.Width / Ui.Scale, dh = ClientSize.Height / Ui.Scale;
            float pad = 28f;
            _rcClose = new RectangleF(dw - 48f, 0f, 48f, 44f);
            _rcMin = new RectangleF(dw - 88f, 0f, 40f, 44f);
            _rcLang = new RectangleF(dw - 150f, 9f, 52f, 26f);

            bool banner = IsBannerVisible();
            float top = 156f;
            if (banner)
            {
                _rcBanner = new RectangleF(pad, 148f, dw - 2f * pad, 48f);
                top = 208f;
            }
            else _rcBanner = RectangleF.Empty;

            float actionY = dh - 104f;
            float notesBottom = actionY - 14f;
            float leftW = Math.Min(520f, (dw - 2f * pad) * 0.56f);
            float rightX = pad + leftW + 16f;
            float rightW = Math.Max(200f, dw - pad - rightX);
            _rcStatus = new RectangleF(pad, top, leftW, 188f);
            _rcFolder = new RectangleF(pad, top + 200f, leftW, 96f);
            _rcOptions = new RectangleF(pad, top + 308f, leftW, 76f);
            _rcNotes = new RectangleF(rightX, top, rightW, Math.Max(120f, notesBottom - top));

            _btnPrimary.Bounds = Rc(pad, actionY, 300f, 52f);
            _btnPlay.Bounds = Rc(pad + 312f, actionY, 150f, 52f);
            _btnCheck.Bounds = Rc(pad + 474f, actionY, 196f, 52f);
            _btnCancel.Bounds = Rc(pad + 312f, actionY, 150f, 52f);
            _btnFolder.Bounds = Rc(_rcFolder.Right - 18f - 108f, _rcFolder.Y + 10f, 108f, 30f);
            _btnBanner.Bounds = Rc(_rcBanner.Right - 14f - 180f, _rcBanner.Y + 9f, 180f, 30f);

            _chkAutoLaunch.Location = new Point(Ui.Px(_rcOptions.X + 16f), Ui.Px(_rcOptions.Y + 10f));
            _chkAutoUpdate.Location = new Point(Ui.Px(_rcOptions.X + 16f), Ui.Px(_rcOptions.Y + 38f));

            _txtNotes.Bounds = Rc(_rcNotes.X + 18f, _rcNotes.Y + 46f, _rcNotes.Width - 36f - 2f, Math.Max(40f, _rcNotes.Height - 46f - 12f));

            // footer links (right aligned)
            Size sR = TextRenderer.MeasureText(_linkReleases.Text, _linkReleases.Font);
            Size sM = TextRenderer.MeasureText(_linkReadme.Text, _linkReadme.Font);
            int fy = Ui.Px(dh - 40f);
            int rx = Ui.Px(dw - pad) - sR.Width;
            _linkReleases.Location = new Point(rx, fy);
            _linkReadme.Location = new Point(rx - 14 - sM.Width, fy);
        }

        private Rectangle Rc(float x, float y, float w, float h)
        {
            return new Rectangle(Ui.Px(x), Ui.Px(y), Math.Max(1, Ui.Px(w)), Math.Max(1, Ui.Px(h)));
        }

        protected override void OnResize(EventArgs e)
        {
            base.OnResize(e);
            try
            {
                using (GraphicsPath gp = Ui.RoundRect(new RectangleF(0, 0, Width, Height), 13f * Ui.Scale))
                {
                    Region = new Region(gp);
                }
            }
            catch { }
            LayoutAll();
            Invalidate();
        }

        protected override void WndProc(ref Message m)
        {
            if (m.Msg == WM_GETMINMAXINFO)
            {
                try
                {
                    MINMAXINFO mmi = (MINMAXINFO)Marshal.PtrToStructure(m.LParam, typeof(MINMAXINFO));
                    mmi.ptMinTrackSize.X = Ui.Px(MinW);
                    mmi.ptMinTrackSize.Y = Ui.Px(MinH);
                    Marshal.StructureToPtr(mmi, m.LParam, true);
                    m.Result = IntPtr.Zero;
                    return;
                }
                catch { }
            }
            if (m.Msg == WM_NCHITTEST)
            {
                base.WndProc(ref m);
                if ((int)m.Result == HTCLIENT)
                {
                    int lp = (int)m.LParam;
                    Point p = PointToClient(new Point((short)(lp & 0xFFFF), (short)((lp >> 16) & 0xFFFF)));
                    int e = Ui.Px(6f);
                    bool l = p.X < e, r = p.X >= ClientSize.Width - e, t = p.Y < e, b = p.Y >= ClientSize.Height - e;
                    if (t && l) m.Result = (IntPtr)HTTOPLEFT;
                    else if (t && r) m.Result = (IntPtr)HTTOPRIGHT;
                    else if (b && l) m.Result = (IntPtr)HTBOTTOMLEFT;
                    else if (b && r) m.Result = (IntPtr)HTBOTTOMRIGHT;
                    else if (l) m.Result = (IntPtr)HTLEFT;
                    else if (r) m.Result = (IntPtr)HTRIGHT;
                    else if (t) m.Result = (IntPtr)HTTOP;
                    else if (b) m.Result = (IntPtr)HTBOTTOM;
                }
                return;
            }
            base.WndProc(ref m);
        }

        // ------------------------------------------------------------------------------------------------ title bar mouse
        private string HitTitleButton(Point client)
        {
            float x = client.X / Ui.Scale, y = client.Y / Ui.Scale;
            if (_rcClose.Contains(x, y)) return "close";
            if (_rcMin.Contains(x, y)) return "min";
            if (_rcLang.Contains(x, y)) return "lang";
            return "";
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            string hb = HitTitleButton(e.Location);
            if (hb != _hoverBtn) { _hoverBtn = hb; Invalidate(); }
        }

        protected override void OnMouseLeave(EventArgs e)
        {
            base.OnMouseLeave(e);
            if (_hoverBtn != "") { _hoverBtn = ""; Invalidate(); }
        }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            if (e.Button != MouseButtons.Left) return;
            string hb = HitTitleButton(e.Location);
            if (hb == "close") { Close(); return; }
            if (hb == "min") { WindowState = FormWindowState.Minimized; return; }
            if (hb == "lang") { ToggleLang(); return; }
            if (e.Y / Ui.Scale < 46f && e.Y / Ui.Scale >= 44f == false)
            {
                ReleaseCapture();
                SendMessage(Handle, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            }
        }

        // ------------------------------------------------------------------------------------------------ actions
        private void ToggleLang()
        {
            _en = !_en; Ui.En = _en;
            AppPaths.Lang = _en ? "en" : "ru";
            AppPaths.SaveConfig();
            _btnPlay.Text = T("Играть", "Play");
            _btnCheck.Text = T("Проверить обновления", "Check for updates");
            _btnCancel.Text = T("Отмена", "Cancel");
            _btnFolder.Text = T("Обзор…", "Browse…");
            _chkAutoLaunch.Text = T("Запустить игру после установки", "Launch the game after installation");
            _chkAutoUpdate.Text = T("Автообновление лаунчера", "Auto-update launcher");
            _linkReleases.Text = T("Релизы GitHub ↗", "GitHub releases ↗");
            UpdateStatusFromState();
            UpdateNotes();
            RefreshDiskLine();
            UpdateButtons();
            LayoutAll();
            Invalidate();
        }

        private void OnChooseFolder()
        {
            if (_busy) return;
            using (FolderBrowserDialog d = new FolderBrowserDialog())
            {
                d.Description = T("Выберите папку для установки ExoWorld", "Choose the ExoWorld installation folder");
                d.ShowNewFolderButton = true;
                try { if (Directory.Exists(_installDir)) d.SelectedPath = _installDir; } catch { }
                if (d.ShowDialog(this) == DialogResult.OK && !string.IsNullOrEmpty(d.SelectedPath))
                {
                    string nd = d.SelectedPath;
                    if (string.Equals(Path.GetFileName(nd.TrimEnd('\\', '/')), "ExoWorld", StringComparison.OrdinalIgnoreCase) == false)
                    {
                        nd = Path.Combine(nd, "ExoWorld");
                    }
                    _installDir = nd;
                    AppPaths.SaveInstallDir(_installDir);
                    _installedVersion = UpdateService.InstalledVersion(_installDir);
                    _installError = "";
                    _diskLineAt = DateTime.MinValue;
                    UpdateStatusFromState();
                    UpdateButtons();
                    Invalidate();
                }
            }
        }

        private string ErrorText(string code)
        {
            if (code == "404") return T("релиз ещё не опубликован на GitHub (404)", "the release is not published on GitHub yet (404)");
            if (code == "network") return T("нет соединения с github.com", "cannot reach github.com");
            if (code == "timeout") return T("таймаут соединения с github.com", "github.com connection timed out");
            if (code != null && code.StartsWith("http:")) return T("GitHub ответил кодом ", "GitHub returned code ") + code.Substring(5);
            return code ?? "";
        }

        private void RefreshDiskLine()
        {
            _diskLineAt = DateTime.UtcNow;
            try
            {
                string full = Path.GetFullPath(_installDir);
                string root = Path.GetPathRoot(full);
                if (string.IsNullOrEmpty(root)) { _diskLine = ""; return; }
                DriveInfo di = new DriveInfo(root);
                double freeGb = di.AvailableFreeSpace / 1073741824.0;
                long needBytes = _latest != null
                    ? (_latest.ArchiveSize + Math.Max(_latest.InstallBytes, 3200000000L) + 250L * 1024 * 1024)
                    : (long)(4.6 * 1073741824.0);
                double needGb = needBytes / 1073741824.0;
                _diskWarn = (!_busy) && di.AvailableFreeSpace > 0 && di.AvailableFreeSpace < needBytes;
                string drive = di.Name.TrimEnd('\\');
                _diskLine = T("Свободно на диске " + drive + ": " + freeGb.ToString("0.0", CultureInfo.InvariantCulture) + " ГБ  ·  требуется ~" + needGb.ToString("0.0", CultureInfo.InvariantCulture) + " ГБ",
                    "Free on drive " + drive + ": " + freeGb.ToString("0.0", CultureInfo.InvariantCulture) + " GB  ·  required ~" + needGb.ToString("0.0", CultureInfo.InvariantCulture) + " GB");
            }
            catch { _diskLine = ""; _diskWarn = false; }
        }

        private string DefaultNotes()
        {
            return T("Добро пожаловать в ExoWorld!\r\n\r\nЛаунчер скачает последнюю версию игры с GitHub, проверит контрольные суммы, распакует архив и установит игру в выбранную папку.\r\n\r\n• Докачка прерванной загрузки\r\n• Проверка SHA-256 каждой части архива и всего архива\r\n• Автоматическое обновление игры и самого лаунчера\r\n• Кнопка «Играть» запускает ExoWorld.exe напрямую\r\n\r\nНажмите «Установить игру», чтобы начать.",
                "Welcome to ExoWorld!\r\n\r\nThe launcher downloads the latest game build from GitHub, verifies checksums, extracts the archive and installs the game into the folder of your choice.\r\n\r\n• Resume of interrupted downloads\r\n• SHA-256 verification of every part and the whole archive\r\n• Automatic updates of the game and of the launcher itself\r\n• The Play button starts ExoWorld.exe directly\r\n\r\nPress \"Install game\" to begin.");
        }

        private void UpdateNotes()
        {
            if (_txtNotes == null) return;
            string notes = (_latest != null && _latest.Notes != null) ? _latest.Notes.Trim() : "";
            string txt;
            if (notes.Length > 0) txt = notes.Replace("\r\n", "\n").Replace("\n", "\r\n");
            else txt = DefaultNotes();
            if (_txtNotes.Text != txt)
            {
                _txtNotes.Text = txt;
                try { _txtNotes.Select(0, 0); } catch { }
            }
            _txtNotes.ForeColor = notes.Length > 0 ? Color.FromArgb(205, 213, 224) : Ui.TextDim;
        }

        private void StartCheck()
        {
            if (_busy || _checking) return;
            _retryTimer.Stop();
            _checking = true;
            _checkError = "";
            _installError = "";
            _statusText = T("Проверка обновлений на GitHub…", "Checking GitHub for updates…");
            _statusColor = Ui.TextDim;
            UpdateButtons();
            Invalidate();
            Thread t = new Thread(delegate()
            {
                ReleaseInfo rel = null;
                string err = null;
                try { rel = UpdateService.FetchLatest(); }
                catch (ReleaseHttpException rex) { err = rex.Status == 404 ? "404" : ("http:" + rex.Status); AppPaths.Log("FetchLatest failed: " + rex.Message); }
                catch (OperationCanceledException ex) { err = "timeout"; AppPaths.Log("FetchLatest timeout: " + ex.Message); }
                catch (Exception ex) { err = "network"; AppPaths.Log("FetchLatest failed: " + ex.Message); }
                try
                {
                    BeginInvoke((MethodInvoker)delegate
                    {
                        _checking = false;
                        if (rel != null)
                        {
                            _latest = rel;
                            _checkError = "";
                            _autoTries = 0;
                            _retryTimer.Stop();
                        }
                        else
                        {
                            _checkError = err ?? "network";
                            // Auto-retry every 5 s (e.g. while a fresh release is still uploading its latest.json)
                            if (_autoTries < MaxAutoTries) _retryTimer.Start();
                        }
                        _installedVersion = UpdateService.InstalledVersion(_installDir);
                        _diskLineAt = DateTime.MinValue;
                        UpdateStatusFromState();
                        UpdateNotes();
                        UpdateButtons();
                        Invalidate();
                    });
                }
                catch { }
            });
            t.IsBackground = true;
            t.Start();
        }

        private bool UpdateAvailable
        {
            get
            {
                if (_latest == null) return false;
                if (_installedVersion == null) return true; // fresh install counts as "install the latest"
                return UpdateService.CompareVersions(_installedVersion, _latest.Version) < 0;
            }
        }

        private void UpdateStatusFromState()
        {
            if (_checking)
            {
                _statusText = T("Проверка обновлений на GitHub…", "Checking GitHub for updates…");
                _statusColor = Ui.TextDim;
                return;
            }
            if (_latest == null)
            {
                bool retrying = _autoTries > 0 && _autoTries < MaxAutoTries;
                string tail = retrying ? T(" · повторяем проверку…", " · retrying…") : T(" · нажмите «Проверить обновления»", " · press Check for updates");
                if (_installedVersion == null)
                {
                    _statusText = T("Не удалось проверить обновления: ", "Update check failed: ") + ErrorText(_checkError) + tail;
                    _statusColor = Ui.Yellow;
                }
                else
                {
                    _statusText = T("Установлена версия " + _installedVersion + ". GitHub: ", "Installed " + _installedVersion + ". GitHub: ") + ErrorText(_checkError) + tail;
                    _statusColor = Ui.Yellow;
                }
                return;
            }
            if (_installedVersion == null)
            {
                _statusText = T("Игра не установлена. Нажмите «Установить игру» — последняя версия " + _latest.Version, "Not installed. Press Install — latest version " + _latest.Version);
                _statusColor = Ui.TextMain;
            }
            else
            {
                int cmp = UpdateService.CompareVersions(_installedVersion, _latest.Version);
                if (cmp < 0)
                {
                    _statusText = T("Доступно обновление: " + _installedVersion + " → " + _latest.Version + ". Нажмите «Обновить».", "Update available: " + _installedVersion + " → " + _latest.Version + ". Press Update.");
                    _statusColor = Ui.Yellow;
                }
                else
                {
                    _statusText = T("Установлена последняя версия (" + _installedVersion + ").", "You have the latest version (" + _installedVersion + ").");
                    _statusColor = Ui.Green;
                }
            }
        }

        private string CurrentState()
        {
            if (_busy && _progress != null)
            {
                switch (_progress.Stage)
                {
                    case "download": return "downloading";
                    case "verify":
                    case "merge": return "verifying";
                    case "extract":
                    case "commit": return "extracting";
                    case "done": return "ready";
                }
                return "downloading";
            }
            if (_installError.Length > 0) return "error";
            if (_checking) return "checking";
            if (_latest == null) return "offline";
            if (_installedVersion == null) return "not_installed";
            return UpdateAvailable ? "update_available" : "up_to_date";
        }

        private void UpdateButtons()
        {
            bool installed = UpdateService.IsInstalled(_installDir);
            _btnPrimary.Visible = true;
            _btnPlay.Visible = installed && !_busy;
            _btnCheck.Visible = !_busy;
            _btnCancel.Visible = _busy;
            _btnFolder.Visible = !_busy;
            _btnFolder.Enabled = !_busy;
            _btnPrimary.Enabled = !_busy && !_checking && (_latest != null || _checkError.Length > 0 || installed);
            _btnPlay.Enabled = !_busy && installed;
            _btnCheck.Enabled = !_busy && !_checking;
            _chkAutoLaunch.Enabled = !_busy;
            if (_busy)
            {
                _btnPrimary.Text = T("Подождите…", "Please wait…");
                _btnPrimary.GlyphKind = "";
                _btnPrimary.Enabled = false;
                UpdateBanner();
                return;
            }
            if (_checking)
            {
                _btnPrimary.Text = T("Проверка…", "Checking…");
                _btnPrimary.GlyphKind = "refresh";
            }
            else if (_latest == null)
            {
                _btnPrimary.Text = T("Повторить проверку", "Retry check");
                _btnPrimary.GlyphKind = "retry";
            }
            else if (!installed)
            {
                _btnPrimary.Text = T("Установить игру  ·  v" + _latest.Version, "Install game  ·  v" + _latest.Version);
                _btnPrimary.GlyphKind = "down";
            }
            else if (UpdateAvailable)
            {
                _btnPrimary.Text = T("Обновить до v" + _latest.Version, "Update to v" + _latest.Version);
                _btnPrimary.GlyphKind = "up";
            }
            else
            {
                _btnPrimary.Text = T("Играть  ·  v" + _installedVersion, "Play  ·  v" + _installedVersion);
                _btnPrimary.GlyphKind = "play";
            }
            UpdateBanner();
        }

        private void UpdateBanner()
        {
            bool vis = IsBannerVisible();
            _btnBanner.Visible = vis;
            if (vis)
            {
                switch (_luState)
                {
                    case "available":
                        _btnBanner.Text = T("Обновить лаунчер", "Update launcher");
                        _btnBanner.Enabled = true;
                        break;
                    case "downloading":
                        _btnBanner.Text = T("Загрузка…", "Downloading…");
                        _btnBanner.Enabled = false;
                        break;
                    case "ready":
                        _btnBanner.Text = _busy ? T("Перезапустить", "Restart now") : T("Перезапуск…", "Restarting…");
                        _btnBanner.Enabled = _busy && !_luApplyStarted;
                        break;
                    case "failed":
                        _btnBanner.Text = T("Повторить", "Retry");
                        _btnBanner.Enabled = true;
                        break;
                    case "applying":
                        _btnBanner.Text = T("Перезапуск…", "Restarting…");
                        _btnBanner.Enabled = false;
                        break;
                }
            }
            if (vis != _bannerShown)
            {
                _bannerShown = vis;
                LayoutAll();
            }
            Invalidate();
        }

        // ------------------------------------------------------------------------------------------------ launcher self-update
        private void StartLauncherUpdateCheck()
        {
            if (_skipLauncherUpdate) return;
            _luState = "checking";
            string manifestUrl = new ReleaseInfo().ManifestUrl;
            Thread t = new Thread(delegate()
            {
                LauncherUpdateInfo info = null;
                try
                {
                    info = LauncherUpdater.Fetch(manifestUrl);
                    if (info != null) AppPaths.Log("Launcher self-update check: local=" + LauncherInfo.Version + " remote=" + info.Version + " size=" + info.Size + " sha256=" + info.Sha256 + " url=" + info.Url);
                }
                catch (Exception ex) { AppPaths.Log("Launcher self-update check skipped: " + ex.Message); }
                try
                {
                    if (!IsHandleCreated) return;
                    BeginInvoke((MethodInvoker)delegate
                    {
                        if (info == null || !LauncherUpdater.IsNewer(info))
                        {
                            _luState = "none";
                            return;
                        }
                        _luInfo = info;
                        if (AppPaths.AutoUpdateLauncher && _chkAutoUpdate.Checked)
                        {
                            _luState = "downloading";
                            StartLauncherUpdateDownload();
                        }
                        else
                        {
                            _luState = "available";
                            AppPaths.Log("Launcher self-update available (auto-update disabled): v" + info.Version);
                        }
                        UpdateBanner();
                    });
                }
                catch { }
            });
            t.IsBackground = true;
            t.Start();
        }

        private void StartLauncherUpdateDownload()
        {
            if (_luInfo == null) return;
            LauncherUpdateInfo info = _luInfo;
            _luState = "downloading";
            _luError = "";
            _luApplyStarted = false;
            _luFrac = 0;
            _luDone = 0;
            _luTotal = info.Size;
            _luSpeed = 0;
            _luEta = -1;
            string temp = Path.Combine(Path.GetTempPath(), "ExoWorldLauncher-" + info.Version + "-" + Process.GetCurrentProcess().Id + ".exe");
            _luTempFile = temp;
            UpdateBanner();
            Thread t = new Thread(delegate()
            {
                string err = null;
                try
                {
                    DateTime last = DateTime.MinValue;
                    LauncherUpdater.Download(info, temp, delegate(long done, long total, long speed, int eta)
                    {
                        DateTime now = DateTime.UtcNow;
                        if ((now - last).TotalMilliseconds < 100 && (total <= 0 || done < total)) return;
                        last = now;
                        try
                        {
                            if (IsHandleCreated) BeginInvoke((MethodInvoker)delegate
                            {
                                _luDone = done; _luTotal = total; _luSpeed = speed; _luEta = eta;
                                _luFrac = total > 0 ? Math.Min(1.0, (double)done / total) : -1;
                                Invalidate();
                            });
                        }
                        catch { }
                    }, CancellationToken.None);
                }
                catch (Exception ex) { err = ex.Message; AppPaths.Log("Launcher self-update download failed: " + ex.Message); }
                try
                {
                    if (!IsHandleCreated) return;
                    BeginInvoke((MethodInvoker)delegate
                    {
                        if (err != null)
                        {
                            _luState = "failed";
                            _luError = err;
                        }
                        else
                        {
                            _luState = "ready";
                            _luReadyUtc = DateTime.UtcNow;
                            _luFrac = 1.0;
                            AppPaths.Log("Launcher self-update ready: v" + info.Version);
                        }
                        UpdateBanner();
                    });
                }
                catch { }
            });
            t.IsBackground = true;
            t.Start();
        }

        private void OnBannerClick()
        {
            if (_luState == "available" || _luState == "failed") StartLauncherUpdateDownload();
            else if (_luState == "ready" && _busy) ApplyLauncherUpdate();
        }

        private void ApplyLauncherUpdate()
        {
            if (_luApplyStarted || _luState != "ready" || string.IsNullOrEmpty(_luTempFile)) return;
            _luApplyStarted = true;
            _luState = "applying";
            string temp = _luTempFile;
            UpdateBanner();
            Thread t = new Thread(delegate()
            {
                bool fallback = false;
                string err = null;
                string started = null;
                try { started = LauncherUpdater.Apply(temp, out fallback, out err); }
                catch (Exception ex) { err = ex.Message; }
                try
                {
                    if (!IsHandleCreated) return;
                    BeginInvoke((MethodInvoker)delegate
                    {
                        if (started != null)
                        {
                            AppPaths.Log("Launcher self-update applied (" + (fallback ? "fallback" : "in-place") + "), new exe: " + started + "; exiting pid " + Process.GetCurrentProcess().Id);
                            _closingForUpdate = true;
                            Close();
                        }
                        else
                        {
                            _luApplyStarted = false;
                            _luState = "failed";
                            _luError = err ?? T("не удалось заменить файл лаунчера", "could not replace the launcher file");
                            AppPaths.Log("Launcher self-update apply failed: " + _luError);
                            UpdateBanner();
                        }
                    });
                }
                catch { }
            });
            t.IsBackground = true;
            t.Start();
        }

        private string BannerText()
        {
            string ver = _luInfo != null ? "v" + _luInfo.Version : "";
            switch (_luState)
            {
                case "available":
                    return T("Доступно обновление лаунчера " + ver, "Launcher update available " + ver);
                case "downloading":
                    {
                        string pct = _luFrac >= 0 ? " · " + ((int)Math.Round(_luFrac * 100)) + "%" : "";
                        string sz = _luTotal > 0 ? " · " + Mb(_luDone) + " / " + Mb(_luTotal) + T(" МБ", " MB") : "";
                        string sp = _luSpeed > 0 ? " · " + Mb(_luSpeed) + T(" МБ/с", " MB/s") : "";
                        return T("Загрузка обновления лаунчера " + ver, "Downloading launcher update " + ver) + pct + sz + sp;
                    }
                case "ready":
                    return _busy
                        ? T("Обновление лаунчера " + ver + " загружено и проверено", "Launcher update " + ver + " downloaded and verified")
                        : T("Обновление лаунчера " + ver + " готово — перезапуск…", "Launcher update " + ver + " is ready — restarting…");
                case "applying":
                    return T("Устанавливаем обновление лаунчера " + ver + "…", "Applying launcher update " + ver + "…");
                case "failed":
                    return T("Не удалось обновить лаунчер: ", "Launcher update failed: ") + _luError;
            }
            return "";
        }

        private void OnAnimTick(object sender, EventArgs e)
        {
            bool needPaint = false;
            if (Opacity < 1.0)
            {
                _fade += 0.13f;
                try { Opacity = Math.Min(1.0, _fade); } catch { }
            }
            if (_checking || _busy || _luState == "downloading" || _luState == "checking") needPaint = true;
            if (_luState == "ready" && !_busy && !_luApplyStarted && (DateTime.UtcNow - _luReadyUtc).TotalMilliseconds > 900)
            {
                ApplyLauncherUpdate();
                return;
            }
            if ((DateTime.UtcNow - _diskLineAt).TotalSeconds > 2.0)
            {
                RefreshDiskLine();
                needPaint = true;
            }
            if (needPaint) Invalidate();
        }

        // ------------------------------------------------------------------------------------------------ primary actions
        private void OnPrimary()
        {
            if (_busy) return;
            if (_latest == null)
            {
                _autoTries = 0;
                StartCheck();
                return;
            }
            if (UpdateService.IsInstalled(_installDir) && !UpdateAvailable)
            {
                OnPlay();
                return;
            }
            StartInstall();
        }

        private void OnPlay()
        {
            if (_busy) return;
            if (!UpdateService.IsInstalled(_installDir))
            {
                StartCheck();
                return;
            }
            try
            {
                UpdateService.LaunchGame(_installDir);
                _statusText = T("Игра запущена. Приятной игры!", "Game launched. Have fun!");
                _statusColor = Ui.Green;
                WindowState = FormWindowState.Minimized;
                Invalidate();
            }
            catch (Exception ex)
            {
                _statusText = T("Не удалось запустить игру: ", "Failed to launch the game: ") + ex.Message;
                _statusColor = Ui.Red;
                Invalidate();
            }
        }

        private void OnCancel()
        {
            if (!_busy || _cts == null) return;
            try { _cts.Cancel(); } catch { }
            _statusText = T("Отмена…", "Cancelling…");
            _statusColor = Ui.Yellow;
            Invalidate();
        }

        private void StartInstall()
        {
            if (_busy || _latest == null) return;
            ReleaseInfo rel = _latest;
            string dir = _installDir;
            // disk space sanity check: archive + extracted + 250 MB reserve
            try
            {
                string root = Path.GetPathRoot(Path.GetFullPath(dir));
                if (!string.IsNullOrEmpty(root))
                {
                    DriveInfo di = new DriveInfo(root);
                    long need = rel.ArchiveSize + Math.Max(rel.InstallBytes, 3200000000L) + 250L * 1024 * 1024;
                    if (di.AvailableFreeSpace > 0 && di.AvailableFreeSpace < need)
                    {
                        _installError = T("Недостаточно места на диске " + root + ": нужно ~" + ((need + 1073741824L) / 1073741824L) + " ГБ свободно.", "Not enough free space on " + root + ": need ~" + ((need + 1073741824L) / 1073741824L) + " GB.");
                        _statusText = _installError;
                        _statusColor = Ui.Red;
                        UpdateButtons();
                        Invalidate();
                        return;
                    }
                }
            }
            catch { }
            _busy = true;
            _installError = "";
            _cts = new CancellationTokenSource();
            _progress = new UpdateProgress();
            _progress.Text = T("Подготовка…", "Preparing…");
            _progress.Fraction = 0;
            _statusText = _progress.Text;
            _statusColor = Ui.TextMain;
            UpdateButtons();
            Invalidate();
            CancellationToken ct = _cts.Token;
            Thread t = new Thread(delegate()
            {
                string err = null;
                bool cancelled = false;
                try
                {
                    AppPaths.SaveInstallDir(dir);
                    UpdateService.Install(rel, dir, delegate(UpdateProgress p)
                    {
                        _progress = p;
                        try
                        {
                            if (IsHandleCreated) BeginInvoke((MethodInvoker)delegate
                            {
                                _statusText = p.Text;
                                _statusColor = Ui.TextMain;
                                DateTime now = DateTime.UtcNow;
                                if ((now - _lastUiUpdate).TotalMilliseconds >= 70 || p.Stage == "done" || p.Stage == "commit")
                                {
                                    _lastUiUpdate = now;
                                    Invalidate();
                                }
                            });
                        }
                        catch { }
                    }, ct);
                }
                catch (OperationCanceledException) { cancelled = true; err = T("Установка отменена.", "Installation cancelled."); }
                catch (Exception ex)
                {
                    err = ex.Message;
                    AppPaths.Log("Install failed: " + ex);
                }
                try
                {
                    if (IsHandleCreated) BeginInvoke((MethodInvoker)delegate
                    {
                        _busy = false;
                        _cts = null;
                        _installedVersion = UpdateService.InstalledVersion(_installDir);
                        _diskLineAt = DateTime.MinValue;
                        if (err != null)
                        {
                            _progress = null;
                            _statusText = err;
                            _statusColor = cancelled ? Ui.Yellow : Ui.Red;
                            _installError = cancelled ? "" : err;
                            AppPaths.Log("Install ended: " + err);
                            UpdateButtons();
                            Invalidate();
                        }
                        else
                        {
                            _installError = "";
                            _progress = new UpdateProgress();
                            _progress.Stage = "done";
                            _progress.Text = T("Установлено: ExoWorld " + rel.Version, "Installed: ExoWorld " + rel.Version);
                            _progress.Fraction = 1.0;
                            _statusText = _progress.Text;
                            _statusColor = Ui.Green;
                            UpdateButtons();
                            Invalidate();
                            if (_chkAutoLaunch.Checked)
                            {
                                try
                                {
                                    UpdateService.LaunchGame(_installDir);
                                    _statusText = T("Игра запущена. Приятной игры!", "Game launched. Have fun!");
                                    WindowState = FormWindowState.Minimized;
                                }
                                catch (Exception ex2)
                                {
                                    _statusText = T("Установлено, но запуск не удался: ", "Installed, but launch failed: ") + ex2.Message;
                                    _statusColor = Ui.Yellow;
                                }
                                Invalidate();
                            }
                        }
                    });
                }
                catch { }
            });
            t.IsBackground = true;
            t.Start();
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if (!_closingForUpdate && _busy && e.CloseReason == CloseReason.UserClosing)
            {
                DialogResult r = MessageBox.Show(this, T("Идёт установка. Прервать и закрыть лаунчер?", "Installation in progress. Cancel and close the launcher?"), "ExoWorld Launcher", MessageBoxButtons.YesNo, MessageBoxIcon.Question);
                if (r != DialogResult.Yes) { e.Cancel = true; return; }
                try { if (_cts != null) _cts.Cancel(); } catch { }
            }
            if (!_closingForUpdate)
            {
                try
                {
                    if (WindowState == FormWindowState.Normal)
                    {
                        AppPaths.WinX = Left; AppPaths.WinY = Top;
                        AppPaths.WinW = ClientSize.Width; AppPaths.WinH = ClientSize.Height;
                        AppPaths.SaveConfig();
                    }
                }
                catch { }
            }
            try { _animTimer.Stop(); _retryTimer.Stop(); } catch { }
            base.OnFormClosing(e);
        }

        // ------------------------------------------------------------------------------------------------ painting helpers
        private string Mb(long bytes)
        {
            return (bytes / (1024.0 * 1024.0)).ToString("0.0", CultureInfo.InvariantCulture);
        }

        private string FmtEta(int sec)
        {
            if (sec < 0) return "";
            if (sec < 60) return T("осталось <1 мин", "<1 min left");
            int m = sec / 60, s = sec % 60;
            if (m >= 60) return T("осталось " + (m / 60) + " ч " + (m % 60) + " мин", (m / 60) + " h " + (m % 60) + " min left");
            return T("осталось " + m + ":" + s.ToString("00"), m + ":" + s.ToString("00") + " left");
        }

        private void ProgressInfo(out string left, out string pct)
        {
            left = ""; pct = "";
            if (_progress == null) return;
            double frac = _progress.Fraction;
            if (_progress.Stage == "done") { pct = "100 %"; left = T("Установка завершена", "Installation complete"); return; }
            if (!_busy) return;
            if (frac >= 0) pct = ((int)Math.Round(Math.Max(0.0, Math.Min(1.0, frac)) * 100.0)) + " %";
            UpdateProgress p = _progress;
            switch (p.Stage)
            {
                case "download":
                    {
                        if (p.Total > 0)
                        {
                            string s = Mb(p.Done) + " / " + Mb(p.Total) + T(" МБ", " MB");
                            if (p.Speed > 0) s += "  ·  " + Mb(p.Speed) + T(" МБ/с", " MB/s");
                            if (p.EtaSeconds >= 0) s += "  ·  " + FmtEta(p.EtaSeconds);
                            left = s;
                        }
                        else left = T("Загрузка…", "Downloading…");
                        break;
                    }
                case "verify": left = T("Проверка SHA-256…", "Verifying SHA-256…"); break;
                case "merge": left = T("Сборка архива из частей…", "Assembling archive from parts…"); break;
                case "extract": left = p.Total > 0 ? T("Распаковка: ", "Extracting: ") + Mb(p.Done) + " / " + Mb(p.Total) + T(" МБ", " MB") : T("Распаковка…", "Extracting…"); break;
                case "commit": left = T("Установка файлов…", "Installing files…"); break;
                default: left = p.Text; break;
            }
        }

        private void DrawHeroArt(Graphics g, float cx, float cy)
        {
            GraphicsState outer = g.Save();
            g.TranslateTransform(cx, cy);

            // ring (back half)
            GraphicsState st = g.Save();
            g.RotateTransform(-20f);
            using (Pen ringBack = new Pen(Color.FromArgb(110, 255, 140, 56), 3.4f))
                g.DrawArc(ringBack, -80f, -25f, 160f, 50f, 180f, 180f);
            g.Restore(st);

            // planet disc with bands and terminator shadow
            float pr = 46f;
            using (GraphicsPath pc = new GraphicsPath())
            {
                pc.AddEllipse(-pr, -pr, pr * 2f, pr * 2f);
                using (LinearGradientBrush pg = new LinearGradientBrush(new RectangleF(-pr, -pr, pr * 2f, pr * 2f), Color.FromArgb(255, 182, 98), Color.FromArgb(184, 66, 10), 52f))
                    g.FillPath(pg, pc);
                GraphicsState sc = g.Save();
                g.SetClip(pc, CombineMode.Intersect);
                using (SolidBrush b1 = new SolidBrush(Color.FromArgb(42, 255, 232, 204))) g.FillEllipse(b1, -pr * 1.4f, -pr * 0.62f, pr * 2.8f, pr * 0.32f);
                using (SolidBrush b2 = new SolidBrush(Color.FromArgb(36, 90, 30, 8))) g.FillEllipse(b2, -pr * 1.0f, 2f, pr * 2.6f, pr * 0.36f);
                using (SolidBrush b3 = new SolidBrush(Color.FromArgb(30, 255, 232, 204))) g.FillEllipse(b3, -pr * 1.5f, pr * 0.55f, pr * 2.3f, pr * 0.24f);
                using (LinearGradientBrush sh = new LinearGradientBrush(new RectangleF(-pr, -pr, pr * 2f, pr * 2f), Color.FromArgb(0, 8, 4, 2), Color.FromArgb(165, 8, 4, 2), 42f))
                    g.FillRectangle(sh, -pr, -pr, pr * 2f, pr * 2f);
                g.Restore(sc);
                using (Pen rim = new Pen(Color.FromArgb(130, 255, 214, 168), 1.2f)) g.DrawPath(rim, pc);
            }

            // ring (front half)
            st = g.Save();
            g.RotateTransform(-20f);
            using (Pen ringFront = new Pen(Color.FromArgb(235, 255, 176, 104), 3.4f))
                g.DrawArc(ringFront, -80f, -25f, 160f, 50f, 8f, 164f);
            g.Restore(st);

            // moons / small planets
            using (SolidBrush moon = new SolidBrush(Color.FromArgb(235, 255, 228, 194))) g.FillEllipse(moon, 50f, -62f, 10f, 10f);
            using (SolidBrush d1 = new SolidBrush(Color.FromArgb(170, 255, 200, 150))) g.FillEllipse(d1, -86f, 20f, 5f, 5f);
            using (SolidBrush d2 = new SolidBrush(Color.FromArgb(130, 200, 220, 255))) g.FillEllipse(d2, 68f, 34f, 4f, 4f);
            g.Restore(outer);
        }

        private void DrawTile(Graphics g, RectangleF r, string label, string value, Color valueCol, Font f)
        {
            Ui.FillRound(g, r, 10f, Ui.Card2, Ui.CardBorder, 1f);
            Ui.Text(g, label, fLbl, Ui.TextMute, r.X + 12f, r.Y + 8f, r.Width - 24f, 14f, StringAlignment.Near, StringAlignment.Center, false, true);
            Ui.Text(g, value, f, valueCol, r.X + 12f, r.Y + 23f, r.Width - 24f, r.Height - 26f, StringAlignment.Near, StringAlignment.Center, false, true);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
            float k = Ui.Scale;
            g.ScaleTransform(k, k);
            float dw = ClientSize.Width / k, dh = ClientSize.Height / k;
            int tick = Environment.TickCount & 0x7fffffff;

            // ---- background: deep gradient + warm / cool glows
            using (LinearGradientBrush lg = new LinearGradientBrush(new RectangleF(0, 0, dw + 1f, dh + 1f), Color.FromArgb(13, 18, 26), Color.FromArgb(7, 10, 15), 90f))
                g.FillRectangle(lg, 0, 0, dw, dh);
            using (GraphicsPath gp = new GraphicsPath())
            {
                gp.AddEllipse(-240f, -270f, 700f, 540f);
                using (PathGradientBrush pg = new PathGradientBrush(gp))
                {
                    pg.CenterColor = Color.FromArgb(54, 255, 122, 26);
                    pg.SurroundColors = new Color[] { Color.FromArgb(0, 255, 122, 26) };
                    g.FillPath(pg, gp);
                }
            }
            using (GraphicsPath gp = new GraphicsPath())
            {
                gp.AddEllipse(dw - 380f, -180f, 560f, 420f);
                using (PathGradientBrush pg = new PathGradientBrush(gp))
                {
                    pg.CenterColor = Color.FromArgb(34, 56, 120, 220);
                    pg.SurroundColors = new Color[] { Color.FromArgb(0, 56, 120, 220) };
                    g.FillPath(pg, gp);
                }
            }
            // faint dot grid in hero
            using (SolidBrush stb = new SolidBrush(Color.FromArgb(16, 255, 255, 255)))
            {
                for (int gx = 0; gx < 32; gx++)
                    for (int gy = 0; gy < 5; gy++)
                        g.FillEllipse(stb, 26f + gx * 30f, 54f + gy * 22f, 1.4f, 1.4f);
            }
            // stars (clipped to hero)
            GraphicsState starState = g.Save();
            g.SetClip(new RectangleF(0f, 44f, dw, 102f));
            for (int i = 0; i < _stars.Length; i++)
            {
                float stx = _stars[i][0] * dw, sty = 48f + _stars[i][1] * 92f, ss = _stars[i][2];
                if (stx > 300f && stx < 640f) continue;
                using (SolidBrush sb = new SolidBrush(Color.FromArgb((int)_stars[i][3], 255, 244, 230))) g.FillEllipse(sb, stx, sty, ss, ss);
            }
            g.Restore(starState);

            // hero planet artwork
            DrawHeroArt(g, dw - 118f, 96f);

            // ---- title bar
            Ui.Logo(g, new RectangleF(22f, 9f, 26f, 26f), true);
            Ui.Text(g, "ExoWorld Launcher", fIcon, Ui.TextMain, 56f, 9f, 260f, 26f, StringAlignment.Near, StringAlignment.Center, false, false);
            // window buttons
            bool hoverClose = _hoverBtn == "close", hoverMin = _hoverBtn == "min";
            if (hoverClose) Ui.FillRound(g, new RectangleF(_rcClose.X + 6f, 6f, _rcClose.Width - 6f, 32f), 8f, Color.FromArgb(196, 43, 28));
            if (hoverMin) Ui.FillRound(g, new RectangleF(_rcMin.X + 3f, 6f, _rcMin.Width - 6f, 32f), 8f, Color.FromArgb(34, 45, 60));
            Ui.Glyph(g, "minus", _rcMin.X + _rcMin.Width / 2f, 22f, 15f, hoverMin ? Ui.TextMain : Ui.TextDim);
            Ui.Glyph(g, "x", _rcClose.X + _rcClose.Width / 2f + 2f, 22f, 15f, hoverClose ? Color.White : Ui.TextDim);
            // language toggle
            bool hl = _hoverBtn == "lang";
            Ui.FillRound(g, _rcLang, 13f, hl ? Color.FromArgb(34, 45, 60) : Color.FromArgb(23, 31, 42), Color.FromArgb(50, 66, 86), 1f);
            float wRu = Ui.Measure(g, "RU", fBadge).Width, wEn = Ui.Measure(g, "EN", fBadge).Width;
            float lx0 = _rcLang.X + (_rcLang.Width - wRu - wEn - 12f) / 2f;
            Ui.Text(g, "RU", fBadge, _en ? Ui.TextMute : Ui.Accent, lx0, _rcLang.Y, wRu + 2f, _rcLang.Height, StringAlignment.Near, StringAlignment.Center, false, false);
            Ui.Text(g, "EN", fBadge, _en ? Ui.Accent : Ui.TextMute, lx0 + wRu + 12f, _rcLang.Y, wEn + 2f, _rcLang.Height, StringAlignment.Near, StringAlignment.Center, false, false);

            // ---- hero branding
            float hx = 32f;
            Ui.Text(g, "EXO", fTitle, Ui.TextMain, hx, 50f, 140f, 44f, StringAlignment.Near, StringAlignment.Center, false, false);
            float wExo = Ui.Measure(g, "EXO", fTitle).Width;
            Ui.Text(g, "WORLD", fTitle, Ui.Accent, hx + wExo + 1f, 50f, 200f, 44f, StringAlignment.Near, StringAlignment.Center, false, false);
            Ui.Text(g, T("ЛАУНЧЕР  ·  УСТАНОВКА И ОБНОВЛЕНИЕ ИГРЫ", "LAUNCHER  ·  GAME INSTALLER & UPDATER"), fTag, Ui.TextDim, hx + 1f, 94f, 420f, 18f, StringAlignment.Near, StringAlignment.Center, false, false);
            // badges
            string b1 = T("ИГРА  ", "GAME  ") + (_latest != null ? "v" + _latest.Version : (_installedVersion != null ? "v" + _installedVersion : T("не установлена", "not installed")));
            Ui.Pill(g, hx, 118f, 22f, b1, fBadge, _latest != null ? Ui.TextMain : Ui.TextDim, Color.FromArgb(22, 30, 41), Color.FromArgb(44, 58, 76));
            float pw1 = Ui.Measure(g, b1, fBadge).Width + 28f;
            Ui.Pill(g, hx + pw1 + 8f, 118f, 22f, T("ЛАУНЧЕР  ", "LAUNCHER  ") + "v" + LauncherInfo.Version, fBadge, Ui.Accent, Color.FromArgb(44, 30, 18), Color.FromArgb(120, 76, 36));

            // ---- launcher update banner
            if (_rcBanner.Width > 0f)
            {
                RectangleF br = _rcBanner;
                using (GraphicsPath bgp = Ui.RoundRect(br, 12f))
                {
                    using (LinearGradientBrush bg = new LinearGradientBrush(new RectangleF(br.X, br.Y, br.Width, br.Height + 1f), Color.FromArgb(54, 38, 23), Color.FromArgb(34, 27, 20), 0f)) g.FillPath(bg, bgp);
                    using (Pen bp = new Pen(Color.FromArgb(132, 90, 46), 1f)) g.DrawPath(bp, bgp);
                }
                Color bcol = _luState == "failed" ? Ui.Red : Ui.Accent;
                using (SolidBrush ib = new SolidBrush(Ui.A(bcol, 40))) g.FillEllipse(ib, br.X + 10f, br.Y + 10f, 28f, 28f);
                string gk = _luState == "failed" ? "retry" : (_luState == "ready" || _luState == "applying" ? "check" : (_luState == "available" ? "up" : "down"));
                if (_luState == "failed") bcol = Ui.Red;
                Ui.Glyph(g, gk, br.X + 24f, br.Y + 24f, 14f, bcol);
                Ui.Text(g, BannerText(), fBanner, _luState == "failed" ? Color.FromArgb(255, 200, 200) : Ui.TextMain, br.X + 48f, br.Y, br.Width - 48f - 204f, br.Height, StringAlignment.Near, StringAlignment.Center, false, true);
                if (_luState == "downloading")
                {
                    float bw = br.Width - 48f - 14f - 190f;
                    if (bw > 40f)
                    {
                        RectangleF track = new RectangleF(br.X + 48f, br.Bottom - 8f, bw, 3f);
                        Ui.FillRound(g, track, 1.5f, Color.FromArgb(70, 56, 40));
                        double lf = _luFrac >= 0 ? Math.Max(0.03, Math.Min(1.0, _luFrac)) : 0.25;
                        if (_luFrac < 0) lf = 0.08 + 0.25 * (0.5 + 0.5 * Math.Sin(tick / 260.0));
                        Ui.FillRound(g, new RectangleF(track.X, track.Y, (float)(bw * lf), 3f), 1.5f, Ui.Accent);
                    }
                }
            }

            // ---- status card
            string state = CurrentState();
            Color sc = Ui.TextDim;
            string pillTxt = "";
            switch (state)
            {
                case "checking": sc = Ui.Yellow; pillTxt = T("ПРОВЕРКА ОБНОВЛЕНИЙ", "CHECKING FOR UPDATES"); break;
                case "offline": sc = Ui.Yellow; pillTxt = T("НЕТ СВЯЗИ С GITHUB", "GITHUB UNREACHABLE"); break;
                case "not_installed": sc = Ui.Accent; pillTxt = T("ИГРА НЕ УСТАНОВЛЕНА", "GAME NOT INSTALLED"); break;
                case "update_available": sc = Ui.Yellow; pillTxt = T("ДОСТУПНО ОБНОВЛЕНИЕ", "UPDATE AVAILABLE"); break;
                case "up_to_date": sc = Ui.Green; pillTxt = T("УСТАНОВЛЕНА АКТУАЛЬНАЯ ВЕРСИЯ", "UP TO DATE"); break;
                case "downloading": sc = Ui.Accent; pillTxt = T("ЗАГРУЗКА", "DOWNLOADING"); break;
                case "verifying": sc = Ui.Accent; pillTxt = T("ПРОВЕРКА ЦЕЛОСТНОСТИ", "VERIFYING"); break;
                case "extracting": sc = Ui.Accent; pillTxt = T("РАСПАКОВКА И УСТАНОВКА", "EXTRACTING & INSTALLING"); break;
                case "ready": sc = Ui.Green; pillTxt = T("ГОТОВО", "READY"); break;
                case "error": sc = Ui.Red; pillTxt = T("ОШИБКА", "ERROR"); break;
            }
            Ui.CardBox(g, _rcStatus, 14f);
            float sx = _rcStatus.X + 18f, sy = _rcStatus.Y + 14f, sw = _rcStatus.Width - 36f;
            float pillW = Ui.Measure(g, pillTxt, fPill).Width + 34f;
            Ui.FillRound(g, new RectangleF(sx, sy, pillW, 24f), 12f, Ui.A(sc, 30), Ui.A(sc, 120), 1f);
            int dotA = 255;
            if (_checking || _busy)
            {
                float ph = (tick % 1000) / 1000f;
                dotA = 110 + (int)(130 * Math.Abs(Math.Sin(ph * Math.PI)));
            }
            using (SolidBrush db = new SolidBrush(Ui.A(sc, dotA))) g.FillEllipse(db, sx + 10f, sy + 8f, 8f, 8f);
            Ui.Text(g, pillTxt, fPill, sc, sx + 24f, sy, pillW - 26f, 24f, StringAlignment.Near, StringAlignment.Center, false, false);

            // version tiles
            float ty = _rcStatus.Y + 48f, th = 60f, tw = (sw - 10f) / 2f;
            string instTxt = _installedVersion != null ? ("v" + _installedVersion) : T("не установлена", "not installed");
            string latTxt = _checking ? T("проверка…", "checking…") : (_latest != null ? ("v" + _latest.Version) : "—");
            Color instCol = _installedVersion != null ? Ui.TextMain : Ui.TextMute;
            Color latCol = _checking ? Ui.TextDim : (_latest == null ? Ui.TextMute : (_installedVersion == null || UpdateAvailable ? Ui.Yellow : Ui.Green));
            DrawTile(g, new RectangleF(sx, ty, tw, th), T("УСТАНОВЛЕНО", "INSTALLED"), instTxt, instCol, instTxt.Length > 9 ? fValSm : fVal);
            DrawTile(g, new RectangleF(sx + tw + 10f, ty, tw, th), T("НА GITHUB", "ON GITHUB"), latTxt, latCol, latTxt.Length > 9 ? fValSm : fVal);

            // status message (up to two lines)
            string msg = _statusText;
            Color msgCol = _statusColor;
            if (state == "downloading" || state == "verifying" || state == "extracting") { msgCol = Ui.TextDim; }
            if (state == "offline" || state == "up_to_date") { msgCol = Ui.TextDim; }
            Ui.Text(g, msg, fMsg, msgCol, sx, _rcStatus.Y + 116f, sw, 34f, StringAlignment.Near, StringAlignment.Near, true, true);

            // progress bar
            RectangleF bar = new RectangleF(sx, _rcStatus.Y + 154f, sw, 8f);
            Ui.FillRound(g, bar, 4f, Color.FromArgb(24, 32, 42), Color.FromArgb(40, 52, 68), 1f);
            double frac = _progress != null ? _progress.Fraction : 0.0;
            bool active = _busy || state == "up_to_date";
            if (active)
            {
                Color fc1 = state == "up_to_date" ? Color.FromArgb(38, 170, 100) : Ui.Accent;
                Color fc2 = state == "up_to_date" ? Color.FromArgb(64, 214, 132) : Color.FromArgb(255, 176, 84);
                float fillW;
                if (_busy && frac < 0) fillW = sw * 0.28f; // indeterminate
                else fillW = (float)(sw * Math.Max(0.025, Math.Min(1.0, frac)));
                float fillX = bar.X;
                if (_busy && frac < 0) fillX = bar.X + (float)((tick % 1400) / 1400.0) * (sw - fillW);
                RectangleF fr = new RectangleF(fillX, bar.Y + 1f, Math.Max(4f, fillW), bar.Height - 2f);
                GraphicsState bs = g.Save();
                using (GraphicsPath clip = Ui.RoundRect(new RectangleF(bar.X + 1f, bar.Y + 1f, bar.Width - 2f, bar.Height - 2f), 3.5f))
                {
                    g.SetClip(clip, CombineMode.Intersect);
                    using (LinearGradientBrush fb = new LinearGradientBrush(new RectangleF(bar.X, bar.Y, Math.Max(1f, bar.Width), bar.Height), fc1, fc2, 0f)) g.FillRectangle(fb, fr);
                    if (_busy && state != "up_to_date")
                    {
                        float phase = (tick % 1500) / 1500f;
                        float stripeX = bar.X - sw * 0.4f + phase * (sw * 1.8f);
                        using (LinearGradientBrush sb = new LinearGradientBrush(new RectangleF(stripeX, bar.Y, sw * 0.35f, bar.Height), Color.FromArgb(0, 255, 255, 255), Color.FromArgb(70, 255, 255, 255), 0f))
                        {
                            ColorBlend cb = new ColorBlend(3);
                            cb.Colors = new Color[] { Color.FromArgb(0, 255, 255, 255), Color.FromArgb(70, 255, 255, 255), Color.FromArgb(0, 255, 255, 255) };
                            cb.Positions = new float[] { 0f, 0.5f, 1f };
                            sb.InterpolationColors = cb;
                            g.FillRectangle(sb, stripeX, bar.Y, sw * 0.35f, bar.Height);
                        }
                    }
                }
                g.Restore(bs);
            }
            else if (state == "error")
            {
                Ui.FillRound(g, new RectangleF(bar.X + 1f, bar.Y + 1f, Math.Max(4f, bar.Width - 2f), bar.Height - 2f), 3.5f, Color.FromArgb(140, 255, 96, 96));
            }

            // progress info line
            string infoLeft, pct;
            ProgressInfo(out infoLeft, out pct);
            Ui.Text(g, infoLeft, fInfo, state == "error" ? Ui.Red : Ui.TextDim, sx, _rcStatus.Y + 166f, sw - 64f, 18f, StringAlignment.Near, StringAlignment.Center, false, true);
            Ui.Text(g, pct, fInfo, Ui.TextMain, sx + sw - 64f, _rcStatus.Y + 166f, 64f, 18f, StringAlignment.Far, StringAlignment.Center, false, false);

            // ---- install folder card
            Ui.CardBox(g, _rcFolder, 14f);
            float fx = _rcFolder.X + 18f, fy = _rcFolder.Y;
            Ui.Text(g, T("ПАПКА УСТАНОВКИ", "INSTALL FOLDER"), fLbl, Ui.TextMute, fx, fy + 12f, 200f, 14f, StringAlignment.Near, StringAlignment.Center, false, false);
            Ui.Text(g, _installDir, fPath, Ui.TextMain, fx, fy + 34f, _rcFolder.Width - 18f - 130f, 22f, StringAlignment.Near, StringAlignment.Center, false, true);
            if (_diskLine.Length > 0)
                Ui.Text(g, _diskLine, fInfo, _diskWarn ? Ui.Red : Ui.TextDim, fx, fy + 64f, _rcFolder.Width - 36f, 20f, StringAlignment.Near, StringAlignment.Center, false, true);

            // ---- options card (solid background so the real checkboxes blend in)
            Ui.FillRound(g, _rcOptions, 14f, Color.FromArgb(24, 31, 41), Ui.CardBorder, 1f);

            // ---- release notes card
            Ui.CardBox(g, _rcNotes, 14f);
            using (SolidBrush ab = new SolidBrush(Ui.Accent)) g.FillRectangle(ab, _rcNotes.X + 18f, _rcNotes.Y + 17f, 3f, 15f);
            string nt = T("ЧТО НОВОГО", "WHAT'S NEW") + (_latest != null ? "  ·  v" + _latest.Version : "");
            Ui.Text(g, nt, fCardTitle, Ui.TextMain, _rcNotes.X + 28f, _rcNotes.Y + 14f, _rcNotes.Width - 46f, 22f, StringAlignment.Near, StringAlignment.Center, false, true);

            // ---- footer
            Ui.Text(g, "ExoWorld Launcher v" + LauncherInfo.Version + "  ·  Windows 10/11 x64  ·  github.com/" + ReleaseInfo.Repo, fTiny, Ui.TextMute, 28f, dh - 40f, 520f, 22f, StringAlignment.Near, StringAlignment.Center, false, true);

            // outer window border
            using (GraphicsPath op = Ui.RoundRect(new RectangleF(0.5f, 0.5f, dw - 1f, dh - 1f), 12.5f))
            using (Pen ob = new Pen(Color.FromArgb(44, 58, 76), 1f)) g.DrawPath(ob, op);
            // top accent hairline
            using (LinearGradientBrush al = new LinearGradientBrush(new RectangleF(0f, 0f, Math.Max(1f, dw), 2f), Ui.A(Ui.Accent, 0), Ui.A(Ui.Accent, 150), 0f))
            {
                ColorBlend cb = new ColorBlend(3);
                cb.Colors = new Color[] { Color.FromArgb(0, 255, 122, 26), Color.FromArgb(150, 255, 122, 26), Color.FromArgb(0, 255, 122, 26) };
                cb.Positions = new float[] { 0f, 0.5f, 1f };
                al.InterpolationColors = cb;
                g.FillRectangle(al, 12f, 0f, Math.Max(1f, dw - 24f), 1.6f);
            }
        }
    }

    // ======================================================================================================== entry point
    internal static class Program
    {
        [DllImport("user32.dll")] private static extern bool SetProcessDPIAware();

        [STAThread]
        private static int Main(string[] args)
        {
            bool cli = false;
            string cliOut = null;
            string cliMode = null;
            string dirArg = null;
            string dataDir = null;
            string manifestArg = null;
            string langArg = null;
            bool updated = false;
            bool showVersion = false;
            string versionOut = null;
            for (int i = 0; i < args.Length; i++)
            {
                string a = args[i];
                if (a == "--version") { showVersion = true; }
                else if (a == "--version-out" && i + 1 < args.Length) { versionOut = args[i + 1]; i++; }
                else if (a.StartsWith("--version-out=", StringComparison.OrdinalIgnoreCase)) { versionOut = a.Substring("--version-out=".Length); }
                else if (a.StartsWith("--install-dir=", StringComparison.OrdinalIgnoreCase)) { dirArg = a.Substring("--install-dir=".Length); }
                else if (a.StartsWith("--data-dir=", StringComparison.OrdinalIgnoreCase)) { dataDir = a.Substring("--data-dir=".Length); }
                else if (a == "--check-only") { cli = true; cliMode = a; if (i + 1 < args.Length) { cliOut = args[i + 1]; i++; } }
                else if (a == "--self-update") { cli = true; cliMode = a; if (i + 1 < args.Length) { cliOut = args[i + 1]; i++; } }
                else if (a == "--selftest-update")
                {
                    cli = true; cliMode = a;
                    if (i + 1 < args.Length) { dirArg = args[i + 1]; i++; }
                    if (i + 1 < args.Length) { cliOut = args[i + 1]; i++; }
                }
                else if (a == "--install-dir" && i + 1 < args.Length) { dirArg = args[i + 1]; i++; }
                else if (a == "--data-dir" && i + 1 < args.Length) { dataDir = args[i + 1]; i++; }
                else if (a == "--manifest" && i + 1 < args.Length) { manifestArg = args[i + 1]; i++; }
                else if (a.StartsWith("--manifest=", StringComparison.OrdinalIgnoreCase)) { manifestArg = a.Substring("--manifest=".Length); }
                else if (a == "--lang" && i + 1 < args.Length) { langArg = args[i + 1]; i++; }
                else if (a.StartsWith("--lang=", StringComparison.OrdinalIgnoreCase)) { langArg = a.Substring("--lang=".Length); }
                else if (a == "--updated") { updated = true; }
            }
            if (!string.IsNullOrEmpty(dataDir))
            {
                try { Environment.SetEnvironmentVariable("EXO_LAUNCHER_DATA_DIR", dataDir); } catch { }
            }
            // best-effort removal of leftovers from a previous self-update (*.old.exe / *.exe.new / stale temp downloads)
            LauncherUpdater.CleanupLeftovers();
            // --version / --version-out: print the version and exit (used by tests and the self-updater)
            if (showVersion || versionOut != null)
            {
                if (versionOut != null)
                {
                    try { File.WriteAllText(versionOut, LauncherInfo.Version + "\r\n", new UTF8Encoding(false)); } catch { return 1; }
                }
                if (showVersion) { try { Console.WriteLine(LauncherInfo.Version); } catch { } }
                return 0;
            }
            try
            {
                if (string.IsNullOrEmpty(manifestArg)) manifestArg = Environment.GetEnvironmentVariable("EXO_LAUNCHER_MANIFEST_URL");
            }
            catch { }
            if (!string.IsNullOrEmpty(manifestArg)) ReleaseInfo.ManifestUrlOverride = manifestArg;

            if (cli)
            {
                if (cliMode == "--self-update") return RunSelfUpdate(cliOut);
                return RunCli(cliMode, dirArg, cliOut);
            }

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
            Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException);
            Application.ThreadException += delegate(object s, ThreadExceptionEventArgs te) { AppPaths.Log("UI exception: " + te.Exception); };
            AppDomain.CurrentDomain.UnhandledException += delegate(object s, UnhandledExceptionEventArgs ue) { AppPaths.Log("Unhandled exception: " + ue.ExceptionObject); };
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);

            bool en;
            string lang = (langArg ?? AppPaths.Lang ?? "").Trim().ToLowerInvariant();
            if (lang == "en") en = true;
            else if (lang == "ru") en = false;
            else
            {
                CultureInfo ci = CultureInfo.CurrentUICulture;
                en = !ci.TwoLetterISOLanguageName.Equals("ru", StringComparison.OrdinalIgnoreCase);
            }
            Ui.En = en;
            AppPaths.Log("Launcher start (version=" + LauncherInfo.Version + ", en=" + en + ", dir=" + (dirArg ?? "") + ", updated=" + updated + ", dpiScale=" + Ui.Scale.ToString("0.00", CultureInfo.InvariantCulture) + ", exe=" + LauncherUpdater.CurrentExePath() + ")");
            Application.Run(new MainForm(dirArg, en, updated));
            return 0;
        }

        private static void CliLog(StreamWriter w, string outFile, string msg)
        {
            AppPaths.Log("[cli] " + msg);
            if (w != null) { try { w.WriteLine(msg); w.Flush(); } catch { } }
            try { Console.WriteLine(msg); } catch { }
        }

        private static void Log(StreamWriter w, string msg)
        {
            AppPaths.Log("[selfupdate] " + msg);
            if (w != null) { try { w.WriteLine(msg); w.Flush(); } catch { } }
            try { Console.WriteLine(msg); } catch { }
        }

        // --self-update <log>: same LauncherUpdater code path as the GUI (check -> download -> verify -> replace -> restart)
        private static int RunSelfUpdate(string outFile)
        {
            StreamWriter w = null;
            try { if (!string.IsNullOrEmpty(outFile)) w = new StreamWriter(outFile, false, new UTF8Encoding(false)); }
            catch { w = null; }
            try
            {
                string manifestUrl = new ReleaseInfo().ManifestUrl;
                Log(w, "SELFUPDATE_START local=" + LauncherInfo.Version + " exe=" + LauncherUpdater.CurrentExePath() + " manifest=" + manifestUrl);
                LauncherUpdateInfo info = null;
                try { info = LauncherUpdater.Fetch(manifestUrl); }
                catch (Exception ex) { Log(w, "UPDATE_FAILED fetch: " + ex.Message); return 2; }
                if (info == null)
                {
                    Log(w, "UPDATE_NONE reason=manifest-has-no-launcherVersion local=" + LauncherInfo.Version);
                    return 0;
                }
                Log(w, "UPDATE_REMOTE version=" + info.Version + " sha256=" + info.Sha256 + " size=" + info.Size + " url=" + info.Url);
                if (!LauncherUpdater.IsNewer(info))
                {
                    Log(w, "UPDATE_NONE local=" + LauncherInfo.Version + " remote=" + info.Version);
                    return 0;
                }
                string temp = Path.Combine(Path.GetTempPath(), "ExoWorldLauncher-" + info.Version + "-" + Process.GetCurrentProcess().Id + ".exe");
                try
                {
                    long lastQuarter = -1;
                    LauncherUpdater.Download(info, temp, delegate(long done, long total, long speed, int eta)
                    {
                        long q = total > 0 ? (done * 4 / total) : 0;
                        if (q != lastQuarter)
                        {
                            lastQuarter = q;
                            Log(w, "UPDATE_PROGRESS " + (total > 0 ? (done * 100 / total) : 0) + "% " + done + "/" + total);
                        }
                    }, CancellationToken.None);
                }
                catch (Exception ex)
                {
                    Log(w, "UPDATE_FAILED verify: " + ex.Message);
                    return 2;
                }
                Log(w, "UPDATE_VERIFIED version=" + info.Version + " size=" + new FileInfo(temp).Length + " sha256=" + UpdateService.Sha256File(temp));
                bool fallback = false;
                string err = null;
                string started = null;
                try { started = LauncherUpdater.Apply(temp, out fallback, out err); }
                catch (Exception ex) { err = ex.Message; }
                if (started == null)
                {
                    Log(w, "UPDATE_FAILED apply: " + (err ?? "unknown"));
                    return 3;
                }
                Log(w, "UPDATE_APPLIED from=" + LauncherInfo.Version + " to=" + info.Version + " exe=" + started + " fallback=" + (fallback ? "1" : "0"));
                return 0;
            }
            catch (Exception ex)
            {
                Log(w, "UPDATE_FAILED " + ex.GetType().Name + ": " + ex.Message);
                return 4;
            }
            finally
            {
                if (w != null) { try { w.Dispose(); } catch { } }
            }
        }

        private static int RunCli(string mode, string dirArg, string outFile)
        {
            StreamWriter w = null;
            try
            {
                if (!string.IsNullOrEmpty(outFile)) w = new StreamWriter(outFile, false, new UTF8Encoding(false));
            }
            catch { w = null; }
            try
            {
                CliLog(w, outFile, "checking latest release from " + new ReleaseInfo().ManifestUrl);
                ReleaseInfo rel;
                try { rel = UpdateService.FetchLatest(); }
                catch (Exception ex)
                {
                    CliLog(w, outFile, "SELFTEST_FAIL fetch: " + ex.Message);
                    return 2;
                }
                string inst = UpdateService.InstalledVersion(dirArg);
                CliLog(w, outFile, "latest=" + rel.Version + " tag=" + rel.Tag + " parts=" + rel.Parts.Count + " archiveSize=" + rel.ArchiveSize + " installed=" + (inst ?? "none"));
                foreach (ReleasePart p in rel.Parts) CliLog(w, outFile, "  part " + p.Name + " size=" + p.Size + " sha256=" + p.Sha256);
                if (mode == "--check-only")
                {
                    CliLog(w, outFile, "CHECK_OK version=" + rel.Version);
                    return 0;
                }
                // full install self-test
                string lastStage = "";
                DateTime lastT = DateTime.MinValue;
                UpdateService.Install(rel, dirArg, delegate(UpdateProgress p)
                {
                    DateTime now = DateTime.UtcNow;
                    if (p.Stage != lastStage || (now - lastT).TotalMilliseconds > 1500 || p.Stage == "done")
                    {
                        lastStage = p.Stage;
                        lastT = now;
                        CliLog(w, outFile, "[" + p.Stage + "] " + (p.Fraction >= 0 ? Math.Round(p.Fraction * 100).ToString("0") + "% " : "") + p.Text);
                    }
                }, CancellationToken.None);
                string exe = UpdateService.GameExePath(dirArg);
                string ver = UpdateService.InstalledVersion(dirArg);
                bool ok = File.Exists(exe) && ver == rel.Version && File.Exists(Path.Combine(dirArg, "ExoWorld", "Content", "Paks", "ExoWorld-Windows.ucas"));
                if (ok)
                {
                    CliLog(w, outFile, "SELFTEST_OK version=" + ver + " exe=" + exe);
                    return 0;
                }
                CliLog(w, outFile, "SELFTEST_FAIL verify exe=" + File.Exists(exe) + " version=" + (ver ?? "null"));
                return 3;
            }
            catch (Exception ex)
            {
                CliLog(w, outFile, "SELFTEST_FAIL " + ex.GetType().Name + ": " + ex.Message);
                return 4;
            }
            finally
            {
                if (w != null) { try { w.Dispose(); } catch { } }
            }
        }
    }
}
