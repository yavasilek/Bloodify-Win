// A separate test entry point, never included in the shipped helper.
using System;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Text;
using System.Threading;

internal static class UpdateTests {
    const string Old = "0.2.4-win.1", Next = "0.2.4-win.10";
    static readonly string Hash = "sha256:" + new string('a', 64);
    static int passed;

    static void Check(bool ok, string reason) {
        if (!ok) throw new Exception(reason);
        passed++;
    }
    static void Reject(Action action) {
        try { action(); } catch (InvalidDataException) { passed++; return; }
        throw new Exception("Unsafe update was accepted");
    }

    static string Release(string version, string hash) {
        string name = "Bloodify-" + version + "-x64.zip";
        return "{\"draft\":false,\"prerelease\":true,\"tag_name\":\"v" + version +
               "\",\"assets\":[{\"name\":\"" + name + "\",\"digest\":\"" + hash +
               "\",\"browser_download_url\":\"" + Update.Downloads + "v" + version + "/" + name + "\"}]}";
    }

    static byte[] Feed(string items) { return Encoding.UTF8.GetBytes("[" + items + "]"); }
    static Update.Target Select(string items) { return Update.Select(Feed(items), "0.2.4-win.2"); }

    static void Metadata() {
        string next = Release(Next, Hash);
        Check(Select(next + "," + Release("0.2.4-win.3", Hash)).Version == Next, "numeric sort");
        Check(Select(next + "," + Release("0.2.5-win.1", Hash)).Version == "0.2.5-win.1", "new patch");
        foreach (string v in new[] {Old,"0.2.4-win.2","0.2.3-win.99","0.2.5","0.2.5-win.0","0.2.5-win.01","1.2.3-win.2/../"})
            Check(Select(Release(v, Hash)) == null, "invalid or older " + v);
        Check(Select(next.Replace("false", "true")) == null, "draft");
        Check(Select(next.Replace("true", "false")) == null, "stable");
        foreach (string bad in new[] {next.Replace("yavasilek", "someone"), next.Replace("Bloodify-Win/", "bloodify/"),
                 next.Replace("x64", "arm64"), next.Replace(Hash, "sha256:bad"), next.Replace("https:", "http:"),
                 next.Replace("]}", "," + next.Substring(next.IndexOf('[')+1))})
            Reject(delegate { Select(bad); });
        Check(Update.AllowedRedirect(new Uri("https://release-assets.githubusercontent.com/x")), "GitHub assets");
        foreach (string url in new[] {"https://release-assets.githubusercontent.com.bad.com/", "http://objects.githubusercontent.com/",
                                     "https://user@objects.githubusercontent.com/", "https://objects.githubusercontent.com:444/"})
            Check(!Update.AllowedRedirect(new Uri(url)), "bad redirect");
    }

    static byte[] Fixture(string extra, bool badExe) {
        using (var stream = new MemoryStream()) {
            using (var zip = new ZipArchive(stream, ZipArchiveMode.Create, true)) {
                foreach (var name in Update.Files(Next)) {
                    var body = new byte[256];
                    bool app = name == "Bloodify.exe";
                    body[0] = 77; body[1] = 90; body[60] = 64; body[64] = 80; body[65] = 69;
                    body[68] = 100; body[69] = 134; body[88] = 11; body[89] = 2;
                    body[156] = (byte)(app && !badExe ? 2 : 3);
                    Encoding.ASCII.GetBytes("Bloodify " + Next).CopyTo(body, 180);
                    using (var dest = zip.CreateEntry("Bloodify/" + name).Open()) dest.Write(body, 0, body.Length);
                }
                if (extra != null) using (var dest = zip.CreateEntry(extra).Open()) dest.WriteByte(1);
            }
            return stream.ToArray();
        }
    }

    static void Packages() {
        foreach (var extra in new[] {"Bloodify/../extra.exe", "Bloodify/fonts/../../other", "Bloodify/Bloodify.exe",
                                     "Bloodify/bin/extra.exe", "Bloodify/state.json", "Bloodify/icon.ico:stream", null}) {
            var zip = Fixture(extra, extra == null);
            var target = Select(Release(Next, Update.Digest(zip)));
            Reject(delegate { Update.Unpack(target, zip); });
        }
        Reject(delegate { Update.Unpack(Select(Release(Next, Hash)), Fixture(null, false)); });
    }

    static void Simulate(string root) {
        byte[] zip = Fixture(null, false);
        var feed = Feed(Release(Next, Update.Digest(zip)));
        Func<string,byte[]> get = url => url == Update.Feed ? feed : zip;
        Action never = delegate { throw new Exception("Unexpected restart"); };
        Directory.CreateDirectory(Path.Combine(root, "bin"));
        Directory.CreateDirectory(Path.Combine(root, "fonts"));
        string app = Path.Combine(root, "Bloodify.exe"), own = Path.Combine(root, "personal.txt");
        File.WriteAllText(Path.Combine(root, Update.Helper(Old)), "old helper");
        File.WriteAllText(app, "original");
        File.WriteAllText(own, "keep");
        try {
            Update.Session(root, Old, url => { throw new WebException(); }, TextReader.Null, TextWriter.Null, never, never);
            throw new Exception("Network failure ignored");
        } catch (WebException) { passed++; }
        foreach (string commands in new[] {"", "install\n", "download\n", "download\ncancel\n"}) {
            var log = new StringWriter();
            Update.Session(root, Old, get, new StringReader(commands), log, never, never);
            Check(log.ToString().Contains("ready") == commands.StartsWith("download"), "download only by consent");
            Check(File.ReadAllText(app) == "original" && Directory.GetDirectories(root).Length == 2, "cancel");
        }
        Func<TextReader> confirm = () => new StringReader("download\ninstall\n");
        bool stopped = false;
        try {
            Update.Session(root, Old, get, confirm(), TextWriter.Null, delegate { stopped = true; }, delegate {
                Check(stopped && File.ReadAllBytes(app).Length == 256, "replace only after exit");
                throw new InvalidOperationException("launch failed");
            });
            throw new Exception("Failure ignored");
        } catch (InvalidOperationException error) { Check(error.Message == "launch failed", "launch error"); }
        Check(File.ReadAllText(app) == "original" && !File.Exists(Path.Combine(root, Update.Helper(Next))), "launch rollback");
        try {
            Update.Session(root, Old, get, confirm(), TextWriter.Null, delegate {
                Directory.CreateDirectory(Path.Combine(root, "fonts", "geist-bold.ttf"));
            }, never);
            throw new Exception("Conflict ignored");
        } catch (IOException) { passed++; } catch (UnauthorizedAccessException) { passed++; }
        Check(!File.Exists(Path.Combine(root, "LICENSE")) && File.ReadAllText(app) == "original", "partial rollback");
        Directory.Delete(Path.Combine(root, "fonts", "geist-bold.ttf"));
        var output = new StringWriter();
        Update.Session(root, Old, get, confirm(), output, delegate {}, delegate {});
        Check(output.ToString().Replace("\r","") == "available:" + Next + "\nready\nrestart\n", "protocol");
        Check(File.ReadAllBytes(app).Length == 256 && File.ReadAllText(own) == "keep", "update, keep user files");
        Check(Directory.GetDirectories(root, ".updating-*").Length == 0, "cleanup");
    }

    // On the Windows runner use the real zip, a disposable copy of the running player
    // and a local feed representing the next release. No live GitHub publication needed.
    static void Upgrade(string archive, string root, int pid) {
        var zip = File.ReadAllBytes(archive);
        var feed = Feed(Release(Update.Installed, Update.Digest(zip)));
        var expected = Update.Unpack(Update.Select(feed, Old), zip);
        string marker = Path.Combine(root, "LICENSE");
        File.WriteAllText(marker, "previous license");
        File.Move(Path.Combine(root, Update.Helper(Update.Installed)), Path.Combine(root, Update.Helper(Old)));
        using (var before = Process.GetProcessById(pid)) {
            Check(String.Equals(Path.Combine(root, "Bloodify.exe"), before.MainModule.FileName, StringComparison.OrdinalIgnoreCase), "wrong player");
            Process after = null;
            try {
                Update.Session(root, Old, url => url == Update.Feed ? feed : zip, new StringReader("download\ninstall\n"),
                    Console.Out, delegate {
                        Check(before.CloseMainWindow() && before.WaitForExit(15000) && before.ExitCode == 0, "cannot close player");
                    }, delegate { after = Update.Launch(root); });
                Check(after != null, "no restart");
                for (int i = 0; i < 100 && after.MainWindowHandle == IntPtr.Zero; i++) { Thread.Sleep(200); after.Refresh(); }
                Check(after.MainWindowTitle == "Bloodify Win" && after.Responding, "no responsive window after upgrade");
                foreach (var entry in expected)
                    Check(Update.Digest(File.ReadAllBytes(Path.Combine(root, entry.Key))) == Update.Digest(entry.Value), entry.Key);
                string backup = Directory.GetDirectories(root, "previous-*")[0];
                Check(File.ReadAllText(Path.Combine(backup, "LICENSE")) == "previous license", "missing backup");
                Check(after.CloseMainWindow() && after.WaitForExit(15000) && after.ExitCode == 0, "cannot close updated player");
                Console.WriteLine("Packaged update, backup and GUI restart passed");
            } finally {
                if (after != null) { if (!after.HasExited) after.Kill(); after.Dispose(); }
            }
        }
    }

    static void Main(string[] args) {
        if (args.Length == 2) {
            // Only the bridge test invokes this entry point as a child process.
            var zip = Fixture(null, false);
            var feed = Feed(Release(Next, Update.Digest(zip)));
            Environment.ExitCode = Update.Run(args, url => url == Update.Feed ? feed : zip);
            return;
        }
        if (args.Length == 3) { Upgrade(args[0], args[1], int.Parse(args[2])); return; }
        Metadata();
        Packages();
        string root = Path.Combine(Path.GetTempPath(), "Bloodify " + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try { Simulate(root); } finally { Directory.Delete(root, true); }
        Console.WriteLine("Update checks passed: " + passed);
    }
}
