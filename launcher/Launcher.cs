using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyTitle("Bloodshot Remaster Launcher")]
[assembly: AssemblyProduct("Bloodshot Remaster")]
[assembly: AssemblyVersion("2.0.0.0")]

internal class Release {
    public int schema { get; set; }
    public int build { get; set; }
    public int size { get; set; }
    public string sha256 { get; set; }
    public int revision { get; set; }
    public Entry[] files { get; set; }
}
internal class Entry {
    public string path { get; set; }
    public string sha256 { get; set; }
}

internal static class Launcher {
    const string Releases = "https://github.com/gamezone047/bloodshot-remaster/releases/";
    const string Channel = "https://raw.githubusercontent.com/gamezone047/bloodshot-remaster/main/launcher.json";
    const int MB = 1024 * 1024;
    static readonly string Self = Application.ExecutablePath;
    static readonly string Home = Path.GetDirectoryName(Self);
    const string Settings = @"HKEY_CURRENT_USER\Software\Bloodshot Remaster";
    static string Root;
    static string Game { get { return Path.Combine(Root, "Bloodshot.exe"); } }
    static readonly string[] Required = { "Bloodshot.exe", "data/build.json", "data/updater.ps1",
        "data/game.bin", "data/runtime/bloodshot-core.exe", "data/runtime/SDL2.dll" };
    static Action<string,int> progress = delegate {};
    static readonly CancellationTokenSource Cancel = new CancellationTokenSource();

    [STAThread]
    static int Main(string[] args) {
        ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
        Application.EnableVisualStyles();
        bool silent = args.Length > 0 && args[0] == "--install-only";
        bool resumed = Array.IndexOf(args, "--resumed") >= 0;
        if (silent) {
            try {
                Root = args.Length > 1 ? Destination(args[1]) : Path.Combine(Home, "Bloodshot");
                Run(true, resumed);
                return Environment.ExitCode;
            }
            catch (Exception e) { Console.Error.WriteLine(e); return 1; }
        }
        bool change = (Control.ModifierKeys & Keys.Shift) != 0 || Array.IndexOf(args, "--choose") >= 0;
        string resumePath = resumed ? Environment.GetEnvironmentVariable("BLOODSHOT_RESUME_PATH") : null;
        Environment.SetEnvironmentVariable("BLOODSHOT_RESUME_PATH", null);
        Root = resumePath ?? Registry.GetValue(Settings, "InstallPath", null) as string;
        if (resumePath == null && (change || !Directory.Exists(Root))) {
            if (!ChooseDestination()) return 0;
        }
        using (var form = new Form { Text = "Bloodshot Remaster", ClientSize = new Size(520,215),
            FormBorderStyle = FormBorderStyle.FixedSingle, MaximizeBox = false,
            StartPosition = FormStartPosition.CenterScreen, BackColor = Color.FromArgb(17,15,28),
            Icon = Icon.ExtractAssociatedIcon(Self), Font = new Font("Segoe UI", 10) }) {
            var title = new Label { Text = "BLOODSHOT", ForeColor = Color.White,
                Font = new Font("Impact", 28), Bounds = new Rectangle(24,16,260,55) };
            var sub = new Label { Text = "R E M A S T E R", ForeColor = Color.Coral,
                Font = new Font("Segoe UI", 10, FontStyle.Bold), TextAlign = ContentAlignment.MiddleRight,
                Bounds = new Rectangle(293,22,201,40) };
            var status = new Label { Text = "Checking for updates...", ForeColor = Color.White,
                Bounds = new Rectangle(27,86,468,26) };
            var track = new Panel { BackColor = Color.FromArgb(59,50,82), Bounds = new Rectangle(30,124,460,8) };
            var bar = new Panel { BackColor = Color.Coral, Dock = DockStyle.Left, Width = 8 };
            track.Controls.Add(bar);
            var path = new Label { Text = Root, AutoEllipsis = true, ForeColor = Color.Lavender,
                Bounds = new Rectangle(27,154,465,46) };
            form.Controls.AddRange(new Control[]{title,sub,status,track,path});
            bool busy = true;
            form.FormClosing += delegate(object sender, FormClosingEventArgs e) {
                if (busy) { Cancel.Cancel(); status.Text = "Cancelling..."; e.Cancel = true; }
            };
            form.Shown += async delegate {
                progress = (text, percent) => form.BeginInvoke(new Action(delegate {
                    status.Text = text; bar.Width = track.Width * percent / 100;
                }));
                try { await Task.Run(() => Run(false, resumed)); }
                catch (OperationCanceledException) {}
                catch (Exception ex) {
                    if (!Cancel.IsCancellationRequested) MessageBox.Show(form, ex.Message + "\n\nReopen the launcher to retry. Hold Shift while opening it to choose another folder.\n\n" + Root,
                        "Bloodshot couldn't start", MessageBoxButtons.OK, MessageBoxIcon.Error);
                    Environment.ExitCode = 1;
                }
                finally { busy = false; form.Close(); }
            };
            Application.Run(form);
        }
        return Environment.ExitCode;
    }

    static string Destination(string path) {
        path = Environment.ExpandEnvironmentVariables(path.Trim().Trim('"'));
        if (!Regex.IsMatch(path, @"^[A-Za-z]:[\\/]"))
            throw new IOException("Enter a full folder path on a local drive.");
        string full = Path.GetFullPath(path);
        if (full == Path.GetPathRoot(full)) throw new IOException("Choose a game folder inside the drive.");
        return full.TrimEnd('\\');
    }

    static bool ChooseDestination() {
        using (var form = new Form { Text = "Bloodshot Remaster", ClientSize = new Size(560,265),
            FormBorderStyle = FormBorderStyle.FixedDialog, MaximizeBox = false,
            StartPosition = FormStartPosition.CenterScreen, BackColor = Color.FromArgb(17,15,28),
            ForeColor = Color.White, Font = new Font("Segoe UI", 10), Icon = Icon.ExtractAssociatedIcon(Self) }) {
            var title = new Label { Text = "INSTALL BLOODSHOT", Font = new Font("Impact", 23),
                Bounds = new Rectangle(24,18,500,48) };
            var label = new Label { Text = "Game folder", Bounds = new Rectangle(27,78,500,24) };
            var field = new TextBox { Bounds = new Rectangle(30,104,385,30),
                Text = Root ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                                           "Programs", "Bloodshot") };
            var browse = new Button { Text = "Browse...", Bounds = new Rectangle(425,101,106,32),
                FlatStyle = FlatStyle.Flat };
            var hint = new Label { Text = "Keep this launcher on your desktop. Hold Shift when opening it to change folders.",
                ForeColor = Color.Lavender, Bounds = new Rectangle(27,144,504,48) };
            var install = new Button { Text = "Install and open", Bounds = new Rectangle(330,200,201,42),
                FlatStyle = FlatStyle.Flat, BackColor = Color.Coral, ForeColor = Color.Black,
                Font = new Font("Segoe UI", 10, FontStyle.Bold) };
            Action refresh = () => {
                try { install.Text = File.Exists(Path.Combine(Destination(field.Text), "Bloodshot.exe"))
                    ? "Use existing game" : "Install and open"; }
                catch (Exception) { install.Text = "Install and open"; }
            };
            field.TextChanged += delegate { refresh(); };
            refresh();
            browse.Click += delegate {
                using (var picker = new FolderBrowserDialog {
                    Description = "Select a parent folder for Bloodshot, or select an existing Bloodshot game folder.",
                    SelectedPath = field.Text }) {
                    if (picker.ShowDialog(form) != DialogResult.OK) return;
                    string dir = picker.SelectedPath;
                    field.Text = File.Exists(Path.Combine(dir, "Bloodshot.exe")) ||
                        String.Equals(Path.GetFileName(dir), "Bloodshot", StringComparison.OrdinalIgnoreCase)
                        ? dir : Path.Combine(dir, "Bloodshot");
                }
            };
            install.Click += delegate {
                try {
                    string dir = Destination(field.Text);
                    if (Directory.Exists(dir) && !File.Exists(Path.Combine(dir, "Bloodshot.exe")) &&
                        Directory.GetFileSystemEntries(dir).Length != 0)
                        throw new IOException("Choose an empty folder or the folder containing your existing Bloodshot.exe.");
                    Root = dir;
                    form.DialogResult = DialogResult.OK;
                } catch (Exception e) { MessageBox.Show(form, e.Message, "Choose a game folder"); }
            };
            form.AcceptButton = install;
            form.Controls.AddRange(new Control[]{title,label,field,browse,hint,install});
            return form.ShowDialog() == DialogResult.OK;
        }
    }

    static void Run(bool silent, bool resumed) {
        if (!Environment.Is64BitOperatingSystem) throw new PlatformNotSupportedException("64-bit Windows required.");
        if (resumed) {
            string token = Environment.GetEnvironmentVariable("BLOODSHOT_PREVIOUS");
            Environment.SetEnvironmentVariable("BLOODSHOT_PREVIOUS", null);
            if (Regex.IsMatch(token ?? "", @"\A[a-f0-9]{32}\z")) {
                string old = Self + "." + token + ".partial.old";
                for (int i = 0; i < 30 && File.Exists(old); i++) {
                    TryDelete(old);
                    if (File.Exists(old)) Thread.Sleep(100);
                }
            }
        }
        if (!resumed && UpdateLauncher(silent)) return;
        Cancel.Token.ThrowIfCancellationRequested();
        bool fresh = !Directory.Exists(Root) || Directory.GetFileSystemEntries(Root).Length == 0;
        if (fresh) Install(0);
        if ((File.GetAttributes(Root) & FileAttributes.ReparsePoint) != 0)
            throw new IOException("The Bloodshot folder cannot be a link.");
        if (!fresh) UpdateGame();
        foreach (var name in Required)
            if (!File.Exists(CheckedPath(name))) throw new IOException("Missing game file: " + name);
        if (!silent && !Cancel.IsCancellationRequested) {
            Registry.SetValue(Settings, "InstallPath", Root);
            Process.Start(new ProcessStartInfo(Game) { WorkingDirectory = Root, UseShellExecute = false });
        }
    }

    static bool UpdateLauncher(bool silent) {
        string token = Guid.NewGuid().ToString("N");
        string pending = Self + "." + token + ".partial";
        string previous = pending + ".old";
        try {
            var info = Metadata(Channel, 8 * MB);
            if (info.revision <= Assembly.GetExecutingAssembly().GetName().Version.Major) return false;
            progress("Updating the launcher...", 5);
            Download(Releases + "download/v" + info.build + "/BloodshotLauncher.exe", pending, info, false);
            if (AssemblyName.GetAssemblyName(pending).Version.Major != info.revision)
                throw new InvalidDataException("Launcher version mismatch.");
            Cancel.Token.ThrowIfCancellationRequested();
            File.Move(Self, previous);
        }
        catch (Exception) {
            TryDelete(pending);
            Cancel.Token.ThrowIfCancellationRequested();
            return false; // Offline or unavailable launcher channel. Keep the existing installation playable.
        }
        try {
            File.Move(pending, Self);
            var start = new ProcessStartInfo(Self, silent ? "--install-only \"" + Root + "\" --resumed" : "--resumed")
                { UseShellExecute = false, WorkingDirectory = Home };
            start.EnvironmentVariables["BLOODSHOT_RESUME_PATH"] = Root;
            start.EnvironmentVariables["BLOODSHOT_PREVIOUS"] = token;
            // Exit immediately so the replacement can remove the locked old executable.
            Process.Start(start).Dispose();
        } catch {
            if (File.Exists(Self)) File.Move(Self, pending);
            File.Move(previous, Self);
            TryDelete(pending);
            throw;
        }
        TryDelete(previous);
        return true;
    }

    static void TryDelete(string path) {
        try { File.Delete(path); } catch (IOException) {} catch (UnauthorizedAccessException) {}
    }

    static string CheckedPath(string name) {
        string current = Root;
        foreach (var part in name.Split('/')) {
            if (part.Length == 0 || part.EndsWith(".") || part.EndsWith(" ") ||
                part.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)
                throw new IOException("Invalid game path.");
            current = Path.Combine(current, part);
            try {
                if ((File.GetAttributes(current) & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("Game files cannot be links.");
            } catch (FileNotFoundException) {} catch (DirectoryNotFoundException) {}
        }
        return current;
    }

    static void UpdateGame() {
        string work = CheckedPath(".bloodshot-update");
        Directory.CreateDirectory(work);
        using (File.Open(CheckedPath(".bloodshot-update/lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None)) {
            // The older in-game updater owns this journal and will recover it on launch.
            if (File.Exists(Path.Combine(work, "transaction.json"))) return;
            Recover();
            int current = Parse(File.ReadAllText(CheckedPath("data/build.json"))).build;
            foreach (var name in Required)
                if (!File.Exists(CheckedPath(name))) throw new IOException("Missing game file: " + name);
            try { Install(current); }
            catch (WebException) { Cancel.Token.ThrowIfCancellationRequested(); } // Allow offline play.
        }
    }

    // Keep verified originals until all replacements are complete. Only game files in the
    // release manifest may be overwritten. Saves, settings and unrelated files stay in place.
    const string Journal = ".bloodshot-update/desktop.json";
    static void Recover() {
        string journal = CheckedPath(Journal);
        if (!File.Exists(journal)) return;
        var rollback = Parse(File.ReadAllText(journal));
        foreach (var item in rollback.files) {
            if (!Allowed(item.path)) throw new IOException("Invalid recovery path.");
            string original = CheckedPath(".bloodshot-update/desktop-backup/" + item.path);
            string dest = CheckedPath(item.path);
            if (item.sha256 == null) { if (File.Exists(dest)) File.Delete(dest); }
            else {
                if (File.Exists(dest) && Hash(dest) == item.sha256) continue;
                if (Hash(original) != item.sha256) throw new IOException("Damaged backup: " + item.path);
                File.Copy(original, dest, true);
            }
        }
        File.Delete(journal);
        ClearBackup(rollback.files);
    }

    static void ClearBackup(Entry[] files) {
        foreach (var item in files)
            if (item.sha256 != null) TryDelete(CheckedPath(".bloodshot-update/desktop-backup/" + item.path));
    }

    static void ApplyUpdate(string stage) {
        var manifest = Parse(File.ReadAllText(Path.Combine(stage, "package.json")));
        var files = new List<Entry>(manifest.files);
        files.Add(new Entry { path = "package.json", sha256 = Hash(Path.Combine(stage, "package.json")) });
        var changes = new List<Entry>();
        foreach (var item in files) {
            string dest = CheckedPath(item.path);
            string oldHash = File.Exists(dest) ? Hash(dest) : null;
            if (oldHash == item.sha256) continue;
            if (oldHash != null) {
                string backup = CheckedPath(".bloodshot-update/desktop-backup/" + item.path);
                Directory.CreateDirectory(Path.GetDirectoryName(backup));
                File.Copy(dest, backup, true);
                if (Hash(backup) != oldHash) throw new IOException("Could not verify backup.");
            }
            changes.Add(new Entry { path = item.path, sha256 = oldHash });
        }
        string journal = CheckedPath(Journal);
        var rollback = new Release { schema = 1, build = manifest.build, files = changes.ToArray() };
        string tmp = Path.Combine(stage, "rollback.json");
        File.WriteAllText(tmp, new JavaScriptSerializer().Serialize(rollback));
        File.Move(tmp, journal);
        try {
            foreach (var item in changes) {
                string dest = CheckedPath(item.path);
                Directory.CreateDirectory(Path.GetDirectoryName(dest));
                string source = Path.Combine(stage, item.path);
                if (item.sha256 == null) File.Move(source, dest);
                else File.Replace(source, dest, null);
            }
            File.Delete(journal);
        } catch { Recover(); throw; }
        ClearBackup(rollback.files);
    }

    static bool Allowed(string name) {
        return name == "package.json" || name == "Read me.txt" || name == "Bloodshot.exe" ||
            name.StartsWith("data/", StringComparison.Ordinal);
    }

    static void Install(int current) {
        progress("Looking up the latest game release...", 3);
        var info = Metadata(Releases + "latest/download/update.json", 256 * MB);
        if (current >= info.build) return;
        string work = Path.Combine(current == 0 ? Path.GetDirectoryName(Root) : Root, ".bloodshot-" + Guid.NewGuid().ToString("N"));
        string zip = Path.Combine(work, "game.zip");
        string stage = Path.Combine(work, "game");
        Directory.CreateDirectory(stage);
        try {
            Download(Releases + "download/v" + info.build + "/Bloodshot-v" + info.build + "-Windows.zip", zip, info, true);
            progress("Checking game files...", 87);
            Extract(zip, stage, info.build);
            Cancel.Token.ThrowIfCancellationRequested();
            progress("Installing build " + info.build + "...", 98);
            if (current != 0) { ApplyUpdate(stage); return; }
            if (Directory.Exists(Root)) {
                if ((File.GetAttributes(Root) & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("Choose a game folder that is not a link.");
                Directory.Delete(Root, false); // Only succeeds for an empty destination.
            }
            Directory.Move(stage, Root);
        } finally {
            try { Directory.Delete(work, true); } catch (IOException) {} catch (UnauthorizedAccessException) {}
        }
    }

    static Release Parse(string json) {
        var info = new JavaScriptSerializer { MaxJsonLength = MB, RecursionLimit = 12 }.Deserialize<Release>(json);
        if (info == null || info.schema != 1 || info.build < 1 || info.build > 1000000)
            throw new InvalidDataException("Invalid release metadata.");
        return info;
    }

    static Release Metadata(string url, int maxSize) {
        using (var data = new MemoryStream()) {
            Fetch(url, data, 65536, false);
            data.Position = 0;
            var info = Parse(new StreamReader(data).ReadToEnd());
            if (info.size < 1000 || info.size > maxSize || !Regex.IsMatch(info.sha256 ?? "", @"\A[a-f0-9]{64}\z"))
                throw new InvalidDataException("Invalid release size or checksum.");
            return info;
        }
    }

    static void Fetch(string url, Stream dest, int limit, bool show) {
        var req = (HttpWebRequest)WebRequest.Create(url);
        req.UserAgent = "BloodshotLauncher/1";
        req.Timeout = req.ReadWriteTimeout = limit == 65536 ? 6000 : 30000;
        req.CachePolicy = new System.Net.Cache.RequestCachePolicy(System.Net.Cache.RequestCacheLevel.NoCacheNoStore);
        using (Cancel.Token.Register(req.Abort))
        using (var res = (HttpWebResponse)req.GetResponse())
        using (var stream = res.GetResponseStream()) {
            if (res.ResponseUri.Scheme != "https" || res.StatusCode != HttpStatusCode.OK || res.ContentLength > limit)
                throw new InvalidDataException("Unexpected response from GitHub.");
            Copy(stream, dest, limit, show);
        }
    }

    static void Copy(Stream source, Stream dest, long limit, bool show) {
        byte[] buffer = new byte[65536];
        int n, last = -1;
        long total = 0;
        while ((n = source.Read(buffer, 0, buffer.Length)) > 0) {
            Cancel.Token.ThrowIfCancellationRequested();
            total += n;
            if (total > limit) throw new InvalidDataException("File exceeds its expected size.");
            dest.Write(buffer, 0, n);
            int pct = (int)(total * 100 / Math.Max(1, limit));
            if (show && pct != last) {
                progress(String.Format("Downloading game   {0:F1} / {1:F1} MB", total/(double)MB, limit/(double)MB), 5 + pct * 80 / 100);
                last = pct;
            }
        }
    }

    static string Hash(string path) {
        using (var file = File.OpenRead(path))
        using (var sha = SHA256.Create())
            return BitConverter.ToString(sha.ComputeHash(file)).Replace("-", "").ToLowerInvariant();
    }

    static void Download(string url, string path, Release info, bool show) {
        using (var file = File.Open(path, FileMode.CreateNew, FileAccess.Write, FileShare.None)) {
            Fetch(url, file, info.size, show);
            if (file.Length != info.size) throw new InvalidDataException("Incomplete download.");
        }
        if (Hash(path) != info.sha256) throw new InvalidDataException("Download checksum mismatch.");
    }

    internal static void Extract(string archive, string stage, int build) {
        var files = new Dictionary<string,string>(StringComparer.OrdinalIgnoreCase);
        using (var zip = ZipFile.OpenRead(archive)) {
            if (zip.Entries.Count > 2100) throw new InvalidDataException("Too many files.");
            long remaining = 1024L * MB;
            foreach (var entry in zip.Entries) {
                if (!entry.FullName.StartsWith("Bloodshot/", StringComparison.Ordinal))
                    throw new InvalidDataException("Unexpected archive root.");
                string name = entry.FullName.Substring("Bloodshot/".Length);
                if (name.Length == 0 || name.EndsWith("/")) continue;
                if (!Allowed(name))
                    throw new InvalidDataException("Unexpected file in package.");
                foreach (string part in name.Split('/')) {
                    if (part.Length == 0 || part.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 ||
                        part.EndsWith(".") || part.EndsWith(" ") ||
                        Regex.IsMatch(part, @"^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$)", RegexOptions.IgnoreCase))
                        throw new InvalidDataException("Unsafe filename.");
                }
                if (entry.Length > 256 * MB || (remaining -= entry.Length) < 0 || files.ContainsKey(name))
                    throw new InvalidDataException("Oversized or duplicate file.");
                string path = Path.GetFullPath(Path.Combine(stage, name));
                if (!path.StartsWith(stage + "\\", StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException("Invalid path.");
                Directory.CreateDirectory(Path.GetDirectoryName(path));
                using (var source = entry.Open())
                using (var dest = File.Open(path, FileMode.CreateNew, FileAccess.Write, FileShare.None)) {
                    Copy(source, dest, entry.Length, false);
                    if (dest.Length != entry.Length) throw new InvalidDataException("Truncated file.");
                }
                files.Add(name, path);
            }
        }
        foreach (string name in Required)
            if (!files.ContainsKey(name)) throw new InvalidDataException("Missing " + name);
        var manifest = Parse(File.ReadAllText(files["package.json"]));
        if (manifest.build != build || Parse(File.ReadAllText(files["data/build.json"])).build != build)
            throw new InvalidDataException("Incorrect game build.");
        files.Remove("package.json");
        foreach (var item in manifest.files) {
            string path;
            if (!files.TryGetValue(item.path, out path) || Hash(path) != item.sha256)
                throw new InvalidDataException("File verification failed for " + item.path);
            files.Remove(item.path);
        }
        if (files.Count != 0) throw new InvalidDataException("Unlisted game files.");
    }
}
