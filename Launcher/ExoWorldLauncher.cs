// ExoWorld Launcher — installer / updater / game launcher for ExoWorld PC builds.
// Target: .NET Framework 4.x (C# 5), compiled with the in-box csc.exe into a single small WinForms EXE.
// Flow: on start it reads latest.json from the GitHub Release (releases/latest/download/latest.json), compares the
// version with <installDir>\ExoWorld.version, shows an Update / Install / Play button, downloads the release parts
// (with resume + SHA-256 verification), extracts them to a staging folder and atomically swaps the installation,
// then (optionally) launches ExoWorld.exe.
//
// Command line (for QA / automation):
//   ExoWorldLauncher.exe [--install-dir <dir>]
//   ExoWorldLauncher.exe --check-only <outFile>
//   ExoWorldLauncher.exe --selftest-update <dir> <outLogFile>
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
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace ExoWorldLauncher
{
    // ======================================================================================================== paths / log
    internal static class AppPaths
    {
        public static readonly string DataDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "ExoWorldLauncher");
        public static readonly string ConfigFile = Path.Combine(DataDir, "config.txt");
        public static readonly string LogFile = Path.Combine(DataDir, "launcher.log");
        public static readonly string DefaultInstallDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "ExoWorld");
        private static readonly object LogLock = new object();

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

        public static string LoadInstallDir()
        {
            try
            {
                if (File.Exists(ConfigFile))
                {
                    foreach (string line in File.ReadAllLines(ConfigFile, Encoding.UTF8))
                    {
                        if (line.StartsWith("installDir=", StringComparison.OrdinalIgnoreCase))
                        {
                            string v = line.Substring("installDir=".Length).Trim();
                            if (v.Length > 0) return v;
                        }
                    }
                }
            }
            catch { }
            return DefaultInstallDir;
        }

        public static void SaveInstallDir(string dir)
        {
            try
            {
                EnsureDir();
                File.WriteAllText(ConfigFile, "installDir=" + dir + "\r\n", Encoding.UTF8);
            }
            catch { }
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
        public string Version = "";
        public string Tag = "";
        public string Exe = "ExoWorld.exe";
        public string ArchiveName = "";
        public long ArchiveSize;
        public string ArchiveSha256 = "";
        public long InstallBytes;
        public string Notes = "";
        public List<ReleasePart> Parts = new List<ReleasePart>();

        public string PartUrl(ReleasePart p)
        {
            string tag = string.IsNullOrEmpty(Tag) ? ("v" + Version) : Tag;
            return "https://github.com/" + Repo + "/releases/download/" + Uri.EscapeDataString(tag) + "/" + Uri.EscapeDataString(p.Name);
        }

        public string ManifestUrl
        {
            get { return "https://github.com/" + Repo + "/releases/latest/download/latest.json"; }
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
            r.InstallBytes = (long)MiniJson.GetNum(root, "installBytes", 0);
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
                StringBuilder sb = new StringBuilder(hash.Length * 2);
                for (int i = 0; i < hash.Length; i++) sb.Append(hash[i].ToString("x2"));
                return sb.ToString();
            }
        }

        private static void Report(Action<UpdateProgress> cb, string stage, string text, double fraction)
        {
            if (cb == null) return;
            UpdateProgress p = new UpdateProgress();
            p.Stage = stage;
            p.Text = text;
            p.Fraction = fraction;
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
                            Report(progress, "download", "Скачивание: часть " + (partIndex + 1) + " из " + partCount + "  ·  " + FmtMb(local) + " / " + FmtMb(partTotal) + " МБ", frac);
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
                        Report(progress, "download", "Скачивание: часть " + (i + 1) + " из " + rel.Parts.Count + "  ·  подготовка…", totalBytes > 0 ? Math.Min(0.80, 0.80 * (double)doneBytes / (double)totalBytes) : -1);
                        DownloadPart(http, rel.PartUrl(part), partPath, part, doneBytes, totalBytes, i, rel.Parts.Count, progress, ct);
                        long got = new FileInfo(partPath).Length;
                        if (part.Size > 0 && got != part.Size)
                        {
                            DeleteFileSafe(partPath);
                            throw new IOException("Размер части " + part.Name + " не совпал: получено " + got + " из " + part.Size + " байт. Проверьте соединение и повторите.");
                        }
                        if (part.Sha256.Length > 0)
                        {
                            Report(progress, "verify", "Проверка целостности: часть " + (i + 1) + " из " + rel.Parts.Count + "…", totalBytes > 0 ? Math.Min(0.82, 0.80 + 0.02 * (i + 1) / rel.Parts.Count) : -1);
                            string sha = Sha256File(partPath);
                            if (!string.Equals(sha, part.Sha256, StringComparison.OrdinalIgnoreCase))
                            {
                                DeleteFileSafe(partPath);
                                throw new IOException("Хэш SHA-256 части " + part.Name + " не совпал — файл повреждён, скачайте заново.");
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
            Report(progress, "merge", "Сборка архива из " + rel.Parts.Count + " част(ей)…", 0.83);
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
                throw new IOException("Размер собранного архива не совпал с манифестом (" + new FileInfo(archivePath).Length + " вместо " + rel.ArchiveSize + ").");
            }
            if (rel.ArchiveSha256.Length > 0)
            {
                string sha = Sha256File(archivePath);
                if (!string.Equals(sha, rel.ArchiveSha256, StringComparison.OrdinalIgnoreCase))
                {
                    throw new IOException("Хэш SHA-256 архива не совпал — архив повреждён.");
                }
            }
            AppPaths.Log("Archive merged and verified: " + archivePath + " (" + new FileInfo(archivePath).Length + " bytes)");

            // ---- extract to staging
            string staging = installDir.TrimEnd('\\', '/') + ".staging";
            DeleteDirSafe(staging);
            Directory.CreateDirectory(staging);
            Report(progress, "extract", "Распаковка…", 0.86);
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
                    if (!full.StartsWith(stagingRoot, StringComparison.OrdinalIgnoreCase)) throw new IOException("Небезопасный путь в архиве: " + e.FullName);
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
                        Report(progress, "extract", "Распаковка: " + FmtMb(doneUncomp) + " / " + FmtMb(totalUncomp) + " МБ", frac);
                    }
                }
            }

            // ---- validate staging
            ct.ThrowIfCancellationRequested();
            string stagedExe = Path.Combine(staging, rel.Exe);
            if (!File.Exists(stagedExe))
            {
                throw new IOException("В архиве нет " + rel.Exe + " — установка отменена, старая версия не тронута.");
            }

            // ---- swap into installDir
            Report(progress, "commit", "Установка файлов…", 0.985);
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
                    throw new IOException("Не удалось удалить старый файл " + p + " (возможно, игра ещё запущена). Закройте ExoWorld и повторите.\n" + ex.Message);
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
            Report(progress, "done", "Установлено: ExoWorld " + rel.Version, 1.0);
        }
    }

    // ======================================================================================================== UI helpers
    internal static class Ui
    {
        public static readonly Color Bg = Color.FromArgb(13, 16, 20);
        public static readonly Color Bg2 = Color.FromArgb(17, 22, 29);
        public static readonly Color Card = Color.FromArgb(21, 27, 35);
        public static readonly Color CardBorder = Color.FromArgb(35, 46, 60);
        public static readonly Color Accent = Color.FromArgb(255, 122, 26);
        public static readonly Color AccentDim = Color.FromArgb(120, 62, 20);
        public static readonly Color TextMain = Color.FromArgb(242, 245, 248);
        public static readonly Color TextDim = Color.FromArgb(139, 152, 168);
        public static readonly Color Green = Color.FromArgb(56, 210, 122);
        public static readonly Color Yellow = Color.FromArgb(255, 196, 64);
        public static readonly Color Red = Color.FromArgb(255, 96, 96);
        public static readonly Color BtnDark = Color.FromArgb(28, 36, 47);

        public static GraphicsPath RoundRect(RectangleF r, float radius)
        {
            GraphicsPath gp = new GraphicsPath();
            float d = radius * 2f;
            if (d > r.Width) d = r.Width;
            if (d > r.Height) d = r.Height;
            gp.AddArc(r.X, r.Y, d, d, 180, 90);
            gp.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            gp.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            gp.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            gp.CloseFigure();
            return gp;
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

        public static Font MakeFont(float px, FontStyle style)
        {
            // sizes in this file are given in pixels at 96 DPI
            float pt = px * 0.75f;
            return new Font("Segoe UI", pt, style, GraphicsUnit.Point);
        }
    }

    internal sealed class FlatBtn : Button
    {
        public bool Primary;
        public bool Hover;
        private bool pressed;

        public FlatBtn()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.SupportsTransparentBackColor, true);
            FlatStyle = FlatStyle.Flat;
            FlatAppearance.BorderSize = 0;
            BackColor = Color.Transparent;
            Font = Ui.MakeFont(13f, FontStyle.Bold);
            ForeColor = Ui.TextMain;
            Cursor = Cursors.Hand;
            TabStop = false;
        }

        protected override void OnMouseEnter(EventArgs e) { Hover = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { Hover = false; pressed = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnMouseDown(MouseEventArgs mevent) { pressed = true; Invalidate(); base.OnMouseDown(mevent); }
        protected override void OnMouseUp(MouseEventArgs mevent) { pressed = false; Invalidate(); base.OnMouseUp(mevent); }

        protected override void OnPaint(PaintEventArgs pevent)
        {
            Graphics g = pevent.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            Color fill;
            Color text;
            Color border;
            if (!Enabled)
            {
                fill = Primary ? Color.FromArgb(70, 52, 38) : Color.FromArgb(24, 30, 39);
                text = Color.FromArgb(120, 130, 142);
                border = Ui.CardBorder;
            }
            else if (Primary)
            {
                fill = pressed ? Color.FromArgb(224, 100, 14) : (Hover ? Color.FromArgb(255, 142, 56) : Ui.Accent);
                text = Color.FromArgb(20, 14, 8);
                border = Color.FromArgb(255, 160, 90);
            }
            else
            {
                fill = pressed ? Color.FromArgb(22, 29, 38) : (Hover ? Color.FromArgb(36, 46, 60) : Ui.BtnDark);
                text = Ui.TextMain;
                border = Ui.CardBorder;
            }
            RectangleF r = new RectangleF(0.5f, 0.5f, Width - 1f, Height - 1f);
            Ui.FillRound(g, r, 9f, fill, border, 1f);
            TextRenderer.DrawText(g, Text, Font, new Rectangle(0, 0, Width, Height), text,
                TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
        }
    }

    // ======================================================================================================== main window
    internal sealed class MainForm : Form
    {
        private const int WM_NCLBUTTONDOWN = 0xA1;
        private const int HTCAPTION = 0x2;
        [DllImport("user32.dll")] private static extern bool ReleaseCapture();
        [DllImport("user32.dll")] private static extern IntPtr SendMessage(IntPtr hWnd, int msg, int wParam, int lParam);
        [DllImport("user32.dll")] private static extern bool SetProcessDPIAware();

        private readonly bool _en;
        private string _installDir;
        private string _installedVersion; // null = not installed
        private ReleaseInfo _latest;
        private string _checkError = "";
        private bool _checking;
        private bool _busy;
        private UpdateProgress _progress;
        private string _statusText = "";
        private Color _statusColor = Ui.TextDim;
        private string _fatalError = "";
        private DateTime _lastUiUpdate = DateTime.MinValue;
        private CancellationTokenSource _cts;
        private System.Windows.Forms.Timer _retryTimer;
        private int _autoTries;
        private const int MaxAutoTries = 120; // 120 x 5 s = 10 min of automatic retries while the release is not published yet

        private FlatBtn _btnPrimary;
        private FlatBtn _btnPlay;
        private FlatBtn _btnCheck;
        private FlatBtn _btnCancel;
        private FlatBtn _btnFolder;
        private FlatBtn _btnClose;
        private FlatBtn _btnMin;
        private CheckBox _chkAutoLaunch;
        private LinkLabel _linkReleases;

        // layout rectangles (form client coordinates)
        private Rectangle _rcCardVer = new Rectangle(28, 96, 704, 112);
        private Rectangle _rcCardDir = new Rectangle(28, 220, 704, 74);
        private Rectangle _rcBar = new Rectangle(28, 322, 704, 10);

        public MainForm(string installDirArg, bool en)
        {
            _en = en;
            _installDir = !string.IsNullOrEmpty(installDirArg) ? installDirArg : AppPaths.LoadInstallDir();
            _installedVersion = UpdateService.InstalledVersion(_installDir);
            Text = "ExoWorld Launcher";
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(760, 530);
            BackColor = Ui.Bg;
            DoubleBuffered = true;
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer, true);
            Font = Ui.MakeFont(12f, FontStyle.Regular);
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            _btnPrimary = NewBtn("", true, new Rectangle(28, 394, 290, 54), 15f);
            _btnPrimary.Click += delegate { OnPrimary(); };
            _btnPlay = NewBtn(T("Играть", "Play"), false, new Rectangle(330, 400, 130, 42), 13f);
            _btnPlay.Click += delegate { OnPlay(); };
            _btnCheck = NewBtn(T("Проверить обновления", "Check for updates"), false, new Rectangle(470, 400, 180, 42), 10.5f);
            _btnCheck.Click += delegate { _autoTries = 0; StartCheck(); };
            _btnCancel = NewBtn(T("Отмена", "Cancel"), false, new Rectangle(660, 400, 72, 42), 11f);
            _btnCancel.Click += delegate { OnCancel(); };
            _btnFolder = NewBtn(T("Выбрать папку…", "Choose folder…"), false, new Rectangle(560, 238, 154, 36), 10.5f);
            _btnFolder.Click += delegate { OnChooseFolder(); };
            _btnClose = NewBtn("✕", false, new Rectangle(760 - 50, 14, 34, 30), 12f);
            _btnClose.Click += delegate { Close(); };
            _btnMin = NewBtn("—", false, new Rectangle(760 - 90, 14, 34, 30), 12f);
            _btnMin.Click += delegate { WindowState = FormWindowState.Minimized; };

            _chkAutoLaunch = new CheckBox();
            _chkAutoLaunch.Text = T("Запустить игру после установки", "Launch the game after installation");
            _chkAutoLaunch.AutoSize = true;
            _chkAutoLaunch.Location = new Point(30, 462);
            _chkAutoLaunch.ForeColor = Ui.TextDim;
            _chkAutoLaunch.BackColor = Color.Transparent;
            _chkAutoLaunch.Font = Ui.MakeFont(11.5f, FontStyle.Regular);
            _chkAutoLaunch.Checked = true;
            _chkAutoLaunch.TabStop = false;
            Controls.Add(_chkAutoLaunch);

            _linkReleases = new LinkLabel();
            _linkReleases.Text = T("Релизы на GitHub ↗", "GitHub releases ↗");
            _linkReleases.AutoSize = true;
            _linkReleases.LinkColor = Ui.Accent;
            _linkReleases.ActiveLinkColor = Ui.Accent;
            _linkReleases.VisitedLinkColor = Ui.Accent;
            _linkReleases.LinkBehavior = LinkBehavior.HoverUnderline;
            _linkReleases.BackColor = Color.Transparent;
            _linkReleases.Font = Ui.MakeFont(11f, FontStyle.Regular);
            _linkReleases.Location = new Point(616, 494);
            _linkReleases.LinkClicked += delegate { try { Process.Start("https://github.com/" + ReleaseInfo.Repo + "/releases"); } catch { } };
            Controls.Add(_linkReleases);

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

            MouseDown += OnFormMouseDown;
            Shown += delegate { _autoTries = 0; StartCheck(); };
            KeyPreview = true;
            KeyDown += delegate(object s, KeyEventArgs e) { if (e.KeyCode == Keys.Escape && _busy) OnCancel(); };
        }

        private string T(string ru, string en) { return _en ? en : ru; }

        private FlatBtn NewBtn(string text, bool primary, Rectangle rc, float fontPx)
        {
            FlatBtn b = new FlatBtn();
            b.Text = text;
            b.Primary = primary;
            b.Bounds = rc;
            b.Font = Ui.MakeFont(fontPx, FontStyle.Bold);
            Controls.Add(b);
            return b;
        }

        private void OnFormMouseDown(object sender, MouseEventArgs e)
        {
            if (e.Button == MouseButtons.Left && e.Y < 90)
            {
                ReleaseCapture();
                SendMessage(Handle, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            }
        }

        protected override void OnResize(EventArgs e)
        {
            base.OnResize(e);
            try
            {
                using (GraphicsPath gp = Ui.RoundRect(new RectangleF(0, 0, Width, Height), 14f))
                {
                    Region = new Region(gp);
                }
            }
            catch { }
        }

        // ------------------------------------------------------------------------------------------------ actions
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
                    _fatalError = "";
                    UpdateStatusFromState();
                    Invalidate();
                }
            }
        }

        private string ErrorText(string code)
        {
            if (code == "404") return T("релиз ещё не опубликован на GitHub (404)", "the release is not published on GitHub yet (404)");
            if (code == "network") return T("нет соединения с github.com", "cannot reach github.com");
            if (code == "timeout") return T("таймаут соединения с github.com", "github.com connection timed out");
            if (code.StartsWith("http:")) return T("GitHub ответил кодом ", "GitHub returned code ") + code.Substring(5);
            return code;
        }

        private void StartCheck()
        {
            if (_busy || _checking) return;
            _retryTimer.Stop();
            _checking = true;
            _checkError = "";
            _fatalError = "";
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
                        UpdateStatusFromState();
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
            _fatalError = "";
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

        private void UpdateButtons()
        {
            bool installed = UpdateService.IsInstalled(_installDir);
            _btnPrimary.Visible = true;
            _btnPlay.Visible = installed && !_busy;
            _btnCheck.Visible = !_busy;
            _btnCancel.Visible = _busy;
            _btnFolder.Visible = !_busy;
            _btnPrimary.Enabled = !_busy && !_checking && (_latest != null || _checkError.Length > 0 || installed);
            _btnPlay.Enabled = !_busy && installed;
            _btnCheck.Enabled = !_busy && !_checking;
            if (_busy)
            {
                _btnPrimary.Text = T("Подождите…", "Please wait…");
                _btnPrimary.Enabled = false;
                return;
            }
            if (_checking)
            {
                _btnPrimary.Text = T("Проверка…", "Checking…");
                return;
            }
            if (_latest == null)
            {
                _btnPrimary.Text = T("Повторить проверку", "Retry check");
                return;
            }
            if (!installed)
            {
                _btnPrimary.Text = T("Установить игру  ·  v" + _latest.Version, "Install game  ·  v" + _latest.Version);
            }
            else if (UpdateAvailable)
            {
                _btnPrimary.Text = T("Обновить до v" + _latest.Version, "Update to v" + _latest.Version);
            }
            else
            {
                _btnPrimary.Text = T("Играть  ·  v" + _installedVersion, "Play  ·  v" + _installedVersion);
            }
        }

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
                        _statusText = T("Недостаточно места на диске " + root + ": нужно ~" + ((need + 1073741824L) / 1073741824L) + " ГБ свободно.", "Not enough free space on " + root + ": need ~" + ((need + 1073741824L) / 1073741824L) + " GB.");
                        _statusColor = Ui.Red;
                        Invalidate();
                        return;
                    }
                }
            }
            catch { }
            _busy = true;
            _fatalError = "";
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
                catch (OperationCanceledException) { err = T("Установка отменена.", "Installation cancelled."); }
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
                        if (err != null)
                        {
                            _progress = null;
                            _statusText = err;
                            _statusColor = Ui.Red;
                            UpdateButtons();
                            Invalidate();
                        }
                        else
                        {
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

        // ------------------------------------------------------------------------------------------------ painting
        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.ClearTypeGridFit;

            // background with subtle vertical gradient + glow
            using (LinearGradientBrush lg = new LinearGradientBrush(new Rectangle(0, 0, Width, Height), Ui.Bg, Ui.Bg2, 90f))
            {
                g.FillRectangle(lg, 0, 0, Width, Height);
            }
            using (SolidBrush glow = new SolidBrush(Color.FromArgb(22, 255, 122, 26)))
            {
                g.FillEllipse(glow, -180, -160, 520, 420);
            }
            using (Pen border = new Pen(Ui.CardBorder, 1f))
            {
                g.DrawRectangle(border, 0, 0, Width - 1, Height - 1);
            }

            // header
            using (SolidBrush acc = new SolidBrush(Ui.Accent)) g.FillRectangle(acc, 28, 24, 4, 42);
            Font fTitle = Ui.MakeFont(25f, FontStyle.Bold);
            Font fSub = Ui.MakeFont(10f, FontStyle.Bold);
            Font fLbl = Ui.MakeFont(9f, FontStyle.Bold);
            Font fVal = Ui.MakeFont(15f, FontStyle.Bold);
            Font fText = Ui.MakeFont(11.5f, FontStyle.Regular);
            Font fSm = Ui.MakeFont(10.5f, FontStyle.Regular);
            Font fTiny = Ui.MakeFont(9.5f, FontStyle.Regular);
            using (SolidBrush tb = new SolidBrush(Ui.TextMain)) g.DrawString("EXO", fTitle, tb, 40, 16);
            SizeF wExo = g.MeasureString("EXO", fTitle);
            using (SolidBrush ab = new SolidBrush(Ui.Accent)) g.DrawString("WORLD", fTitle, ab, 40 + wExo.Width - 3, 16);
            SizeF wWorld = g.MeasureString("WORLD", fTitle);
            using (SolidBrush db = new SolidBrush(Ui.TextDim))
            {
                g.DrawString(T("ЛАУНЧЕР  ·  УСТАНОВКА И ОБНОВЛЕНИЕ ИГРЫ", "LAUNCHER  ·  GAME INSTALLER & UPDATER"), fSub, db, 40 + wExo.Width + wWorld.Width - 2, 36);
            }

            // ---- card: versions
            Ui.FillRound(g, _rcCardVer, 12f, Ui.Card, Ui.CardBorder, 1f);
            int midX = _rcCardVer.X + 352;
            using (Pen sep = new Pen(Ui.CardBorder, 1f)) g.DrawLine(sep, midX, _rcCardVer.Y + 16, midX, _rcCardVer.Y + 62);
            using (SolidBrush db = new SolidBrush(Ui.TextDim))
            {
                g.DrawString(T("УСТАНОВЛЕННАЯ ВЕРСИЯ", "INSTALLED VERSION"), fLbl, db, _rcCardVer.X + 22, _rcCardVer.Y + 14);
                g.DrawString(T("ПОСЛЕДНЯЯ ВЕРСИЯ НА GITHUB", "LATEST VERSION ON GITHUB"), fLbl, db, midX + 22, _rcCardVer.Y + 14);
            }
            string instTxt = _installedVersion != null ? ("v" + _installedVersion) : T("не установлена", "not installed");
            string latTxt = _checking ? T("проверка…", "checking…") : (_latest != null ? ("v" + _latest.Version) : "—");
            Color instCol = _installedVersion != null ? Ui.TextMain : Ui.TextDim;
            Color latCol = _latest == null ? Ui.TextDim : (_installedVersion == null || UpdateAvailable ? Ui.Yellow : Ui.Green);
            using (SolidBrush b = new SolidBrush(instCol)) g.DrawString(instTxt, fVal, b, _rcCardVer.X + 22, _rcCardVer.Y + 33);
            using (SolidBrush b = new SolidBrush(latCol)) g.DrawString(latTxt, fVal, b, midX + 22, _rcCardVer.Y + 33);
            if (_latest != null && !_checking)
            {
                Color dot = latCol;
                using (SolidBrush b = new SolidBrush(dot)) g.FillEllipse(b, midX + 4, _rcCardVer.Y + 39, 9, 9);
            }
            // status line inside the card
            using (SolidBrush b = new SolidBrush(_statusColor))
            {
                Rectangle sr = new Rectangle(_rcCardVer.X + 22, _rcCardVer.Y + 74, _rcCardVer.Width - 44, 26);
                TextRenderer.DrawText(g, _statusText, fText, sr, _statusColor, TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
            }

            // ---- card: install folder
            Ui.FillRound(g, _rcCardDir, 12f, Ui.Card, Ui.CardBorder, 1f);
            using (SolidBrush db = new SolidBrush(Ui.TextDim)) g.DrawString(T("ПАПКА УСТАНОВКИ", "INSTALL FOLDER"), fLbl, db, _rcCardDir.X + 22, _rcCardDir.Y + 14);
            Rectangle pr = new Rectangle(_rcCardDir.X + 22, _rcCardDir.Y + 34, _rcCardDir.Width - 200, 28);
            TextRenderer.DrawText(g, _installDir, fText, pr, Ui.TextMain, TextFormatFlags.VerticalCenter | TextFormatFlags.PathEllipsis | TextFormatFlags.NoPrefix);

            // ---- progress
            double frac = _progress != null ? _progress.Fraction : 0.0;
            Ui.FillRound(g, new RectangleF(_rcBar.X, _rcBar.Y, _rcBar.Width, _rcBar.Height), 5f, Color.FromArgb(30, 38, 48), Color.FromArgb(38, 48, 62), 1f);
            if (_busy)
            {
                int fw = (int)(_rcBar.Width * Math.Max(0.02, Math.Min(1.0, frac)));
                using (LinearGradientBrush bg = new LinearGradientBrush(new Rectangle(_rcBar.X, _rcBar.Y, _rcBar.Width, _rcBar.Height), Ui.Accent, Color.FromArgb(255, 170, 80), 0f))
                {
                    g.FillRectangle(bg, _rcBar.X + 1, _rcBar.Y + 1, Math.Max(4, fw - 2), _rcBar.Height - 2);
                }
            }
            else if (_progress != null && _progress.Stage == "done")
            {
                using (SolidBrush b = new SolidBrush(Ui.Green)) g.FillRectangle(b, _rcBar.X + 1, _rcBar.Y + 1, _rcBar.Width - 2, _rcBar.Height - 2);
            }
            string progTxt = _busy && _progress != null ? _progress.Text : "";
            string pct = _busy && frac >= 0 ? (Math.Round(Math.Min(1.0, Math.Max(0.0, frac)) * 100.0)).ToString("0", CultureInfo.InvariantCulture) + " %" : "";
            using (SolidBrush db = new SolidBrush(Ui.TextDim))
            {
                TextRenderer.DrawText(g, progTxt, fSm, new Rectangle(_rcBar.X, _rcBar.Y + 18, _rcBar.Width - 80, 22), Ui.TextDim, TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
                TextRenderer.DrawText(g, pct, fSm, new Rectangle(_rcBar.Right - 80, _rcBar.Y + 18, 80, 22), Ui.TextMain, TextFormatFlags.Right | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPrefix);
            }

            // footer
            using (SolidBrush db = new SolidBrush(Ui.TextDim))
            {
                g.DrawString(T("GitHub: " + ReleaseInfo.Repo + "  ·  Windows 10/11 x64  ·  ~3 ГБ на диске", "GitHub: " + ReleaseInfo.Repo + "  ·  Windows 10/11 x64  ·  ~3 GB on disk"), fTiny, db, 28, 497);
            }
            fTitle.Dispose(); fSub.Dispose(); fLbl.Dispose(); fVal.Dispose(); fText.Dispose(); fSm.Dispose(); fTiny.Dispose();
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
            for (int i = 0; i < args.Length; i++)
            {
                if (args[i] == "--check-only")
                {
                    cli = true;
                    cliMode = args[i];
                    if (i + 1 < args.Length) { cliOut = args[i + 1]; i++; }
                }
                else if (args[i] == "--selftest-update")
                {
                    cli = true;
                    cliMode = args[i];
                    if (i + 1 < args.Length) { dirArg = args[i + 1]; i++; }
                    if (i + 1 < args.Length) { cliOut = args[i + 1]; i++; }
                }
                else if (args[i] == "--install-dir" && i + 1 < args.Length)
                {
                    dirArg = args[i + 1];
                    i++;
                }
            }
            if (cli) return RunCli(cliMode, dirArg, cliOut);

            try { SetProcessDPIAware(); } catch { }
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            CultureInfo ci = CultureInfo.CurrentUICulture;
            bool en = !ci.TwoLetterISOLanguageName.Equals("ru", StringComparison.OrdinalIgnoreCase);
            AppPaths.Log("Launcher start (en=" + en + ", dir=" + (dirArg ?? "") + ")");
            Application.Run(new MainForm(dirArg, en));
            return 0;
        }

        private static void CliLog(StreamWriter w, string outFile, string msg)
        {
            AppPaths.Log("[cli] " + msg);
            if (w != null) { try { w.WriteLine(msg); w.Flush(); } catch { } }
            try { Console.WriteLine(msg); } catch { }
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
                CliLog(w, outFile, "checking latest release from github.com/" + ReleaseInfo.Repo);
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
