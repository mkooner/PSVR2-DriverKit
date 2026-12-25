// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//
// Stand-ins for test-app-scripts.ps1: one program that plays Steam, SteamVR's programs, monado-service, an OpenXR app and
// the recording tools, by the name of its file. Its folder is somewhere under the test's root (the folder with
// devices.txt); <root>\behave.txt has words that make it misbehave. It touches nothing outside that root.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Pipes;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows.Forms;

static class StandIn {
    static string me = Process.GetCurrentProcess().MainModule.FileName, root;
    static volatile bool stop;
    [DllImport("msvcrt.dll")] static extern int _kbhit();
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool SetKernelObjectSecurity(IntPtr h, int what, byte[] sd);
    // Nobody may end this process: Windows says "access denied", as for a program that hangs in a driver.
    static void NoKill() {
        var d = new RawSecurityDescriptor("D:(D;;0x0001;;;WD)(A;;0x1fffff;;;WD)"); var b = new byte[d.BinaryLength]; d.GetBinaryForm(b, 0);
        if (!SetKernelObjectSecurity(new IntPtr(-1), 4, b)) throw new System.ComponentModel.Win32Exception();
    }

    static bool Does(string word) { string f = root + "\\behave.txt"; return File.Exists(f) && File.ReadAllText(f).Contains(word); }
    static string Sibling(string name) { return Path.Combine(Path.GetDirectoryName(me), name + ".exe"); }
    static bool Runs(string exe) { return Process.GetProcessesByName(Path.GetFileNameWithoutExtension(exe)).Any(p => { try { return p.MainModule.FileName.Equals(exe, StringComparison.OrdinalIgnoreCase); } catch { return false; } }); }
    static void Go(string exe, string args) { Process.Start(new ProcessStartInfo(exe, args) { UseShellExecute = false }); }
    static void Env(string name) {
        var l = new List<string>(); foreach (System.Collections.DictionaryEntry e in Environment.GetEnvironmentVariables()) l.Add(e.Key + "=" + e.Value);
        l.Sort(StringComparer.Ordinal); File.WriteAllLines(root + "\\" + name + "-env.txt", l);
    }
    static void StartSteamVR(string win64) {
        File.Delete(root + "\\quit");
        foreach (string n in new[] { "vrserver", "vrmonitor", "vrcompositor" }) if (!(n == "vrmonitor" && Does("no-monitor"))) Go(win64 + "\\" + n + ".exe", "");
    }

    class Monitor : Form {
        public Monitor() { Text = "SteamVR"; ShowInTaskbar = false; StartPosition = FormStartPosition.Manual; Location = new Point(-31000, -31000); Size = new Size(50, 50); FormBorderStyle = FormBorderStyle.FixedToolWindow; }
        protected override bool ShowWithoutActivation { get { return true; } }
        protected override void OnFormClosing(FormClosingEventArgs e) { if (Does("ignore-close")) e.Cancel = true; else File.WriteAllText(root + "\\quit", ""); base.OnFormClosing(e); }
    }

    static int Server() {
        string steam = root + "\\Steam", log = steam + "\\logs\\vrserver.txt", settings = steam + "\\config\\steamvr.vrsettings";
        var js = new JavaScriptSerializer(); Env("vrserver"); if (Does("unkillable")) NoKill();
        string paths = Environment.GetEnvironmentVariable("LOCALAPPDATA") + "\\openvr\\openvrpaths.vrpath";
        File.Copy(paths, root + "\\session.vrpath", true); File.Copy(settings, root + "\\session.vrsettings", true);
        var set = (Dictionary<string, object>)js.DeserializeObject(File.ReadAllText(settings));
        var said = new List<string>(); said.Add("T [Info] - vrserver 2.19.6 startup with PID=" + Process.GetCurrentProcess().Id + ", config=X");
        foreach (string d in (object[])((Dictionary<string, object>)js.DeserializeObject(File.ReadAllText(paths)))["external_drivers"]) {
            string m = d + "\\driver.vrdrivermanifest"; if (!File.Exists(m)) continue;
            string n = (string)((Dictionary<string, object>)js.DeserializeObject(File.ReadAllText(m)))["name"]; object s;
            bool off = set.TryGetValue("driver_" + n, out s) && ((Dictionary<string, object>)s).ContainsKey("enable") && !(bool)((Dictionary<string, object>)s)["enable"];
            said.Add(off ? "T [Info] - Not loading driver " + n + " because it is disabled in settings" : "T [Info] - Loaded server driver " + n + " (IServerTrackedDeviceProvider_004) from " + d);
        }
        if (Does("load-sony")) said.Add("T [Info] - Loaded server driver playstation_vr2 (IServerTrackedDeviceProvider_004) from X");
        if (Does("not-ours")) said.RemoveAll(l => l.Contains("driver monado_psvr2 "));
        if (Does("says-nothing")) said.RemoveRange(1, said.Count - 1); // only that it started
        File.WriteAllLines(log, said);
        // The driver's own log: the folder from its environment, else from DriverKit's kept settings.
        string dir = Environment.GetEnvironmentVariable("PSVR2_DRIVER_LOG_DIR"), kept = Environment.GetEnvironmentVariable("LOCALAPPDATA") + "\\PSVR2-DriverKit\\driver-settings.env";
        if (string.IsNullOrEmpty(dir) && File.Exists(kept)) dir = File.ReadAllLines(kept).Where(l => l.StartsWith("PSVR2_DRIVER_LOG_DIR=")).Select(l => l.Substring(21)).LastOrDefault();
        if (!string.IsNullOrEmpty(dir)) File.WriteAllText(dir + "\\driver-" + DateTime.Now.ToString("yyyyMMdd-HHmmss") + ".log", " INFO [log] ovrn: driver build v0-standin\n INFO [psvr2] PS VR2 HMD opened\n");
        File.WriteAllText(steam + "\\logs\\vrclient_game.txt", "a game's log");
        var t = Stopwatch.StartNew(); int life = Does("crash") ? 4 : 900; // longer than any wait in the tests: it only ends when it is stopped
        while (!File.Exists(root + "\\quit") && t.Elapsed.TotalSeconds < life) { Thread.Sleep(100); if (Does("anchored")) try { File.AppendAllText(log, "T [Info] - Room: universe 5022 (the saved room)\n"); } catch (IOException) { } }
        Thread.Sleep(500);
        // SteamVR writes its settings when it ends: numbers as floats, its own additions, what is at its default left out.
        set["LastKnown"] = new Dictionary<string, object> { { "HMDModel", "stand-in" } };
        foreach (var s in set.Values.OfType<Dictionary<string, object>>()) foreach (string k in s.Keys.ToArray()) if (s[k] is decimal) s[k] = (double)(float)(decimal)s[k];
        if (set.ContainsKey("steamvr")) { var sv = (Dictionary<string, object>)set["steamvr"]; if (sv.ContainsKey("supersampleScale") && Convert.ToDouble(sv["supersampleScale"]) == 1) sv.Remove("supersampleScale"); if (Does("user-changes")) sv["preferredRefreshRate"] = 72; }
        if (Does("crash")) foreach (string k in set.Keys.Where(k => k.StartsWith("driver_")).ToArray()) ((Dictionary<string, object>)set[k])["blocked_by_safe_mode"] = true;
        File.WriteAllText(settings, js.Serialize(set));
        File.WriteAllText(root + "\\quit", "");
        return 0;
    }

    static int Service() {
        Env("service");
        Console.WriteLine("[PSVR2] stand-in service"); Console.Out.Flush();
        if (Does("service-dies")) { Console.Error.WriteLine("no Vulkan"); return 3; }
        using (new NamedPipeServerStream("monado_comp_ipc-test-" + Path.GetFileName(root))) {
            var t = Stopwatch.StartNew();
            while (t.Elapsed.TotalSeconds < 60) { if (_kbhit() != 0 && !Does("service-stuck")) { Console.WriteLine("console input! exiting..."); return 0; } Thread.Sleep(20); }
        }
        return 9;
    }

    [STAThread] static int Main(string[] a) {
        for (root = Path.GetDirectoryName(me); !File.Exists(root + "\\devices.txt"); root = Path.GetDirectoryName(root)) { }
        string name = Path.GetFileNameWithoutExtension(me).ToLowerInvariant();
        string server = root + "\\Steam\\steamapps\\common\\SteamVR\\bin\\win64\\vrserver.exe";
        Console.CancelKeyPress += (o, e) => { e.Cancel = true; stop = true; };
        // Another program that happens to have the name of one of SteamVR's: not in SteamVR's folder.
        if ((name == "restarthelper" || name == "vrstartup") && !File.Exists(Sibling("vrserver"))) { for (int i = 0; i < 9000 && !File.Exists(root + "\\stop-steam"); i++) Thread.Sleep(100); return 0; }
        switch (name) {
            case "steam":
                File.AppendAllText(root + "\\steam-calls.txt", string.Join(" ", a) + "\n"); Env("steam");
                if (a.Contains("steam://rungameid/250820") && !Does("never-starts")) { if (Does("slow-start")) Thread.Sleep(9000); StartSteamVR(Path.GetDirectoryName(server)); }
                if (a.Contains("later")) { Thread.Sleep(5000); StartSteamVR(Path.GetDirectoryName(server)); } // from restarthelper, "restart-by-steam"
                if (a.Contains("stay")) for (int i = 0; i < 600 && !File.Exists(root + "\\stop-steam"); i++) Thread.Sleep(100);
                return 0;
            // SteamVR's Restart: longer than the scripts wait for one that was closed. Then it starts vrstartup itself (the real one
            // starts a program directly, by its imports), or has Steam do it: 5 s in which nothing of SteamVR runs.
            case "restarthelper":
                while (Runs(server)) Thread.Sleep(100);
                Thread.Sleep(14000); Go(Does("restart-by-steam") ? root + "\\Steam\\steam.exe" : Sibling("vrstartup"), "later"); return 0;
            case "vrstartup":
                if (Does("startup-hangs")) { for (int i = 0; i < 9000 && !File.Exists(root + "\\quit"); i++) Thread.Sleep(100); return 0; }
                if (a.Contains("later")) Thread.Sleep(8000);
                File.AppendAllText(root + "\\steam-calls.txt", "vrstartup\n"); StartSteamVR(Path.GetDirectoryName(me)); return 0;
            case "vrserver": return Server();
            case "vrcompositor": case "psvr2-hand-view":
                if (name != "vrcompositor") Console.WriteLine("hands: " + string.Join(" ", a));
                for (int i = 0; i < 20 && !Runs(server); i++) Thread.Sleep(100);
                while ((Runs(server) || (name != "vrcompositor" && Does("hands-stay"))) && !stop) Thread.Sleep(200);
                if (stop) Console.WriteLine("ended on Ctrl+C");
                return 0;
            case "vrmonitor":
                var f = new Monitor(); var timer = new System.Windows.Forms.Timer { Interval = 300 }; int seen = 0;
                timer.Tick += (o, e) => {
                    // "fast-close": when restarthelper comes, nothing else of the old SteamVR is there any more.
                    if (File.Exists(root + "\\restart") && Does("fast-close")) { File.Delete(root + "\\restart"); File.WriteAllText(root + "\\quit", ""); while (Runs(server)) Thread.Sleep(50); Thread.Sleep(2500); Go(Sibling("restarthelper"), ""); Environment.Exit(0); }
                    if (File.Exists(root + "\\restart")) try { File.Delete(root + "\\restart"); Go(Sibling("restarthelper"), ""); File.WriteAllText(root + "\\quit", ""); } catch (IOException) { }
                    bool up = Runs(server); if (up) seen++; else if (seen > 0) Environment.Exit(0); }; timer.Start();
                Application.Run(f);
                while (Runs(server)) Thread.Sleep(100);
                return 0;
            case "monado-service": return Service();
            case "vrframetiming": case "vrposelog": case "vrposeprobe": case "vrhandlog":
                for (int i = 1; i < a.Length; i++) File.WriteAllText(a[i], "header\n");
                for (int i = 0; i < 600 && !stop; i++) Thread.Sleep(100);
                Console.Error.WriteLine(stop ? "summary after Ctrl+C" : "never stopped"); return 0;
            case "vrlaunch": File.WriteAllText(root + "\\vrlaunch.txt", string.Join(" ", a)); Console.WriteLine("launched"); return 0;
            default: // an OpenXR app
                Console.WriteLine("app: " + string.Join("|", a) + " runtime " + Environment.GetEnvironmentVariable("XR_RUNTIME_JSON"));
                if (a.Contains("wait")) { for (int i = 0; i < 300 && !stop; i++) Thread.Sleep(100); return 5; }
                if (a.Contains("busy")) { // for 3 s from when cpusample.ps1 looks (it takes some seconds to start)
                    var t = Stopwatch.StartNew(); string logs = root + "\\DriverKit install\\kit\\logs";
                    while (t.Elapsed.TotalSeconds < 60 && Directory.GetFiles(logs, "monado-cpu-*.csv").Length == 0) Thread.Sleep(50);
                    Console.WriteLine("app: sampled after " + t.Elapsed.TotalSeconds.ToString("0.0", System.Globalization.CultureInfo.InvariantCulture) + " s"); t.Restart();
                    while (t.Elapsed.TotalSeconds < 3) { }
                }
                return 7;
        }
    }
}
