// Private, versioned Windows helper. The player owns the UI and all decisions.
// This process can outlive Bloodify.exe long enough to replace it and restart.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Runtime.InteropServices;
using System.Runtime.Serialization;
using System.Runtime.Serialization.Json;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

internal static class Update {
    internal const string Installed = "0.2.4-win.2";
    internal const string Feed = "https://api.github.com/repos/yavasilek/Bloodify-Win/releases?per_page=100";
    internal const string Downloads = "https://github.com/yavasilek/Bloodify-Win/releases/download/";
    const int MB = 1024 * 1024;
    const string App = "Bloodify.exe";
    const string Tag = @"\Av(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})-win\.([1-9][0-9]{0,4})\z";

    [DataContract] internal class Release {
        [DataMember(IsRequired=true)] public bool draft { get; set; }
        [DataMember(IsRequired=true)] public bool prerelease { get; set; }
        [DataMember(IsRequired=true)] public string tag_name { get; set; }
        [DataMember] public Asset[] assets { get; set; }
    }
    [DataContract] internal class Asset {
        [DataMember] public string name { get; set; }
        [DataMember] public string digest { get; set; }
        [DataMember] public string browser_download_url { get; set; }
    }
    internal class Target {
        public string Version, Url, Digest;
    }

    static void Require(bool valid) {
        if (!valid) throw new InvalidDataException();
    }

    internal static Target Select(byte[] json, string installed) {
        var latest = new Version(installed.Replace("-win.", "."));
        Release candidate = null;
        using (var data = new MemoryStream(json, false)) {
            var reader = new DataContractJsonSerializer(typeof(Release[]));
            var releases = (Release[])reader.ReadObject(data);
            Require(releases != null);
            foreach (var item in releases) {
                if (item == null || item.draft || !item.prerelease || !Regex.IsMatch(item.tag_name ?? "", Tag)) continue;
                var version = new Version(item.tag_name.Substring(1).Replace("-win.", "."));
                if (version <= latest) continue;
                latest = version;
                candidate = item;
            }
        }
        if (candidate == null) return null;
        string label = candidate.tag_name.Substring(1);
        string name = "Bloodify-" + label + "-x64.zip";
        string url = Downloads + candidate.tag_name + "/" + name;
        Asset found = null;
        foreach (var a in candidate.assets ?? new Asset[0]) {
            if (a == null || a.name != name) continue;
            Require(found == null && a.browser_download_url == url &&
                    Regex.IsMatch(a.digest ?? "", @"\Asha256:[0-9a-f]{64}\z"));
            found = a;
        }
        Require(found != null);
        return new Target {Version=label, Url=url, Digest=found.digest};
    }

    static byte[] ReadLimited(Stream input, int limit) {
        using (var bytes = new MemoryStream()) {
            var block = new byte[65536];
            int n;
            while ((n = input.Read(block, 0, block.Length)) > 0) {
                Require(bytes.Length + n <= limit);
                bytes.Write(block, 0, n);
            }
            return bytes.ToArray();
        }
    }

    internal static bool AllowedRedirect(Uri u) {
        return u.IsAbsoluteUri && u.Scheme == "https" && u.Port == 443 && u.UserInfo == "" &&
            (u.Host == "release-assets.githubusercontent.com" || u.Host == "objects.githubusercontent.com" ||
             u.Host == "github-releases.githubusercontent.com");
    }

    internal static byte[] Get(string url) {
        bool feed = url == Feed;
        int limit = (feed ? 4 : 48) * MB;
        var uri = new Uri(url);
        for (int hop = 0; hop <= 2; hop++) {
            var request = (HttpWebRequest)WebRequest.Create(uri);
            request.UserAgent = "Bloodify-Win/" + Installed;
            request.Accept = feed ? "application/vnd.github+json" : "application/octet-stream";
            request.AllowAutoRedirect = false;
            request.Timeout = request.ReadWriteTimeout = 25000;
            using (var response = (HttpWebResponse)request.GetResponse()) {
                int status = (int)response.StatusCode;
                if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
                    Require(!feed);
                    uri = new Uri(response.Headers["Location"], UriKind.Absolute);
                    Require(AllowedRedirect(uri));
                    continue;
                }
                if (status != 200) throw new WebException();
                Require(response.ContentLength <= limit);
                using (var input = response.GetResponseStream()) return ReadLimited(input, limit);
            }
        }
        throw new InvalidDataException();
    }

    internal static string Digest(byte[] bytes) {
        using (var hash = SHA256.Create())
            return "sha256:" + BitConverter.ToString(hash.ComputeHash(bytes)).Replace("-", "").ToLowerInvariant();
    }

    internal static string Helper(string version) { return "bin/Updater-" + version + ".exe"; }

    internal static string[] Files(string version) {
        return new [] { "LICENSE", "NOTICES.txt", "icon.ico", "fonts/Geist-OFL.txt", "fonts/InstrumentSerif-OFL.txt",
            "fonts/geist-bold.ttf", "fonts/geist-half.ttf", "fonts/geist-medium.ttf", "fonts/geist-regular.ttf",
            "fonts/geist-title.ttf", "fonts/serif-title.ttf", Helper(version), App };
    }

    static void CheckExe(byte[] data, int subsystem) {
        Require(data.Length >= 160 && data[0] == 'M' && data[1] == 'Z');
        int pe = BitConverter.ToInt32(data, 60);
        Require(pe >= 64 && pe <= data.Length - 94 && BitConverter.ToUInt32(data, pe) == 0x4550 &&
                BitConverter.ToUInt16(data, pe+4) == 0x8664 && BitConverter.ToUInt16(data, pe+24) == 0x20b &&
                BitConverter.ToUInt16(data, pe+92) == subsystem);
    }

    internal static Dictionary<string,byte[]> Unpack(Target target, byte[] data) {
        Require(data.Length <= 48*MB && Digest(data) == target.Digest);
        var expected = new HashSet<string>(Files(target.Version), StringComparer.Ordinal);
        var files = new Dictionary<string,byte[]>(StringComparer.Ordinal);
        using (var zip = new ZipArchive(new MemoryStream(data, false), ZipArchiveMode.Read)) {
            int left = 96*MB;
            Require(zip.Entries.Count <= expected.Count + 3);
            foreach (var entry in zip.Entries) {
                string path = entry.FullName.Replace('\\', '/');
                if (path == "Bloodify/" || path == "Bloodify/fonts/" || path == "Bloodify/bin/") {
                    Require(entry.Length == 0);
                    continue;
                }
                Require(path.StartsWith("Bloodify/", StringComparison.Ordinal));
                string name = path.Substring("Bloodify/".Length);
                Require(expected.Remove(name) && entry.Length > 0 && entry.Length <= left);
                byte[] file;
                using (var input = entry.Open()) file = ReadLimited(input, (int)entry.Length);
                Require(file.Length == entry.Length);
                left -= file.Length;
                files.Add(name, file);
            }
        }
        Require(expected.Count == 0);
        CheckExe(files[App], 2);
        CheckExe(files[Helper(target.Version)], 3);
        Require(Encoding.ASCII.GetString(files[App]).Contains("Bloodify " + target.Version));
        return files;
    }

    static void CheckDirectory(string dir) {
        var attr = File.GetAttributes(dir);
        if ((attr & (FileAttributes.Directory | FileAttributes.ReparsePoint)) != FileAttributes.Directory)
            throw new UnauthorizedAccessException();
    }

    static void NewTree(string path) {
        if (Directory.Exists(path)) throw new IOException();
        Directory.CreateDirectory(path);
        Directory.CreateDirectory(Path.Combine(path, "fonts"));
        Directory.CreateDirectory(Path.Combine(path, "bin"));
    }

    internal static void Apply(string root, string stage, string backup, string[] names, Action start) {
        var changed = new Stack<string>();
        try {
            foreach (string name in names) {
                string src = Path.Combine(stage, name), dest = Path.Combine(root, name);
                if (File.Exists(dest)) File.Replace(src, dest, Path.Combine(backup, name));
                else File.Move(src, dest);
                changed.Push(name);
            }
            start();
        } catch {
            // Only touch known package files. Restore the executable first.
            while (changed.Count > 0) {
                string name = changed.Pop();
                string dest = Path.Combine(root, name), old = Path.Combine(backup, name);
                if (File.Exists(old)) File.Replace(old, dest, null);
                else File.Delete(dest);
            }
            throw;
        }
    }

    internal static void Session(string root, string installed, Func<string,byte[]> get, TextReader input,
                                 TextWriter output, Action awaitExit, Action start) {
        var target = Select(get(Feed), installed);
        if (target == null) { output.WriteLine("current"); return; }
        output.WriteLine("available:" + target.Version);
        if (input.ReadLine() != "download") return;
        var files = Unpack(target, get(target.Url));
        output.WriteLine("ready");
        if (input.ReadLine() != "install") return;
        CheckDirectory(root);
        CheckDirectory(Path.Combine(root, "bin"));
        CheckDirectory(Path.Combine(root, "fonts"));

        string token = Guid.NewGuid().ToString("N");
        string stage = Path.Combine(root, ".updating-" + token);
        string backup = Path.Combine(root, "previous-" + installed + "-" + token.Substring(0, 8));
        NewTree(stage);
        try {
            foreach (var pair in files) {
                string dest = Path.Combine(root, pair.Key);
                if (Directory.Exists(dest) || (File.Exists(dest) &&
                    (File.GetAttributes(dest) & (FileAttributes.ReadOnly | FileAttributes.ReparsePoint)) != 0))
                    throw new UnauthorizedAccessException();
                using (var stream = new FileStream(Path.Combine(stage, pair.Key), FileMode.CreateNew))
                    stream.Write(pair.Value, 0, pair.Value.Length);
            }
            NewTree(backup);
            // The running helper has its own versioned filename and stays locked until exit.
            string helper = Helper(installed);
            File.Copy(Path.Combine(root, helper), Path.Combine(backup, helper));
            output.WriteLine("restart");
            awaitExit();
            foreach (var pair in files)
                Require(Digest(File.ReadAllBytes(Path.Combine(stage, pair.Key))) == Digest(pair.Value));
            Apply(root, stage, backup, Files(target.Version), start);
        } finally {
            try { Directory.Delete(stage, true); } catch (IOException) {} catch (UnauthorizedAccessException) {}
        }
    }

    internal static Process Launch(string root) {
        var info = new ProcessStartInfo(Path.Combine(root, App)) { UseShellExecute=false, WorkingDirectory=root };
        var process = Process.Start(info);
        if (process == null || process.WaitForExit(2000)) throw new InvalidOperationException();
        return process;
    }

    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool GetExitCodeProcess(IntPtr process, out uint code);

    // The player is the parent, not a process we started. Keep its original
    // handle through shutdown, even if Windows reuses its PID.
    internal static Action BindPlayer(Process player, string root) {
        IntPtr handle = player.Handle;
        Require(handle != IntPtr.Zero &&
                String.Equals(player.MainModule.FileName, Path.Combine(root, App), StringComparison.OrdinalIgnoreCase));
        return delegate {
            uint code;
            if (!player.WaitForExit(30000) || !GetExitCodeProcess(handle, out code) || code != 0)
                throw new InvalidOperationException();
        };
    }

    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    static extern int MessageBox(IntPtr hwnd, string text, string title, uint type);

    static int Main(string[] args) { return Run(args, Get); }

    internal static int Run(string[] args, Func<string,byte[]> get) {
        int pid;
        if (args.Length != 2 || !int.TryParse(args[0], out pid) || (args[1] != "ru" && args[1] != "en")) return 1;
        bool closing = false;
        string root = Path.GetDirectoryName(Path.GetDirectoryName(typeof(Update).Assembly.Location));
        using (var output = new StreamWriter(Console.OpenStandardOutput(), Encoding.ASCII) {AutoFlush=true, NewLine="\n"})
        using (var input = new StreamReader(Console.OpenStandardInput(), Encoding.ASCII)) {
            try {
                ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
                using (var owner = Process.GetProcessById(pid)) {
                    Action awaitExit = BindPlayer(owner, root);
                    Session(root, Installed, get, input, output, delegate {
                        closing = true;
                        awaitExit();
                    }, delegate { Launch(root).Dispose(); });
                }
                return 0;
            } catch (Exception error) {
                if (closing) {
                    string message = args[1] == "ru"
                        ? "Установка не завершена. Откройте Bloodify.exe снова. Резервная копия находится в папке previous-* рядом с программой."
                        : "Installation did not finish. Reopen Bloodify.exe. Find the backup in previous-* next to the player.";
                    MessageBox(IntPtr.Zero, message, "Bloodify", 0x30);
                } else {
                    string code = error is WebException ? "network" :
                        error is InvalidDataException || error is SerializationException || error is UriFormatException ? "unsafe" :
                        error is UnauthorizedAccessException || error is IOException ? "access" : "failed";
                    try { output.WriteLine(code); } catch (IOException) {}
                }
                return 1;
            }
        }
    }
}
