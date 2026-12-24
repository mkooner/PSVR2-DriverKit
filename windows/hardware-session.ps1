<#
The PS VR2 hardware session on Windows, one stage per step (runbook D1-D4, plan I Phases 4-7).
What to do at each step, and what is written to the devices: hardware-session.md.

  powershell -NoProfile -ExecutionPolicy Bypass -File hardware-session.ps1 -Stage check
  powershell -NoProfile -ExecutionPolicy Bypass -File hardware-session.ps1 -Stage controllers    (short check, no headset)
  powershell -NoProfile -ExecutionPolicy Bypass -File hardware-session.ps1 -Stage headset        (d1, d3a, d4, d2, d3b in a row)

  -Stage d1|d2|d3a|d3b|d3|d4    one step on its own (d3 = d3a then d3b)
  -DryRun                       no real device: Monado's simulated headset; refuses to run if a real one is connected
  -Analyze <stage folder>       judge a finished stage again from its files; starts nothing
  -StopService                  end a monado-service of this build that was left running, the clean way

Status words: PASS, FAIL, LOOK (the plan gives no number, or a person has to judge), SHORT (ran for less than the plan
asks), NOT-RUN, DRY (needs a real device), INFO (measured, not a pass criterion).

What it touches: the results folder. The service gets its own LOCALAPPDATA in there (the hand models are copied in), so
the real profile stays as it is. Registry and saved environment are not changed.
The service is always asked to exit with a key press in its own hidden console, also after an error or Ctrl+C: only then
does the driver switch the headset's cameras off and let go of it. A forced stop is the last resort, and is said.

Exit code: 0 = no FAIL, 1 = at least one FAIL, 2 = could not run or stopped early, 130 = Ctrl+C.
#>
[CmdletBinding(DefaultParameterSetName = 'Run')]
param(
    [Parameter(Mandatory = $true, ParameterSetName = 'Run')]
    [ValidateSet('check', 'controllers', 'headset', 'd1', 'd2', 'd3', 'd3a', 'd3b', 'd4')] [string] $Stage,
    [Parameter(ParameterSetName = 'Run')] [Parameter(ParameterSetName = 'Stop')] [string] $BinDir = '',
    [Parameter(ParameterSetName = 'Run')] [string] $ClientExe = '',
    [Parameter(ParameterSetName = 'Run')] [string] $ResultsDir = '',
    # The plan's 30 minutes without a watchdog reset. Less gives SHORT.
    [Parameter(ParameterSetName = 'Run')] [double] $LongMinutes = 30,
    [Parameter(ParameterSetName = 'Run')] [switch] $DryRun,
    # Multiplies the shorter waiting times; for dry runs.
    [Parameter(ParameterSetName = 'Run')] [double] $TimeScale = 1,
    # Another hidapi.dll for the controller check; for dry runs with a stand-in.
    [Parameter(ParameterSetName = 'Run')] [string] $HidApi = '',
    # No spoken instructions.
    [Parameter(ParameterSetName = 'Run')] [switch] $Quiet,
    [Parameter(Mandatory = $true, ParameterSetName = 'Analyze')] [string] $Analyze,
    [Parameter(Mandatory = $true, ParameterSetName = 'Stop')] [switch] $StopService,
    # Internal: press one key in the console of that process.
    [Parameter(Mandatory = $true, ParameterSetName = 'Key')] [int] $SendKeyToPid
)
$ErrorActionPreference = 'Stop'
$planMinutes = 30
$longLimit = 1.5 # the long run goes on past pauses, but ends after this many times its length
$headsetId = 'VID_054C&PID_0CDE'
$interfaces = '03', '05', '06', '07', '08', '09', '0A' # what the driver claims (psvr2.c interface_list)
$sensePid = @{ left = '0E45'; right = '0E46' }
$ortVersion = '1.32'
$inv = [Globalization.CultureInfo]::InvariantCulture

Add-Type -ReferencedAssemblies 'System.Drawing' -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public class HwProc {
    public Process P; public string Log; public static Stopwatch Clock = Stopwatch.StartNew();
    StreamWriter w; object gate = new object(); int open = 2;
    public static double Now { get { return Clock.Elapsed.TotalSeconds; } }
    // The clock of the driver's recordings (os_monotonic_get_ns: the performance counter, in ns).
    public static long DriverNs { get { return (long)(Stopwatch.GetTimestamp() * (1e9 / Stopwatch.Frequency)); } }
    // stdout and stderr go to one log file as they arrive, each line with this script's clock in front.
    public static HwProc Start(string exe, string args, string dir, string log, IDictionary<string, string> env, bool input) {
        var s = new HwProc(); s.Log = log;
        s.w = new StreamWriter(new FileStream(log, FileMode.Create, FileAccess.Write, FileShare.ReadWrite), new UTF8Encoding(false));
        s.w.AutoFlush = true;
        var i = new ProcessStartInfo(exe, args);
        i.UseShellExecute = false; i.CreateNoWindow = true; i.WorkingDirectory = dir;
        i.RedirectStandardOutput = true; i.RedirectStandardError = true; i.RedirectStandardInput = input;
        i.StandardOutputEncoding = Encoding.UTF8; i.StandardErrorEncoding = Encoding.UTF8;
        foreach (var e in env) {
            if (string.IsNullOrEmpty(e.Value)) i.EnvironmentVariables.Remove(e.Key); else i.EnvironmentVariables[e.Key] = e.Value;
        }
        s.P = new Process(); s.P.StartInfo = i;
        DataReceivedEventHandler h = (o, a) => {
            lock (s.gate) {
                if (a.Data != null) s.w.WriteLine("[" + Now.ToString("F3", CultureInfo.InvariantCulture).PadLeft(9) + "] " + a.Data);
                else if (--s.open == 0) s.w.Dispose();
            }
        };
        s.P.OutputDataReceived += h; s.P.ErrorDataReceived += h;
        s.P.Start(); s.P.BeginOutputReadLine(); s.P.BeginErrorReadLine();
        return s;
    }
}

public class HwThread { public uint Tid; public string Name; public int Priority; public long UsedKB, ReservedKB; }

public static class HwNative {
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool FreeConsole();
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AttachConsole(uint pid);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateFileW(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
    [StructLayout(LayoutKind.Explicit, Size = 20)] struct INPUT_RECORD {
        [FieldOffset(0)] public ushort EventType; [FieldOffset(4)] public int KeyDown; [FieldOffset(8)] public ushort Repeat;
        [FieldOffset(10)] public ushort Vk; [FieldOffset(12)] public ushort Scan; [FieldOffset(14)] public ushort Char;
        [FieldOffset(16)] public uint Control;
    }
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool WriteConsoleInputW(IntPtr h, INPUT_RECORD[] r, uint n, out uint written);
    // Returns 0 or the Windows error code.
    public static int PressKey(uint pid) {
        FreeConsole();
        if (!AttachConsole(pid)) return Marshal.GetLastWin32Error();
        IntPtr h = CreateFileW("CONIN$", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (h == new IntPtr(-1)) return Marshal.GetLastWin32Error();
        var r = new INPUT_RECORD[2];
        for (int i = 0; i < 2; i++) {
            r[i].EventType = 1; r[i].KeyDown = 1 - i; r[i].Repeat = 1;
            r[i].Vk = 0x51; r[i].Scan = 0x10; r[i].Char = 'q';
        }
        uint n; return WriteConsoleInputW(h, r, 2, out n) && n == 2 ? 0 : Math.Max(1, Marshal.GetLastWin32Error());
    }

    // ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED: the PC doesn't go to sleep during a stage.
    [DllImport("kernel32.dll")] static extern uint SetThreadExecutionState(uint f);
    public static void KeepAwake(bool on) { SetThreadExecutionState(on ? 0x80000003u : 0x80000000u); }

    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_ID_List_SizeW(out int len, string filter, uint flags);
    [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_ID_ListW(string filter, char[] buf, int len, uint flags);
    // Device instance IDs of an enumerator ("HID", "USB") that are there right now. Opens nothing.
    public static string[] Present(string enumerator) {
        for (int i = 0; i < 5; i++) {
            int n; if (CM_Get_Device_ID_List_SizeW(out n, enumerator, 0x101) != 0 || n < 2) return new string[0];
            var b = new char[n];
            if (CM_Get_Device_ID_ListW(enumerator, b, n, 0x101) == 0)
                return new string(b).Split(new[] { '\0' }, StringSplitOptions.RemoveEmptyEntries);
        }
        return new string[0];
    }

    [StructLayout(LayoutKind.Sequential)] struct TBI { public int Exit; public IntPtr Teb, Pid, Tid, Affinity; public int Prio, Base; }
    [DllImport("ntdll.dll")] static extern int NtQueryInformationThread(IntPtr h, int c, ref TBI t, int len, IntPtr ret);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenThread(uint a, bool i, uint tid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint a, bool i, uint pid);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll")] static extern bool ReadProcessMemory(IntPtr p, IntPtr a, byte[] b, IntPtr n, out IntPtr got);
    [DllImport("kernel32.dll")] static extern int GetThreadDescription(IntPtr h, out IntPtr s);
    [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr p);
    [DllImport("ntdll.dll")] static extern int NtQueryInformationProcess(IntPtr h, int c, IntPtr[] t, int len, IntPtr ret);
    static IntPtr At(IntPtr p, long a) { IntPtr got; var b = new byte[8]; return ReadProcessMemory(p, new IntPtr(a), b, new IntPtr(8), out got) ? new IntPtr(BitConverter.ToInt64(b, 0)) : IntPtr.Zero; }
    // A setting as it is now inside a running process (the driver sets some itself), or null.
    public static string Setting(int pid, string name) {
        IntPtr p = OpenProcess(0x0410, false, (uint)pid); if (p == IntPtr.Zero) return null;
        try {
            var t = new IntPtr[6]; if (NtQueryInformationProcess(p, 0, t, 48, IntPtr.Zero) != 0) return null; // t[1]: the PEB
            long param = At(p, t[1].ToInt64() + 0x20).ToInt64(), env = At(p, param + 0x80).ToInt64(), size = At(p, param + 0x3F0).ToInt64();
            if (env == 0 || size <= 0 || size > 1 << 20) return null;
            IntPtr got; var b = new byte[size]; if (!ReadProcessMemory(p, new IntPtr(env), b, new IntPtr(size), out got)) return null;
            foreach (var l in Encoding.Unicode.GetString(b).Split('\0')) if (l.StartsWith(name + "=", StringComparison.OrdinalIgnoreCase)) return l.Substring(name.Length + 1);
            return null;
        } finally { CloseHandle(p); }
    }
    // How deep each thread's stack has been so far (Windows moves its guard page down as it's used), and its priority.
    public static HwThread[] Threads(int pid) {
        var list = new List<HwThread>();
        IntPtr p = OpenProcess(0x0410, false, (uint)pid); // query information, read memory
        if (p == IntPtr.Zero) return list.ToArray();
        try {
            foreach (ProcessThread t in Process.GetProcessById(pid).Threads) {
                IntPtr h = OpenThread(0x0040, false, (uint)t.Id); if (h == IntPtr.Zero) continue;
                try {
                    var b = new TBI(); if (NtQueryInformationThread(h, 0, ref b, Marshal.SizeOf(typeof(TBI)), IntPtr.Zero) != 0) continue;
                    IntPtr got; var top = new byte[16]; var low = new byte[8];
                    if (!ReadProcessMemory(p, new IntPtr(b.Teb.ToInt64() + 8), top, new IntPtr(16), out got)) continue;
                    if (!ReadProcessMemory(p, new IntPtr(b.Teb.ToInt64() + 0x1478), low, new IntPtr(8), out got)) continue;
                    long sb = BitConverter.ToInt64(top, 0), sl = BitConverter.ToInt64(top, 8), da = BitConverter.ToInt64(low, 0);
                    var r = new HwThread { Tid = (uint)t.Id, UsedKB = (sb - sl) / 1024, ReservedKB = (sb - da) / 1024, Priority = b.Base, Name = "" };
                    IntPtr s; if (GetThreadDescription(h, out s) >= 0 && s != IntPtr.Zero) { r.Name = Marshal.PtrToStringUni(s); LocalFree(s); }
                    list.Add(r);
                } catch (InvalidOperationException) { } finally { CloseHandle(h); }
            }
        } catch (ArgumentException) { } catch (InvalidOperationException) { } finally { CloseHandle(p); }
        return list.ToArray();
    }
}

// Reads the driver's recordings.
public class HwCsv {
    public long I, S, C, Other, Bad; public string FirstBad = "";
    public double ISeconds, SSeconds, LongestGapI, LongestGapS; public double[] Low = { 1e9, 1e9, 1e9 }, High = { -1e9, -1e9, -1e9 };
    public double CoveredI; // of a controller: seconds in which its samples came without a break
    public List<double[]> Pauses = new List<double[]>(); // head poses missing for longer than MaxGap: start (s into the wanted time), length
    public const double MaxGap = 2;   // what the driver itself calls silent (psvr2_start_watch.h, PSVR2_START_WAIT_NS)
    public long After; public double Rate; // of a controller
    public string Letters = "";
    void Gap(long a, long b, long from) { double g = (b - a) / 1e9; LongestGapS = Math.Max(LongestGapS, g); if (g > MaxGap && from > 0) Pauses.Add(new[] { (a - from) / 1e9, g }); }
    static bool Num(string[] f, int from) {
        double d; for (int i = from; i < f.Length; i++) if (!double.TryParse(f[i], NumberStyles.Float, CultureInfo.InvariantCulture, out d) || double.IsNaN(d) || double.IsInfinity(d)) return false;
        return true;
    }
    // PSVR2_RECORD_FILE: I = motion sensor, S = head pose, C = camera 0 pose; D, H, L, V are extra lines (psvr2.c).
    public static HwCsv Headset(string path, long from, long to) {
        var r = new HwCsv(); var seen = new SortedDictionary<char, long>();
        long i0 = 0, il = from, s0 = 0, sl = from;
        using (var f = new StreamReader(new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))) {
            string line, next = f.ReadLine();
            while ((line = next) != null) {
                next = f.ReadLine();
                if (line.Length == 0 || line[0] == '#') continue;
                char k = line[0]; long n; seen.TryGetValue(k, out n); seen[k] = n + 1;
                bool ok = true;
                if (k == 'I' || k == 'S' || k == 'C') {
                    var p = line.Split(',');
                    ok = p.Length == (k == 'I' ? 9 : k == 'S' ? 10 : 9) && p[0].Length == 1 && Num(p, 1);
                    if (ok && k != 'C') {
                        long t = long.Parse(p[1], CultureInfo.InvariantCulture);
                        // With a wanted time given, only what is in it counts, and its start and end count as edges of a gap.
                        if (from > 0 && (t < from || t > to)) { if (k == 'I') r.I++; else r.S++; continue; }
                        if (k == 'I') { if (i0 == 0) i0 = t; if (il > 0) { r.LongestGapI = Math.Max(r.LongestGapI, (t - il) / 1e9); } il = t; }
                        else {
                            if (s0 == 0) s0 = t; if (sl > 0) r.Gap(sl, t, from); sl = t;
                            for (int a = 0; a < 3; a++) { double v = double.Parse(p[3 + a], CultureInfo.InvariantCulture); r.Low[a] = Math.Min(r.Low[a], v); r.High[a] = Math.Max(r.High[a], v); }
                        }
                    }
                } else ok = "DHLV".IndexOf(k) >= 0;
                if (!ok && next != null) { r.Bad++; if (r.FirstBad == "") r.FirstBad = line.Length > 120 ? line.Substring(0, 120) : line; } // the last line may be cut off
                else if (k == 'I') r.I++; else if (k == 'S') r.S++; else if (k == 'C') r.C++; else r.Other++;
            }
        }
        r.ISeconds = i0 > 0 ? (il - i0) / 1e9 : 0; r.SSeconds = s0 > 0 ? (sl - s0) / 1e9 : 0;
        if (from > 0) { r.LongestGapI = Math.Max(r.LongestGapI, (to - il) / 1e9); r.Gap(sl, to, from); }
        foreach (var e in seen) r.Letters += (r.Letters == "" ? "" : ", ") + e.Key + " " + e.Value;
        return r;
    }
    // PSSENSE_RECORD_FILE: 12 numbers a line, times in ns; '#' lines are notes.
    public static HwCsv Sense(string path, long after) {
        var r = new HwCsv(); long t0 = 0, tl = 0; double steady = 0; long steadyN = 0;
        using (var f = new StreamReader(new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))) {
            string line, next = f.ReadLine();
            while ((line = next) != null) {
                next = f.ReadLine(); if (line.Length == 0 || line[0] == '#') continue;
                var p = line.Split(',');
                if (p.Length != 12 || !Num(p, 0)) { if (next != null) { r.Bad++; if (r.FirstBad == "") r.FirstBad = line; } continue; }
                long t = long.Parse(p[1], CultureInfo.InvariantCulture); // the controller's own clock
                if (r.I++ == 0) t0 = t; else { double g = (t - tl) / 1e9; r.LongestGapI = Math.Max(r.LongestGapI, g); if (g < 0.1) { steady += g; steadyN++; } }
                if (after > 0 && long.Parse(p[0], CultureInfo.InvariantCulture) > after) r.After++;
                for (int a = 0; a < 3; a++) { double v = double.Parse(p[5 + a], CultureInfo.InvariantCulture); r.Low[a] = Math.Min(r.Low[a], v); r.High[a] = Math.Max(r.High[a], v); }
                tl = t;
            }
        }
        r.ISeconds = (tl - t0) / 1e9; r.CoveredI = steady; if (steady > 0) r.Rate = steadyN / steady; return r;
    }
}

// Follows PSVR2_RECORD_FILE while the driver writes it.
public class HwFollow : IDisposable {
    readonly FileStream f; readonly byte[] b = new byte[1 << 20]; string rest = ""; public long LastI, LastS, From; public List<double[]> Pauses = new List<double[]>();
    public HwFollow(string path) { f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite); f.Seek(0, SeekOrigin.End); }
    // The wanted time starts now.
    public void Begin(long ns) { From = ns; LastI = LastS = ns; Pauses.Clear(); }
    public void Poll() {
        int n;
        while ((n = f.Read(b, 0, b.Length)) > 0) {
            var l = (rest + Encoding.ASCII.GetString(b, 0, n)).Split('\n'); rest = l[l.Length - 1];
            for (int i = 0; i < l.Length - 1; i++) {
                if (l[i].Length < 4 || l[i][1] != ',' || (l[i][0] != 'I' && l[i][0] != 'S')) continue;
                int c = l[i].IndexOf(',', 2); long t; if (c < 0 || !long.TryParse(l[i].Substring(2, c - 2), out t) || t < From) continue;
                if (l[i][0] == 'I') LastI = t; else { if (From > 0 && (t - LastS) / 1e9 > HwCsv.MaxGap) Pauses.Add(new[] { (LastS - From) / 1e9, (t - LastS) / 1e9 }); LastS = t; }
            }
        }
    }
    public void Dispose() { f.Dispose(); }
}

public class HwPictures {
    public long Transfers, Bottom, Top, Full, OtherSize, Dropped; public double Seconds; public bool Cut; public string Png = ""; public string Contrast = "";
    public int Black, Dim; public bool Changed; // pictures with every pixel the same; ones with hardly anything in them; whether the later ones differ from the first ones
    const double DimBelow = 1; // grey levels of spread
    void Note(double v) { if (v == 0) Black++; else if (v < DimBelow) Dim++; }
    static double Spread(byte[] b, int off, int stride, int w, int h) {
        double s = 0, q = 0; for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { double v = b[off + y * stride + x]; s += v; q += v * v; }
        double n = (double)w * h; return Math.Sqrt(Math.Max(0, q / n - s / n * s / n));
    }
    static void Put(Bitmap to, int px, int py, byte[] b, int off, int stride, int w, int h) {
        var hist = new int[256]; for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) hist[b[off + y * stride + x]]++;
        int top = 255, sum = 0; while (top > 16 && (sum += hist[top]) < w * h / 100) top--; // the pictures are dark: brightened to look at
        var d = to.LockBits(new Rectangle(px, py, w, h), ImageLockMode.WriteOnly, PixelFormat.Format24bppRgb); var row = new byte[w * 3];
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) { byte v = (byte)Math.Min(255, b[off + y * stride + x] * 255 / top); row[x * 3] = row[x * 3 + 1] = row[x * 3 + 2] = v; }
            Marshal.Copy(row, 0, new IntPtr(d.Scan0.ToInt64() + (long)y * d.Stride), row.Length);
        }
        to.UnlockBits(d);
    }
    // A PSVR2_RECORD_CAMERA file (psvr2_camera_recorder.h). Transfers of 819456 bytes hold two 640x640 pictures, the bottom
    // or the top pair by header byte 16 (psvr2_small_pair.h). Saves the four pictures from two thirds in as one PNG.
    public static HwPictures Read(string path, string png) {
        var r = new HwPictures(); byte[] bottom = null, top = null, bottom0 = null, top0 = null; ulong first = 0, last = 0;
        using (var f = new BinaryReader(new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1 << 20))) {
            long size = f.BaseStream.Length;
            if (size < 8 || Encoding.ASCII.GetString(f.ReadBytes(4)) != "PV2C" || f.ReadUInt32() != 1) throw new InvalidDataException("not a camera recording: " + path);
            while (f.BaseStream.Position + 16 <= size) {
                ulong t = f.ReadUInt64(); uint len = f.ReadUInt32(); r.Dropped += f.ReadUInt32();
                if (f.BaseStream.Position + len > size) { r.Cut = true; break; }
                if (first == 0) first = t; last = t; r.Transfers++;
                if (len == 819456) {
                    var head = f.ReadBytes(256); bool isTop = (head[16] & 1) != 0; if (isTop) r.Top++; else r.Bottom++;
                    if ((isTop ? top0 : bottom0) == null) { var b = f.ReadBytes(819200); if (isTop) top0 = b; else bottom0 = b; }
                    else if (f.BaseStream.Position > size * 2 / 3 && (isTop ? top : bottom) == null) { var b = f.ReadBytes(819200); if (isTop) top = b; else bottom = b; }
                    else f.BaseStream.Seek(819200, SeekOrigin.Current);
                } else { if (len == 1040640) r.Full++; else r.OtherSize++; f.BaseStream.Seek(len, SeekOrigin.Current); }
            }
        }
        r.Seconds = (last - first) / 1e9;
        if (bottom != null && top != null) {
            using (var m = new Bitmap(1280, 1280, PixelFormat.Format24bppRgb)) {
                for (int i = 0; i < 2; i++) { Put(m, i * 640, 0, top, i * 640, 1280, 640, 640); Put(m, i * 640, 640, bottom, i * 640, 1280, 640, 640); }
                m.Save(png, ImageFormat.Png);
            }
            r.Png = png; r.Changed = Differ(top, top0) && Differ(bottom, bottom0);
            var c = new[] { Spread(top, 0, 1280, 640, 640), Spread(top, 640, 1280, 640, 640), Spread(bottom, 0, 1280, 640, 640), Spread(bottom, 640, 1280, 640, 640) };
            foreach (double v in c) r.Note(v);
            r.Contrast = string.Format(CultureInfo.InvariantCulture, "top left {0:F1}, top right {1:F1}, bottom left {2:F1}, bottom right {3:F1}", c[0], c[1], c[2], c[3]);
        }
        return r;
    }
    static bool Differ(byte[] a, byte[] b) { if (a == null || b == null || a.Length != b.Length) return false; for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return true; return false; }
    // Two of the driver's PGM files (PSVR2_RECORD_IMAGES) side by side.
    public static HwPictures Pair(string a, string b, string png) {
        var r = new HwPictures(); string c = ""; var paths = new[] { a, b };
        Bitmap m = null;
        for (int i = 0; i < 2; i++) {
            var d = File.ReadAllBytes(paths[i]); var h = Encoding.ASCII.GetString(d, 0, 32).Split(new[] { '\n' }, 4); var s = h[1].Split(' ');
            int w = int.Parse(s[0]), hh = int.Parse(s[1]), off = h[0].Length + h[1].Length + h[2].Length + 3;
            if (h[0] != "P5" || d.Length != off + w * hh) throw new InvalidDataException("not a whole picture: " + paths[i]);
            if (m == null) m = new Bitmap(w * 2, hh, PixelFormat.Format24bppRgb);
            Put(m, i * w, 0, d, off, w, w, hh); double v = Spread(d, off, w, w, hh); r.Note(v);
            c += (i == 0 ? "left " : ", right ") + v.ToString("F1", CultureInfo.InvariantCulture);
        }
        m.Save(png, ImageFormat.Png); m.Dispose(); r.Png = png; r.Contrast = c; return r;
    }
}

// The short check of one controller, straight through the hidapi.dll the service uses. The same reports as
// pssense_driver.c, nothing else: feature 0x05 (read), feature 0x08 (write), output 0x31 (write).
public class HwSense {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr LoadLibraryExW(string n, IntPtr f, uint fl);
    [DllImport("kernel32.dll")] static extern IntPtr GetProcAddress(IntPtr m, string n);
    [DllImport("winmm.dll")] public static extern uint timeBeginPeriod(uint ms);
    [DllImport("winmm.dll")] public static extern uint timeEndPeriod(uint ms);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate IntPtr EnumD(ushort v, ushort p);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate void FreeD(IntPtr d);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate IntPtr OpenD([MarshalAs(UnmanagedType.LPStr)] string path);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int ReadD(IntPtr d, byte[] b, UIntPtr n, int ms);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int IoD(IntPtr d, byte[] b, UIntPtr n);
    static EnumD hid_enumerate; static FreeD hid_free_enumeration, hid_close; static OpenD hid_open_path; static ReadD hid_read_timeout;
    static IoD hid_write, hid_get_feature_report, hid_send_feature_report;
    static T Get<T>(IntPtr m, string n) where T : class {
        IntPtr p = GetProcAddress(m, n); if (p == IntPtr.Zero) throw new EntryPointNotFoundException(n);
        return (T)(object)Marshal.GetDelegateForFunctionPointer(p, typeof(T));
    }
    public static void Load(string dll) {
        IntPtr m = LoadLibraryExW(dll, IntPtr.Zero, 8); if (m == IntPtr.Zero) throw new DllNotFoundException(dll + ", error " + Marshal.GetLastWin32Error());
        hid_enumerate = Get<EnumD>(m, "hid_enumerate"); hid_free_enumeration = Get<FreeD>(m, "hid_free_enumeration"); hid_close = Get<FreeD>(m, "hid_close");
        hid_open_path = Get<OpenD>(m, "hid_open_path"); hid_read_timeout = Get<ReadD>(m, "hid_read_timeout"); hid_write = Get<IoD>(m, "hid_write");
        hid_get_feature_report = Get<IoD>(m, "hid_get_feature_report"); hid_send_feature_report = Get<IoD>(m, "hid_send_feature_report");
    }

    public string Side = "", Error = "", Doing = ""; public bool Bluetooth;
    public string BeforeFull = ""; public int CalibSize1 = -99, CalibSize2 = -99; public bool CalibOk; public double CalibMs1, CalibMs2;
    public Rate Own, Pc; public int SetRateResult = -99; public double SetRateMs;
    public int Writes, WriteFails; public double WriteMean, WriteP95, WriteMax, EchoMean = -1, EchoMax = -1; public int Echoes; public int WriteReturned;
    public int BatteryPercent = -1; public bool Finished;
    public class Rate { public double Seconds, PerSecond, ImuPerSecond, GapP50, GapP99, GapMax; public int Reports, OtherReports, BadCrc, Size, Missed; }

    IntPtr dev; readonly Stopwatch sw = Stopwatch.StartNew(); byte seq, counter;
    static uint Crc(byte seed, byte[] b, int n) {
        uint c = 0xffffffff; for (int i = -1; i < n; i++) { c ^= i < 0 ? seed : b[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ ((c & 1) != 0 ? 0xEDB88320u : 0); } return ~c;
    }
    static void PutCrc(byte seed, byte[] b) { BitConverter.GetBytes(Crc(seed, b, b.Length - 4)).CopyTo(b, b.Length - 4); }

    void Open(ushort pid) {
        IntPtr all = hid_enumerate(0x054c, pid); string path = null;
        // struct hid_device_info: path, vendor, product, serial, release, manufacturer, product string, usage page, usage, interface, next, bus type
        if (all != IntPtr.Zero) { path = Marshal.PtrToStringAnsi(Marshal.ReadIntPtr(all)); Bluetooth = Marshal.ReadInt32(all, 64) == 2; hid_free_enumeration(all); }
        if (path == null) throw new IOException("not connected (not in the list of HID devices)");
        if (!Bluetooth) throw new IOException("connected by USB cable: unplug it, this check is for Bluetooth");
        dev = hid_open_path(path); if (dev == IntPtr.Zero) throw new IOException("couldn't be opened (another program?)");
    }
    // Feature report 0x05, twice, as pssense_get_calibration_data. Also switches the controller to full 0x31 reports.
    void Calibration() {
        CalibOk = true;
        for (int i = 0; i < 2; i++) {
            var b = new byte[64]; b[0] = 0x05; double t = sw.Elapsed.TotalMilliseconds; int r = hid_get_feature_report(dev, b, (UIntPtr)64); t = sw.Elapsed.TotalMilliseconds - t;
            if (i == 0) { CalibSize1 = r; CalibMs1 = t; } else { CalibSize2 = r; CalibMs2 = t; }
            CalibOk = CalibOk && r == 64 && (b[1] == 0 || b[1] == 0x81) && Crc(0xa3, b, 60) == BitConverter.ToUInt32(b, 60);
        }
    }
    Rate Measure(double seconds, List<double> echo, Dictionary<uint, double> sent, Action<double> each) {
        var r = new Rate(); var gaps = new List<double>(); double from = sw.Elapsed.TotalMilliseconds, last = -1, firstAt = -1; uint imu0 = 0, imu = 0, seqNo = 0; int imuNew = 0; long imuTicks = 0; var b = new byte[1024];
        while (true) {
            double now = sw.Elapsed.TotalMilliseconds; if (now - from >= seconds * 1000) break;
            if (each != null) each(now);
            int n = hid_read_timeout(dev, b, (UIntPtr)b.Length, 20); now = sw.Elapsed.TotalMilliseconds;
            if (n < 0) throw new IOException("reading stopped: the controller went away");
            if (n == 0) continue;
            if (b[0] != 0x31) { r.OtherReports++; continue; }
            r.Size = n; if (n < 78 || Crc(0xa1, b, 74) != BitConverter.ToUInt32(b, 74)) { r.BadCrc++; continue; }
            uint s = BitConverter.ToUInt32(b, 13), it = BitConverter.ToUInt32(b, 29); // common starts at 2: seq_no +11, imu_ticks +27
            if (last >= 0) { gaps.Add(now - last); if (s != seqNo + 1) r.Missed += (int)Math.Min(1000, unchecked(s - seqNo - 1)); if (it != imu) { imuNew++; imuTicks += unchecked((int)(it - imu)); } }
            else { firstAt = now; imu0 = it; }
            last = now; seqNo = s; imu = it; r.Reports++; int bat = b[2 + 41]; BatteryPercent = Math.Min(100, (bat & 0xf) * 10 + 5);
            double at; uint host = BitConverter.ToUInt32(b, 2 + 43); if (sent != null && sent.TryGetValue(host, out at)) { echo.Add(now - at); sent.Remove(host); }
        }
        r.Seconds = last > firstAt ? (last - firstAt) / 1000 : 0; if (r.Seconds > 0) r.PerSecond = (r.Reports - 1) / r.Seconds; if (imuTicks > 0) r.ImuPerSecond = imuNew / (imuTicks / 3e6);
        gaps.Sort(); if (gaps.Count > 0) { r.GapP50 = gaps[gaps.Count / 2]; r.GapP99 = gaps[gaps.Count * 99 / 100]; r.GapMax = gaps[gaps.Count - 1]; }
        return r;
    }
    // Output report 0x31 as the driver builds it before LED sync: LEDs off, and the vibration strength given.
    int Write(byte strength, bool vibration, Dictionary<uint, double> sent, List<double> took) {
        var b = new byte[78]; b[0] = 0x31; b[1] = (byte)(seq << 4); seq = (byte)((seq + 1) % 16); b[2] = 0x10;
        if (vibration) { b[3] = 0x03; b[5] = strength; } // flag1: the two vibration bits, 120 Hz mode
        b[22] = 5; // led_settings.phase: LED_SYNC_PHASE_LED_ALL_OFF
        b[41] = counter++; uint us = (uint)(sw.ElapsedTicks * 1000000 / Stopwatch.Frequency); BitConverter.GetBytes(us).CopyTo(b, 18); PutCrc(0xa2, b);
        double t = sw.Elapsed.TotalMilliseconds; if (sent != null) sent[us] = t;
        int r = hid_write(dev, b, (UIntPtr)78); t = sw.Elapsed.TotalMilliseconds - t; WriteReturned = r;
        if (took != null) took.Add(t); Writes++; if (r < 78) WriteFails++; return r;
    }
    public void Run(ushort pid, double seconds, bool again) {
        try {
            Doing = "opening"; Open(pid);
            if (!again) {
                Doing = "listening"; var b = new byte[1024]; int n0 = 0, size = 0, id = 0; double until = sw.Elapsed.TotalMilliseconds + 1500;
                while (sw.Elapsed.TotalMilliseconds < until) { int n = hid_read_timeout(dev, b, (UIntPtr)b.Length, 50); if (n < 0) throw new IOException("reading failed right after opening"); if (n > 0) { n0++; size = n; id = b[0]; } }
                BeforeFull = n0 + " reports in 1.5 s" + (n0 > 0 ? ", the last with ID 0x" + id.ToString("x2") + ", " + size + " bytes" : "");
            }
            Doing = "reading the calibration"; Calibration();
            Doing = "measuring the controller's own report rate"; Own = Measure(seconds, null, null, null);
            if (again) return;
            Doing = "setting the PC report rate"; var p = new byte[48]; p[0] = 0x08; p[1] = 0x0E; p[2] = 0x0C; p[4] = 0x02; PutCrc(0x53, p);
            double t = sw.Elapsed.TotalMilliseconds; SetRateResult = hid_send_feature_report(dev, p, (UIntPtr)48); SetRateMs = sw.Elapsed.TotalMilliseconds - t;
            Doing = "measuring the PC report rate"; Pc = Measure(seconds, null, null, null);
            Doing = "timing writes"; var took = new List<double>(); var echo = new List<double>(); var sent = new Dictionary<uint, double>(); double next = 0; int sentN = 0; double t0 = sw.Elapsed.TotalMilliseconds;
            // At the driver's highest rate without haptics, one every 33 ms; a 0.5 s buzz in the middle.
            Measure(seconds, echo, sent, now => {
                if (now < next) return; next = now + 33; double at = (now - t0) / 1000; bool buzz = at > seconds / 2 && at < seconds / 2 + 0.5;
                Write((byte)(buzz ? 128 : 0), buzz || (at >= seconds / 2 + 0.5 && at < seconds / 2 + 0.8), sent, took); sentN++;
            });
            took.Sort(); double sum = 0; foreach (double d in took) sum += d;
            if (took.Count > 0) { WriteMean = sum / took.Count; WriteP95 = took[took.Count * 95 / 100]; WriteMax = took[took.Count - 1]; }
            Echoes = echo.Count; if (echo.Count > 0) { sum = 0; foreach (double d in echo) { sum += d; EchoMax = Math.Max(EchoMax, d); } EchoMean = sum / echo.Count; }
        } catch (Exception e) { Error = "while " + Doing + ": " + e.Message; }
        finally {
            if (dev != IntPtr.Zero) { if (Writes > 0) Write(0, true, null, null); hid_close(dev); dev = IntPtr.Zero; } // vibration off, always
            Finished = true;
        }
    }
    public static HwSense[] Both(double seconds, bool again) {
        var r = new[] { new HwSense { Side = "left" }, new HwSense { Side = "right" } }; var t = new Thread[2]; timeBeginPeriod(1);
        for (int i = 0; i < 2; i++) { int k = i; t[i] = new Thread(() => r[k].Run((ushort)(0x0e45 + k), seconds, again)); t[i].IsBackground = true; t[i].Priority = ThreadPriority.Highest; t[i].Start(); }
        // Feature reads have no time limit in hidapi on Windows: this one has.
        var limit = Stopwatch.StartNew(); double max = seconds * 3 + 60; foreach (var x in t) x.Join(TimeSpan.FromSeconds(Math.Max(0.1, max - limit.Elapsed.TotalSeconds)));
        timeEndPeriod(1); foreach (var s in r) if (!s.Finished) s.Error = "still " + s.Doing + " after " + max.ToString("F0", CultureInfo.InvariantCulture) + " s: no answer"; return r;
    }
}
'@

if ($PSCmdlet.ParameterSetName -eq 'Key') { exit [HwNative]::PressKey([uint32]$SendKeyToPid) }

# ---- small helpers ----
function Say([string] $Text) {
    Write-Host "  >> $Text" -ForegroundColor Cyan
    if ($script:voice) { try { $script:voice.SpeakAsyncCancelAll(); [void]$script:voice.SpeakAsync($Text) } catch { } }
}
function Ask-Ready([string] $Text) {
    Write-Host ''
    Write-Host $Text -ForegroundColor Yellow
    if ($DryRun) { Write-Host '  [dry run: goes on by itself]'; return }
    while ($true) {
        $a = Read-Host 'Press Enter when ready, or type q to stop here'
        if ($a -eq '') { return }
        if ($a -eq 'q') { throw 'stopped by you' }
    }
}
function Ask-YesNo([string] $Text) {
    if ($DryRun) { return 'not asked' }
    while ($true) { $a = Read-Host "$Text (y/n)"; if ($a -match '^[yn]') { return $(if ($a -match '^y') { 'yes' } else { 'no' }) } }
}
function Read-Log([string] $Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return '' }
    $f = New-Object IO.FileStream($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try { return (New-Object IO.StreamReader($f, [Text.Encoding]::UTF8)).ReadToEnd() } finally { $f.Dispose() }
}
# The first / the last line with the pattern, without the clock and the function name.
function Get-Line([string] $Text, [string] $Pattern, [switch] $Last) {
    $m = [regex]::Matches($Text, "(?m)^.*(?:$Pattern).*$")
    if ($m.Count -eq 0) { return '' }
    return ($m[$(if ($Last) { $m.Count - 1 } else { 0 })].Value.Trim() -replace '^\[\s*[\d.]+\]\s*', '' -replace '^\w+ \[\w+\] ', '')
}
function Get-Time([string] $Text, [string] $Pattern) {
    $m = [regex]::Match($Text, "(?m)^\[\s*([\d.]+)\].*(?:$Pattern)"); if ($m.Success) { return [double]::Parse($m.Groups[1].Value, $inv) } else { return $null }
}
function Get-Count([string] $Text, [string] $Pattern) { return [regex]::Matches($Text, $Pattern).Count }
function Format-Rc($Rc) { if ($null -eq $Rc) { 'none' } elseif ($Rc -ge 0 -and $Rc -le 255) { "$Rc" } else { '0x{0:X8}' -f $Rc } }

$rows = New-Object System.Collections.ArrayList
$noDevice = $false # a dry run: criteria that need a device can't be judged
function Add-Row([string] $Step, [string] $Criterion, [string] $Source, [string] $Status, [string] $Evidence) {
    [void]$rows.Add([pscustomobject]@{ Step = $Step; Criterion = $Criterion; Source = $Source; Status = $Status; Evidence = $Evidence })
    $color = switch ($Status) { 'PASS' { 'Green' } 'FAIL' { 'Red' } 'LOOK' { 'Yellow' } 'SHORT' { 'Yellow' } default { 'Gray' } }
    Write-Host ('{0,-8}{1,-5}{2}' -f $Status, $Step, $Criterion) -ForegroundColor $color
    if ($Evidence) { Write-Host "             $Evidence" }
}
function Add-Test([string] $Step, [string] $Criterion, [string] $Source, [bool] $Ok, [string] $Evidence) {
    Add-Judged $Step $Criterion $Source $(if ($Ok) { 'PASS' } else { 'FAIL' }) $Evidence
}
# In a dry run nothing that needs a device can be judged.
function Add-Judged([string] $Step, [string] $Criterion, [string] $Source, [string] $Status, [string] $Evidence) {
    Add-Row $Step $Criterion $Source $(if ($noDevice) { 'DRY' } else { $Status }) $Evidence
}

# ---- what is connected and running (opens no device) ----
function Get-HeadsetInterfaces { return @([HwNative]::Present('USB') | Where-Object { $_ -match "$headsetId&MI_([0-9A-F]{2})" } | ForEach-Object { [regex]::Match($_, '(?i)MI_([0-9A-F]{2})').Groups[1].Value.ToUpperInvariant() } | Sort-Object -Unique) }
function Test-Headset { return @([HwNative]::Present('USB') | Where-Object { $_ -match $headsetId }).Count -gt 0 }
function Test-Sense([string] $Side) { return @([HwNative]::Present('HID') | Where-Object { $_ -match "(PID&|PID_)$($sensePid[$Side])" }).Count -gt 0 }
function Get-Blockers { return @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -match '^(vrserver|vrmonitor|vrcompositor|vrdashboard|vrstartup|vrwebhelper|vrprismhost|steamtours|steamvr_room_setup|PlayStationVR2App|psvr2_overlay|psvr2_dialog|PlayAreaSetup.*)$' } | ForEach-Object { $_.ProcessName } | Sort-Object -Unique) }

# Returns the problems that forbid the stage. $Controllers: on, off or any.
# Whether the service has this script's counterpart in the driver: the write-time log and the raised controller threads.
function Test-Build([string] $Exe) {
    $t = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($Exe))
    return $t.Contains('Write time: mean') -and $t.Contains("Could not raise priority for thread 'PS Sense': error")
}
function Test-Ready([bool] $NeedHeadset, [string] $Controllers) {
    $bad = @()
    if (([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        $bad += 'This window runs as administrator. Use a normal one: as administrator the service would take the realtime priority class.'
    }
    $run = Get-Blockers
    if ($run.Count) { $bad += "Close SteamVR and the PlayStation VR2 app first (only one program can use the headset). Running: $($run -join ', ')" }
    if (Get-Process -Name 'monado-service' -ErrorAction SilentlyContinue) { $bad += 'A monado-service is already running. If it was left over from this script: hardware-session.ps1 -StopService' }
    foreach ($f in 'monado-service.exe', 'hidapi.dll', 'libusb-1.0.dll', 'onnxruntime.dll', 'openxr_monado.dll') { if (-not (Test-Path -LiteralPath (Join-Path $BinDir $f))) { $bad += "Missing: $(Join-Path $BinDir $f). Run build-driver.ps1 -Install." } }
    $exe = Join-Path $BinDir 'monado-service.exe'
    if ((Test-Path -LiteralPath $exe) -and -not (Test-Build $exe)) { $bad += "$exe is too old for this session: it lacks the controller thread priority and the write-time log. Build and install again (hardware-session.md, 'Before you start')." }
    if (-not (Test-Path -LiteralPath $ClientExe -PathType Leaf)) { $bad += "The OpenXR test app is missing (D2 needs it for the vibration): $ClientExe" }
    if (@(Get-ChildItem -Path (Join-Path $env:LOCALAPPDATA 'monado\hand-tracking-models\*.onnx') -ErrorAction SilentlyContinue).Count -lt 13) { $bad += "The 13 hand tracking models are not all in $env:LOCALAPPDATA\monado\hand-tracking-models: run build-driver.ps1." }
    $ort = Join-Path $BinDir 'onnxruntime.dll'
    if ((Test-Path -LiteralPath $ort) -and -not (Get-Item -LiteralPath $ort).VersionInfo.FileVersion.StartsWith($ortVersion)) { $bad += "onnxruntime.dll beside the service is $((Get-Item -LiteralPath $ort).VersionInfo.FileVersion), not $ortVersion" }
    $drive = Get-PSDrive -Name (Split-Path $ResultsDir -Qualifier).TrimEnd(':') -ErrorAction SilentlyContinue
    if ($drive -and $drive.Free -lt 20GB) { $bad += "Less than 20 GB free for the recordings on $($drive.Name):" }
    $there = Test-Headset
    if ($DryRun) {
        if ($there -or (Test-Sense left) -or (Test-Sense right)) { $bad += 'A real headset or controller is connected: no dry run. Unplug it / switch it off.' }
        return $bad
    }
    if ($NeedHeadset) {
        if (-not $there) { $bad += 'The headset is not on USB: plug it in and switch it on.' }
        else {
            $have = Get-HeadsetInterfaces; $miss = @($interfaces | Where-Object { $have -notcontains $_ })
            if ($miss.Count) { $bad += "The headset is there, but not its interfaces $($miss -join ', ') (all of it: $($have -join ', ')). Switch it off and on; if they stay away see winusb-binding.md." }
            foreach ($id in @([HwNative]::Present('USB') | Where-Object { $_ -match "$headsetId&MI_($($interfaces -join '|'))" })) {
                $p = Get-PnpDeviceProperty -InstanceId $id -KeyName 'DEVPKEY_Device_Service', 'DEVPKEY_Device_ProblemCode' -ErrorAction SilentlyContinue
                $svc = ($p | Where-Object { $_.KeyName -eq 'DEVPKEY_Device_Service' }).Data; $prob = ($p | Where-Object { $_.KeyName -eq 'DEVPKEY_Device_ProblemCode' }).Data
                if ($svc -ne 'WinUSB' -or $prob) { $bad += "$id has driver '$svc', problem code '$prob'; it needs WinUSB (winusb-binding.md)" }
            }
        }
    } elseif ($there) { $bad += 'The headset is connected: unplug it for this check.' }
    foreach ($s in 'left', 'right') {
        $on = Test-Sense $s
        if ($Controllers -eq 'on' -and -not $on) { $bad += "The $s controller is not connected: press its PS button and wait for its light to stay on (controller-pairing.md)." }
        if ($Controllers -eq 'off' -and $on) { $bad += "The $s controller is on: hold its PS button until its light goes out." }
    }
    return $bad
}
function Assert-Ready([bool] $NeedHeadset, [string] $Controllers) {
    while ($true) {
        $bad = @(Test-Ready $NeedHeadset $Controllers)
        if ($bad.Count -eq 0) { return }
        Write-Host ''; foreach ($b in $bad) { Write-Host "  not ready: $b" -ForegroundColor Red }
        if ($DryRun -or $Stage -eq 'check') { throw 'not ready' }
        if ((Read-Host 'Fix it and press Enter to look again, or type q to stop here') -eq 'q') { throw 'stopped by you' }
    }
}

# ---- starting and stopping ----
$running = New-Object System.Collections.ArrayList
function New-ChildEnv([hashtable] $Extra) {
    $e = New-Object 'System.Collections.Generic.Dictionary[string,string]'
    # Settings left over in this window would change what is tested.
    foreach ($n in [Environment]::GetEnvironmentVariables().Keys) {
        if ($n -match '^(PSVR2|PSSENSE|MERCURY|HTA|CEMU|T|SIMULATED|QWERTY|CONSTELLATION|XRT|IPC|OXR|XR|PROBER|P|XDG|LH|VIT)_') { $e[$n] = '' }
    }
    $e['LOCALAPPDATA'] = Join-Path $ResultsDir 'LocalAppData'
    foreach ($k in $Extra.Keys) { $e[$k] = [string]$Extra[$k] }
    return , $e
}
function Send-Key([int] $ToPid) {
    $i = New-Object Diagnostics.ProcessStartInfo('powershell.exe', "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -SendKeyToPid $ToPid")
    $i.UseShellExecute = $false; $i.CreateNoWindow = $true
    $k = [Diagnostics.Process]::Start($i); if (-not $k.WaitForExit(30000)) { return -1 }; return $k.ExitCode
}
# Asks a service to exit and waits. Returns the facts; $null exit code if it had to be forced.
function Stop-Service2($Svc) {
    $f = @{ ended_early = $Svc.HasExited; forced = $false; stop_seconds = 0.0; exit_code = $null }
    if (-not $f.ended_early) {
        $sw = [Diagnostics.Stopwatch]::StartNew()
        for ($try = 0; $try -lt 3 -and -not $Svc.HasExited; $try++) { [void](Send-Key $Svc.Id); if ($Svc.WaitForExit(20000)) { break } }
        $f.stop_seconds = $sw.Elapsed.TotalSeconds
        if (-not $Svc.HasExited) { $f.forced = $true; $Svc.Kill(); [void]$Svc.WaitForExit(10000) }
    }
    if ($Svc.HasExited -and -not $f.forced) { $f.exit_code = $Svc.ExitCode }
    if ($f.forced -or $f.ended_early) {
        Write-Host ''
        Write-Host '  The service did not end the clean way, so the headset was not told to stop.' -ForegroundColor Red
        Write-Host '  Switch the headset off and on again before the next step.' -ForegroundColor Red
        $script:broken = $true
    }
    return $f
}
function Start-Driver([hashtable] $Extra) {
    # The models the driver looks for in LOCALAPPDATA.
    $to = Join-Path $ResultsDir 'LocalAppData\monado\hand-tracking-models'
    $from = Join-Path $env:LOCALAPPDATA 'monado\hand-tracking-models'
    if (-not (Test-Path -LiteralPath $to)) { New-Item -ItemType Directory -Force -Path $to | Out-Null; if (Test-Path -LiteralPath $from) { Copy-Item -Path (Join-Path $from '*.onnx') -Destination $to } }
    $base = @{ XRT_LOG = 'info'; PROBER_LOG = 'debug'; PSVR2_LOG = 'info' }
    foreach ($k in $Extra.Keys) { $base[$k] = $Extra[$k] }
    # With a real headset the compositor accepts only the headset's own display, which it can't drive on Windows, and the
    # service would end. So: everything but the picture (supplement, section 3, display-free validation routes).
    # A dry run does the same, so that it proves the same path.
    $base['XRT_COMPOSITOR_NULL'] = 'true'
    if ($DryRun) { $base['SIMULATED_ENABLE'] = 'true'; $base['SIMULATED_LEFT'] = 'wmr'; $base['SIMULATED_RIGHT'] = 'wmr' }
    $base.GetEnumerator() | Sort-Object Name | ForEach-Object { "$($_.Name)=$($_.Value)" } | Set-Content -LiteralPath (Join-Path $dir 'settings.txt') -Encoding UTF8
    $s = [HwProc]::Start((Join-Path $BinDir 'monado-service.exe'), '', $BinDir, (Join-Path $dir 'service.log'), (New-ChildEnv $base), $false)
    [void]$running.Add($s); $script:facts['started'] = [HwProc]::Now
    $limit = [HwProc]::Now + 60
    while ([HwProc]::Now -lt $limit -and -not $s.P.HasExited) { if ((Read-Log $s.Log) -match 'Result: XRT_') { break }; Start-Sleep -Milliseconds 200 }
    if ($s.P.HasExited) { throw "the service ended while starting, exit code $(Format-Rc $s.P.ExitCode); see $($s.Log)" }
    # It goes on waiting for a key when it couldn't start its system: nothing would come from the headset any more.
    $until = [HwProc]::Now + 5
    while ([HwProc]::Now -lt $until -and (Read-Log $s.Log) -notmatch 'startup: headset: driver created') { Start-Sleep -Milliseconds 100 }; Start-Sleep -Milliseconds 1500
    if ((Read-Log $s.Log) -match 'xrt_instance_create_system failed') { throw "the service could not start: $(Get-Line (Read-Log $s.Log) 'ERROR'); see $($s.Log)" }
    if (-not $DryRun -and (Read-Log $s.Log) -notmatch 'startup: headset: driver created') { throw "the service did not open the headset: $(Get-Line (Read-Log $s.Log) 'Failed to|device creation failed'); see $($s.Log)" }
    return $s
}
# Waits, watching the service. $Until: ends early when it returns true. Returns whether the service is still there.
function Wait-Watching($Svc, [double] $Seconds, [scriptblock] $Until = $null, [string] $What = '') {
    $end = [HwProc]::Now + $Seconds; $nextLine = [HwProc]::Now + 15; $nextStack = 0; $nextGone = 0
    while ([HwProc]::Now -lt $end) {
        if ($Svc.P.HasExited) { Write-Host "  The service ended by itself, exit code $(Format-Rc $Svc.P.ExitCode)" -ForegroundColor Red; return $false }
        if ([HwProc]::Now -ge $nextGone) {
            $nextGone = [HwProc]::Now + 2
            if ((Read-Log $Svc.Log) -match 'xrt_instance_create_system failed') { throw "the service gave up: $(Get-Line (Read-Log $Svc.Log) 'ERROR'); see $($Svc.Log)" }
        }
        if ($Until -and (& $Until)) { break }
        if ([HwProc]::Now -ge $nextStack) {
            $nextStack = [HwProc]::Now + 5
            foreach ($t in [HwNative]::Threads($Svc.P.Id)) {
                $o = $script:stacks[[string]$t.Tid]; if (-not $o -or $t.UsedKB -ge $o.UsedKB) { $script:stacks[[string]$t.Tid] = $t }
            }
        }
        if ([HwProc]::Now -ge $nextLine) {
            $nextLine = [HwProc]::Now + $(if ($Seconds -gt 300) { 60 } else { 15 })
            Write-Host ("  {0,5:N0} s left{1}" -f ($end - [HwProc]::Now), $(if ($What) { ", $What" }))
            $b = Get-Blockers; if ($b.Count) { Write-Host "  $($b -join ', ') has started: close it, it wants the headset too" -ForegroundColor Red; $script:facts['others_started'] = $b -join ', ' }
        }
        Start-Sleep -Milliseconds 100
    }
    return -not $Svc.P.HasExited
}
function Save-Facts($Svc) {
    if (-not $Svc.P.HasExited) {
        $Svc.P.Refresh()
        $script:facts['memory_mb'] = [int]($Svc.P.PrivateMemorySize64 / 1MB); $script:facts['cpu_cores'] = [Math]::Round($Svc.P.TotalProcessorTime.TotalSeconds / [Math]::Max(1, [HwProc]::Now - $script:facts['started']), 2)
        $m = @($Svc.P.Modules | Where-Object { $_.ModuleName -match '^onnxruntime\.dll$' })
        $script:facts['pinch_mm'] = "$([HwNative]::Setting($Svc.P.Id, 'CEMU_PINCH_ON_MM'))/$([HwNative]::Setting($Svc.P.Id, 'CEMU_PINCH_OFF_MM'))"
        if ($m.Count) { $script:facts['ort_path'] = $m[0].FileName; $script:facts['ort_version'] = $m[0].FileVersionInfo.FileVersion }
    }
    $script:facts['ran_seconds'] = [HwProc]::Now - $script:facts['started']; $script:facts['to_clock'] = [HwProc]::Now; $script:facts['to_ns'] = [HwProc]::DriverNs
    $script:facts['threads'] = @($script:stacks.Values | Sort-Object UsedKB -Descending | Select-Object Tid, Name, Priority, UsedKB, ReservedKB)
}

# ---- the judging, from files only ----
function Judge-Common([string] $Step, [string] $Log, $F) {
    $src = 'runbook D (clean stop)'
    $ok = -not $F.forced -and -not $F.ended_early -and $F.exit_code -eq 0 -and $Log -match "Server exiting: '0'"
    # The service itself is real in a dry run too.
    Add-Row $Step 'the service ends cleanly when told to' $src $(if ($ok) { 'PASS' } else { 'FAIL' }) "exit code $(Format-Rc $F.exit_code) after $([Math]::Round([double]$F.stop_seconds, 1)) s$(if ($F.forced) { ', FORCED' })$(if ($F.ended_early) { ', it had ended by itself' })"
    $ok = $Log -match 'Headset told to stop: eye tracking ok, cameras ok' -and $Log -match 'USB shutdown: all streams stopped' -and $Log -match 'USB shutdown: every interface released'
    Add-Test $Step 'the headset is told to stop and let go of' $src $ok "$(Get-Line $Log 'Headset told to stop'); $(Get-Line $Log 'USB shutdown: (all streams|\d+ transfers)'); $(Get-Line $Log 'USB shutdown: (every|letting)')"
}
# The start watch and the restart path are the only watchdog in the driver (psvr2_start_watch.h, psvr2_usb_restart).
function Get-Resets([string] $Log) { return @([regex]::Matches($Log, '(?m)^.*(The headset answers but sends nothing|The headset still sends nothing|USB reset:|USB restart:|USB stream stopped:).*$') | ForEach-Object { $_.Value.Trim() }) }

function Judge-D1([string] $Dir, [string] $Log, $F) {
    $s = 'runbook D1; plan I Phase 4'; $sec = [Math]::Max(1, [double]$F.ran_seconds)
    $have = @(([string]$F.interfaces) -split ', ' ); $miss = @($interfaces | Where-Object { $have -notcontains $_ })
    Add-Test D1 'the headset enumerates' $s ($Log -match 'Device scan: .*0cde PS VR2 headset \(USB\)' -and $Log -match 'Selected psvr2 because it was certain' -and $miss.Count -eq 0) "$(Get-Line $Log 'Device scan: \d+'); its interfaces: $($F.interfaces)$(if ($miss.Count) { "; missing: $($miss -join ', ')" })"
    $opened = $Log -match 'startup: headset: driver created' -and $Log -notmatch 'Failed to (open|init) USB'
    Add-Test D1 'seven interfaces are claimed' $s ($opened -and $Log -notmatch 'Failed to claim USB') $(if ($Log -match 'Failed to claim USB') { Get-Line $Log 'Failed to claim USB' } else { "no claim failed (the driver stops at the first that does); at the end: $(Get-Line $Log 'every interface released|letting go')" })
    Add-Test D1 'alternate settings are set (status 1, the others 0)' $s ($opened -and $Log -notmatch 'Failed to set USB') $(if ($Log -match 'Failed to set USB') { Get-Line $Log 'Failed to set USB' } else { 'none refused' })
    $ok = $Log -match 'Headset has firmware version of' -and $Log -match 'Lens calibration \(0x8f\): version' -and $Log -match "Sent Sony's LED detector settings \(0x14 ok, 0x09 ok\)" -and $Log -notmatch 'Failed to (get|send) report id'
    # The headset repeats the settings in its own data: the only proof that a write arrived.
    $st = if (-not $ok) { 'FAIL' } elseif ($Log -match 'LED detector settings applied') { 'PASS' } else { 'LOOK' }
    $echo = Get-Line $Log 'LED detector settings (NOT )?applied'; if ($echo -eq '') { $echo = 'nothing, so not proven' }
    Add-Judged D1 'vendor control requests go there and back' $s $st "read: $(Get-Line $Log 'Headset has firmware'), $(Get-Line $Log 'Lens calibration'); written: $(Get-Line $Log 'Sent Sony'); seen in the headset's own data: $echo $(Get-Line $Log 'Failed to (get|send) report id')"
    $m = [regex]::Match($Log, 'stopping the streams \((\d+) status reports, calibration (\w+), camera (\w+), SLAM (\w+)\)'); $n = if ($m.Success) { [int]$m.Groups[1].Value } else { 0 }
    Add-Judged D1 'status reports arrive (endpoint 8)' $s $(if ($n / $sec -ge 50) { 'PASS' } elseif ($n) { 'LOOK' } else { 'FAIL' }) $(if ($m.Success) { '{0} reports, {1:N0} a second. The driver expects some hundreds in 2 s; PASS here means at least 50 a second' -f $n, ($n / $sec) } else { 'the driver gave no count' })
    $file = Join-Path $Dir 'headset.csv'; $c = $null; if (Test-Path -LiteralPath $file) { $c = [HwCsv]::Headset($file, 0, 0) }
    $ps = if ($c -and $c.SSeconds) { $c.S / $c.SSeconds } else { 0 }; $pi = if ($c -and $c.ISeconds) { $c.I / $c.ISeconds } else { 0 }
    $far = if ($c -and $c.S) { (0..2 | ForEach-Object { $c.High[$_] - $c.Low[$_] } | Measure-Object -Maximum).Maximum } else { 0 }
    $good = $c -and $c.SSeconds -ge $sec / 2 -and $ps -ge 30 -and $c.LongestGapS -le [HwCsv]::MaxGap -and $pi -ge 1000 -and $far -ge 0.01
    Add-Judged D1 'SLAM records arrive (endpoint 3)' $s $(if ($good) { 'PASS' } elseif ($c -and $c.S -gt 0) { 'LOOK' } else { 'FAIL' }) $(if ($c) { '{0} head poses over {1:N0} s ({2:N0} a second, longest gap {3:N1} s, moved {4:N2} m), {5} motion samples ({6:N0} a second, about 2000 expected). PASS here means poses for at least half the step, 30 a second, no gap over 2 s, moving, and 1000 motion samples a second' -f $c.S, $c.SSeconds, $ps, $c.LongestGapS, $far, $c.I, $pi } else { 'no recording' })
    $st = if (-not $c -or $c.Bad -or -not $c.I -or -not $c.S -or -not $c.C) { 'FAIL' } elseif ([Math]::Min($c.I, [Math]::Min($c.S, $c.C)) -lt 100) { 'LOOK' } else { 'PASS' }
    Add-Judged D1 'the recording has the Linux format (I, S and C lines)' $s $st $(if ($c) { "lines: $($c.Letters); wrong: $($c.Bad) $($c.FirstBad). Checked against the format in psvr2.c, not against a file from Linux. PASS needs 100 of each" } else { 'no recording' })
    # Only the debug log says that the filter is on, and only this step has it.
    $q = @([regex]::Matches($Log, 'Pose stats: SLAM ([\d.]+) Hz.*filter (on|off)')); $on = @($q | Where-Object { $_.Groups[2].Value -eq 'on' }).Count
    Add-Judged D1 'the head pose goes through the pose filter (for D3)' 'runbook D3; plan I Phase 5' $(if ($on -ge 5 -and $on -eq $q.Count) { 'PASS' } elseif ($on) { 'LOOK' } else { 'FAIL' }) "$on of $($q.Count) reports (one every 2 s) with the filter on; $(Get-Line $Log 'Pose stats:' -Last)"
    Add-Row D1 'calibration' '' INFO "$(Get-Line $Log 'headset: calibration block'); $(Get-Line $Log 'Saved the headset|Couldn.t save the calibration')"
    $r = @(Get-Resets $Log); Add-Row D1 'restarts or resets of the USB streams' '' $(if ($r.Count) { 'LOOK' } else { 'INFO' }) $(if ($r.Count) { "$($r.Count): $($r[0])" } else { 'none' })
}

# Pictures count only when you have seen them and they aren't blank.
function Get-PictureStatus($P, [bool] $Enough, $Answer) {
    if (-not $P -or $P.Png -eq '' -or $P.Black -gt 0 -or $Answer -eq 'no') { return 'FAIL' }
    if ($Answer -ne 'yes' -or -not $Enough -or $P.Dim -gt 0) { return 'LOOK' }
    return 'PASS'
}
# The headset sends 120 pairs a second in this camera mode, 60 bottom and 60 top (psvr2.c, img_xfer_cb: "at 120/s"). Three quarters must arrive.
$pairsExpected = 120; $pairsNeeded = 90
function Judge-D3a([string] $Dir, [string] $Log, $F) {
    $s = 'runbook D3; plan I Phase 5'; $p = $null
    if ($F.part -eq 'full') {
        $a = @(Get-ChildItem -LiteralPath $Dir -Filter 'cam0-*.pgm' | Sort-Object Name)
        if ($a.Count) { $l = $a[-1].FullName; $p = [HwPictures]::Pair($l, ($l -replace 'cam0-', 'cam1-'), (Join-Path $Dir 'bottom-pair.png')) }
        Add-Judged D3 'compressed camera pictures decode (bcdec, the bottom pair at full size)' $s (Get-PictureStatus $p ($a.Count -ge 3) $F.answer) "$($a.Count) pairs decoded by the driver (one every 2 s, 3 needed), $(if ($p) { "$($p.Black) of the 2 pictures black, $($p.Dim) very dim, contrast $($p.Contrast)" }); real pictures according to you: $($F.answer); $(Join-Path $Dir 'bottom-pair.png')"
        return
    }
    $file = Join-Path $Dir 'cameras.pv2c'; if (Test-Path -LiteralPath $file) { $p = [HwPictures]::Read($file, (Join-Path $Dir 'four-cameras.png')) }
    $rate = if ($p -and $p.Seconds -gt 0) { ($p.Transfers + $p.Dropped) / $p.Seconds } else { 0 }
    Add-Judged D3 'all four cameras deliver pictures' $s (Get-PictureStatus $p ($p -and $p.Bottom -ge 100 -and $p.Top -ge 100 -and $p.Changed -and $rate -ge $pairsNeeded) $F.answer) $(if ($p) { '{0} bottom and {1} top pairs in {2:N1} s (100 of each needed), {3} more came but the recorder missed them: {4:N0} a second ({5} expected, {6} needed); {7} of the 4 pictures black, {8} very dim, they change: {9}, contrast {10}; real pictures according to you: {11}; {12}' -f $p.Bottom, $p.Top, $p.Seconds, $p.Dropped, $rate, $pairsExpected, $pairsNeeded, $p.Black, $p.Dim, $p.Changed, $p.Contrast, $F.answer, $p.Png } else { 'no recording' })
}

# How much of the wanted time (seconds on this script's clock) had head poses and pictures, and every pause over 2 s.
# Pictures: the driver logs a count after every 1200 pairs (psvr2_camera_time), so a pause there is a count that came late.
function Get-Coverage([string] $Log, $PosePauses, [double] $From, [double] $To) {
    $max = [HwCsv]::MaxGap; $lost = 0.0; $said = @(); if ($null -eq $PosePauses) { $PosePauses = @() }
    $at = { param($x) $q = [TimeSpan]::FromSeconds([Math]::Max(0, $x)); '{0}:{1:00}' -f [int][Math]::Floor($q.TotalMinutes), $q.Seconds }
    foreach ($x in $PosePauses) { $lost += $x[1]; $said += "head poses $($x[1].ToString('F1', $inv)) s at $(& $at $x[0])" }
    $l = @([regex]::Matches($Log, '(?m)^\[\s*([\d.]+)\].*Four cameras: (\d+) bottom and (\d+) top pairs;') | ForEach-Object { [pscustomobject]@{ T = [double]::Parse($_.Groups[1].Value, $inv); B = [int]$_.Groups[2].Value; U = [int]$_.Groups[3].Value } } | Where-Object { $_.T -le $To })
    $o = @{ Lines = $l.Count; Bottom = [int]($l | Measure-Object B -Sum).Sum; Top = [int]($l | Measure-Object U -Sum).Sum; OneSided = 0; Rate = 0.0; Covered = 0.0; Pauses = $said }
    if ($l.Count -lt 3) { return $o }
    $d = @(for ($i = 1; $i -lt $l.Count; $i++) { $l[$i].T - $l[$i - 1].T }); $usual = ($d | Sort-Object)[[int][Math]::Floor($d.Count / 2)]
    $o.Rate = ($o.Bottom + $o.Top) / $l.Count / [Math]::Max(0.001, $usual)
    for ($i = 0; $i -le $l.Count; $i++) {
        $a = if ($i) { [Math]::Max($From, $l[$i - 1].T) } else { $From }; $b = if ($i -lt $l.Count) { $l[$i].T } else { $To }
        if ($b -lt $From) { continue }
        # What the head poses already lost in this time isn't counted twice.
        $same = 0.0; foreach ($x in $PosePauses) { $same += [Math]::Max(0, [Math]::Min($b, $From + $x[0] + $x[1]) - [Math]::Max($a, $From + $x[0])) }
        $late = $b - $a - $usual
        if ($i -lt $l.Count -and [Math]::Min($l[$i].B, $l[$i].U) -lt ($l[$i].B + $l[$i].U) / 3) { $o.OneSided++; $lost += [Math]::Max(0, $b - $a - $same); $said += "one camera pair (almost) missing until $(& $at ($b - $From))" }
        elseif ($late -gt $max) { $lost += [Math]::Max(0, $late - $same); $said += "pictures about $($late.ToString('F1', $inv)) s before $(& $at ($b - $From))" }
    }
    $o.Pauses = $said; $o.Covered = [Math]::Max(0, $To - $From - $lost); return $o
}
function Judge-D3b([string] $Dir, [string] $Log, $F) {
    $s = 'runbook D1 and D3; plan I Phase 5; supp 6.5 step 5'; $max = [HwCsv]::MaxGap; $sec = [Math]::Max(1, [double]$F.ran_seconds)
    $from = [double]$F.from_clock; $to = [double]$F.to_clock; $begun = $from -gt 0
    $file = Join-Path $Dir 'headset.csv'; $c = $null; if ($begun -and (Test-Path -LiteralPath $file)) { $c = [HwCsv]::Headset($file, [long]$F.from_ns, [long]$F.to_ns) }
    $poses = $null; if ($c) { $poses = $c.Pauses } # a list of pairs: not through a pipeline, which would take a single pair apart
    $cov = Get-Coverage $Log $poses $from $to; $r = @(Get-Resets $Log)
    $m = [regex]::Match($Log, 'stopping the streams \((\d+) status reports, calibration (\w+), camera (\w+), SLAM (\w+)\)'); $n = if ($m.Success) { [int]$m.Groups[1].Value } else { 0 }
    $dead = Get-Count $Log 'USB stream stopped:|Could not (submit|alloc) USB|had already stopped'; $ld = $Log -match 'LED detector settings (NOT )?applied'
    $open = $Log -match 'startup: headset: USB streams started' -and $dead -eq 0 -and $m.Success
    Add-Test D3 'the five streams that send by themselves do so' $s ($open -and $n / $sec -ge 50 -and $m.Value -notmatch ' no\b' -and $ld) "$(Get-Line $Log 'stopping the streams') ($([int]($n / $sec)) status reports a second, 50 needed; the calibration comes over the VD stream); LED detector data: $ld; $dead streams stopped early"
    Add-Judged D3 'the other two (relocalizer, gaze) are open' $s $(if ($open) { 'LOOK' } else { 'FAIL' }) 'open to the end without an error. They send nothing unless asked to, so that data arrives on them is not shown here'
    # Motion samples come with the status reports, worn or not: a pause there is a loss. Head poses and pictures alone say nothing (psvr2_start_watch.h): their pauses are left out of the 30 minutes and listed.
    $gapI = if ($c) { $c.LongestGapI } else { 0 }; $covered = if ($c -and $c.S) { $cov.Covered / 60 } else { 0 }
    $st = if (-not $begun -or $r.Count -or $F.ended_early -or $dead -or -not $c -or $gapI -gt $max -or $covered -lt 0.1) { 'FAIL' } elseif ([Math]::Round($covered, 2) -ge $planMinutes) { 'PASS' } else { 'SHORT' }
    $ev = if (-not $begun) { 'it never began: no head poses and pictures arrived' } else { '{0:N1} min covered by motion samples, head poses and pictures, in {1:N1} min. ' -f $covered, (($to - $from) / 60) }
    $ev += "Longest pause of the motion samples: $($gapI.ToString('F1', $inv)) s ($max allowed). Pauses over $max s of the others, not counted: $(if ($cov.Pauses.Count) { (@($cov.Pauses | Select-Object -First 20) -join '; ') + $(if ($cov.Pauses.Count -gt 20) { " and $($cov.Pauses.Count - 20) more" }) } else { 'none' }). $(if ($r.Count) { "$($r.Count) resets, restarts or stopped streams, first: $($r[0])" } else { 'No reset, restart or stopped stream.' })"
    Add-Judged D3 "$planMinutes minutes with data and no watchdog reset" $s $st $ev
    $st = if (-not $cov.Bottom -or -not $cov.Top) { 'FAIL' } elseif ($cov.Rate -ge $pairsNeeded -and $cov.OneSided -eq 0) { 'PASS' } else { 'LOOK' }
    Add-Judged D3 'four cameras during the long run' $s $st "$($cov.Bottom) bottom and $($cov.Top) top pairs, usually $([int]$cov.Rate) a second ($pairsExpected expected, $pairsNeeded needed); $($cov.OneSided) of $($cov.Lines) counts with hardly any of one pair; $(Get-Line $Log 'Four cameras:' -Last)"
    $far = if ($c -and $c.SSeconds) { (0..2 | ForEach-Object { $c.High[$_] - $c.Low[$_] } | Measure-Object -Maximum).Maximum } else { 0 }
    $t = @([regex]::Matches($Log, 'Headset tracking \((\d+) s\): ([\d.]+) positions a second, longest gap \d+ ms, (\d+) not tracking, (\d+) stuck')); $all = 0.0; $off = 0
    foreach ($x in $t) { $all += [double]$x.Groups[1].Value * [double]::Parse($x.Groups[2].Value, $inv); $off += [int]$x.Groups[3].Value + [int]$x.Groups[4].Value }
    $st = if (-not $far) { 'FAIL' } elseif ($t.Count -and $off -le 0.1 * $all -and $far -ge 0.05) { 'PASS' } else { 'LOOK' }
    Add-Judged D3 'live head pose' $s $st "moved up to $([Math]::Round($far, 2)) m (0.05 needed); of $([int]$all) positions $off not tracking or stuck (at most a tenth); $(Get-Line $Log 'Headset tracking \(\d+ s\)' -Last). That the pose filter is on is shown in D1"
    Add-Row D3 'service memory and CPU' '' INFO "$($F.memory_mb) MB at the end, $($F.cpu_cores) cores on average"
}

function Judge-D2([string] $Dir, [string] $Log, $F) {
    $s = 'runbook D2; plan I Phase 6'
    # The tracker numbers its devices in the order they are added: left, right (target_builder_psvr2.c).
    foreach ($i in 0, 1) {
        $side = ('left', 'right')[$i]; $L = ('L', 'R')[$i]; $file = Join-Path $Dir "sense-$L.csv"; $c = $null; $onNs = if ($F."on_again_ns_$side") { [long]$F."on_again_ns_$side" + 3000000000 } else { 0 }; if (Test-Path -LiteralPath $file) { $c = [HwCsv]::Sense($file, $onNs) }
        $calib = $Log -match "startup: $side controller: calibration read"
        $live = $c -and $c.I -and ((0..2 | ForEach-Object { $c.High[$_] - $c.Low[$_] } | Measure-Object -Maximum).Maximum -ge 1)
        $st = if (-not $calib -or -not $c -or $c.I -eq 0 -or $c.Bad) { 'FAIL' } elseif ($c.Rate -ge 100 -and $c.CoveredI -ge 60 -and $live) { 'PASS' } else { 'LOOK' }
        Add-Judged D2 "$side controller: motion sensor" $s $st $(if ($c) { "$(Get-Line $Log "$side controller: calibration read"); $($c.I) samples, $([Math]::Round($c.Rate)) a second while they came, for $([Math]::Round($c.CoveredI)) s; values follow the movement: $live (the driver asks for about 133 a second, the protocol's ceiling is about 1000; PASS needs 100 a second for 60 s), longest gap $([Math]::Round($c.LongestGapI * 1000)) ms; $(Get-Line $Log "\[$side\] Motion sensor" -Last)" } else { "no recording; $(Get-Line $Log 'calibration')" })
        $j = @([regex]::Matches($Log, "Joint tracker: device $i found in ([\d.]+) % of (\d+) exposures, (\d+) losses") | ForEach-Object { [double]::Parse($_.Groups[1].Value, $inv) }); $best = if ($j.Count) { ($j | Measure-Object -Maximum).Maximum } else { 0 }
        $acc = 0; foreach ($x in [regex]::Matches($Log, "Tracker report device ${i}: .*?accepted (\d+)")) { $acc += [int]$x.Groups[1].Value }
        $st = if ($noDevice) { 'DRY' } elseif ($best -ge 50) { 'PASS' } elseif ($best -gt 0 -or $acc -gt 0) { 'LOOK' } else { 'FAIL' }
        Add-Row D2 "$side controller: found by the cameras (constellation)" $s $st "found in $($j -join ', ') % of the exposures, minute by minute; $acc poses accepted. The plan gives no number: PASS here means at least 50 % in one minute"
        $done = @([regex]::Matches($Log, "(?m)^\[\s*([\d.]+)\].*\[$side\] (Count calibration done|Entering STABLE)") | ForEach-Object { [double]::Parse($_.Groups[1].Value, $inv) }); $slip = Get-Count $Log "\[$side\] LED timing slipped"; $relatch = Get-Count $Log "\[$side\] Count calibration: LEDs visible when always on"
        $on = $F."on_again_$side"; $anew = -not $on -or @($done | Where-Object { $_ -gt [double]$on }).Count -gt 0
        $st = if (-not $done.Count) { 'FAIL' } elseif ($slip + $relatch -eq 0 -and $best -ge 50 -and $anew) { 'PASS' } else { 'LOOK' }
        Add-Judged D2 "$side controller: LED sync stable" $s $st "$(Get-Line $Log "\[$side\] (Count calibration done|Entering STABLE)"); slipped $slip times, started over $relatch times; found again after the reconnect: $anew. PASS also needs the cameras to have found it"
        # The driver's 5 s count doesn't say which controller; one is squeezed at a time, with a pause between.
        $h = 0; $q0 = $F."squeeze_from_$side"; if ($q0) { foreach ($x in [regex]::Matches($Log, '(?m)^\[\s*([\d.]+)\].*Send stats:.*haptics (\d+),')) { $t = [double]::Parse($x.Groups[1].Value, $inv); if ($t -ge [double]$q0 -and $t -le [double]$F."squeeze_to_$side") { $h += [int]$x.Groups[2].Value } } }
        $ans = $F."buzz_$side"
        $st = if ($ans -eq 'no') { 'FAIL' } elseif ($ans -ne 'yes') { 'NOT-RUN' } elseif ($h -gt 0) { 'PASS' } else { 'LOOK' }
        Add-Judged D2 "$side controller: haptics" $s $st "felt by you: $ans; $h vibration reports sent while it was squeezed$(if ($ans -eq 'yes' -and -not $h) { ': what you felt did not come from the driver, or the log is incomplete' })"
        $on = $F."on_again_$side"; $back = $null
        if ($on) { foreach ($x in [regex]::Matches($Log, "(?m)^\[\s*([\d.]+)\].*$side Sense controller connected while running", 'IgnoreCase')) { $t = [double]::Parse($x.Groups[1].Value, $inv); if ($t -ge [double]$on - 1) { $back = $t; break } } }
        $st = if ($noDevice) { 'DRY' } elseif (-not $on) { 'NOT-RUN' } elseif ($null -eq $back) { 'FAIL' } elseif ($back - [double]$on -gt 3) { 'FAIL' } elseif (-not $c -or $c.After -lt 100) { 'FAIL' } elseif ($back - [double]$on -le 2) { 'PASS' } else { 'LOOK' }
        Add-Row D2 "$side controller: reconnects within the 2 s cycle" $s $st $(if ($null -ne $back) { 'the driver had it {0:N1} s after Windows did (the scan runs every 2 s and opening takes a moment more, so 2 to 3 s is for you to judge); {1} motion samples after that' -f ($back - [double]$on), $(if ($c) { $c.After } else { 0 }) } else { "Windows had it again: $(if ($on) { 'yes' } else { 'no' }); the driver: no" })
    }
    $app = Get-Line (Read-Log (Join-Path $Dir 'client.log')) 'XR_SESSION_STATE_FOCUSED'
    Add-Row D2 'the OpenXR test app (for the haptics) ran to the end' '' $(if ($F.client_ran -and $app -ne '' -and $Log -match 'Client \d+ connected') { 'PASS' } else { 'FAIL' }) "$(Get-Line $Log 'Client \d+ connected'); $app"
    $n = Get-Count $Log 'Calibration data retrieved and parsed'
    Add-Row D2 'size of the calibration read (report 0x05)' 'plan open question 2' INFO $(if ($Log -match 'Invalid byte count transferred') { Get-Line $Log 'Invalid byte count transferred' } elseif ($n) { "64 bytes as expected, twice for each controller ($n controllers read)" } else { 'nothing read' })
    foreach ($q in @(@('time of the writes, in the driver', 'Write time:'), @('time of the feature reports', 'Feature reports took'), @('reports sent', 'Send stats:'), @('LED command there and back (latency)', 'LED command round trip'))) {
        $a = @([regex]::Matches($Log, "(?m)^.*$($q[1]).*$") | ForEach-Object { $_.Value -replace '^\[\s*[\d.]+\]\s*\w+ \[\w+\] ', '' })
        $ev = if (-not $a.Count) { 'no such line (a build without the write-time log?)' } elseif ($q[1] -eq 'Write time:') { $w = @([regex]::Matches($Log, 'Write time: mean ([\d.]+) ms, longest ([\d.]+) ms')); 'longest {0:N1} ms, highest 5 s mean {1:N2} ms, over {2} periods' -f ($w | ForEach-Object { [double]::Parse($_.Groups[2].Value, $inv) } | Measure-Object -Maximum).Maximum, ($w | ForEach-Object { [double]::Parse($_.Groups[1].Value, $inv) } | Measure-Object -Maximum).Maximum, $w.Count } else { "$($a.Count) times, the last: $($a[-1])" }
        Add-Row D2 $q[0] 'plan open question 2' INFO $ev
    }
    # Thread names don't reach Windows here, so by number: the two controller threads ask for the highest priority.
    $l = @($F.threads | Where-Object { $_.Priority -ge 15 }).Count
    Add-Row D2 'failed writes; raised threads' '' INFO "$(Get-Count $Log 'Failed to send output report') failed; $l threads with priority 15 (at least 2 when the controller threads are raised)"
}

function Judge-D4([string] $Dir, [string] $Log, $F) {
    $s = 'runbook D4; plan I Phase 7'
    $p = Get-Line $Log "Hand tracking profile '"
    Add-Test D4 'the profile line shows real values, not (null)' $s ($p -ne '' -and $p -notmatch '\(null\)' -and $p -match 'acquire 0\.55, keypoint hand 0\.98; detection tiles 3x3') $p
    Add-Test D4 'the pinch thresholds are 40/55 mm' $s ($F.pinch_mm -eq '40/55') "$($F.pinch_mm) in the running service"
    $ok = $F.ort_version -and ([string]$F.ort_version).StartsWith($ortVersion) -and ([string]$F.ort_path).StartsWith([string]$F.bin_dir, 'OrdinalIgnoreCase')
    Add-Test D4 'ONNX Runtime 1.32 is the one loaded' $s ($ok -and $Log -match 'onnxruntime 1\.32\.\d+ loaded') "$($F.ort_path), $($F.ort_version); $(Get-Line $Log 'onnxruntime .* loaded')"
    $u = @([regex]::Matches($Log, '(?m)^\[\s*([\d.]+)\].*camera pairs in: bottom (\d+), top (\d+); ran (\d+) times, (\d+) with all four cameras.*?left hand found (\d+)%, right (\d+)%') | Where-Object { [double]::Parse($_.Groups[1].Value, $inv) -ge [double]$F.hands_from })
    $ran = 0; $four = 0; $lo = 0; $hi = 0; $both = 0; $best = @(0, 0)
    foreach ($x in $u) {
        $g = $x.Groups; $lo += [int]$g[2].Value; $hi += [int]$g[3].Value; $ran += [int]$g[4].Value; $four += [int]$g[5].Value
        if ([int]$g[6].Value -ge 50 -and [int]$g[7].Value -ge 50) { $both++ }; $best[0] = [Math]::Max($best[0], [int]$g[6].Value); $best[1] = [Math]::Max($best[1], [int]$g[7].Value)
    }
    $said = $Log -match 'UmeTrack started: all four cameras'; $measured = $Log -match 'Hands are found and gestures read with the top cameras too'
    Add-Judged D4 'all four cameras are used for the hands' $s $(if (-not $said -or -not $lo -or -not $hi) { 'FAIL' } elseif ($measured -and $ran -and $four -ge $ran / 2) { 'PASS' } else { 'LOOK' }) "$(Get-Line $Log 'UmeTrack started'); top cameras measured: $measured, $(Get-Line $Log 'Top (left|right) camera.s picture' -Last); $(Get-Line $Log 'top cameras too')$(Get-Line $Log 'UmeTrack didn.t start|Mercury failed to start'); $lo bottom and $hi top pairs came in; $four of $ran runs used all four (half needed)"
    Add-Judged D4 'both hands are tracked live' $s $(if ($both -ge 3) { 'PASS' } elseif ($best[0] + $best[1]) { 'LOOK' } else { 'FAIL' }) "in $both of $($u.Count) periods of 5 s both hands were found in at least half the pictures; best: left $($best[0]) %, right $($best[1]) %. The plan gives no number: PASS here means 3 such periods"
    $g = @(Get-ChildItem -LiteralPath $Dir -Filter 'hand-diag-*.csv' -ErrorAction SilentlyContinue); $lines = 0; foreach ($x in $g) { $lines += @(Get-Content -LiteralPath $x.FullName -TotalCount 1000 | Where-Object { $_ -match '^-?[\d.]+,(capture|frame|result|event|shown|marks|pinch|rules),' }).Count }
    Add-Test D4 'the diagnostics file is written' $s ($lines -gt 100) "$($g.Count) files $(if ($g.Count) { $g[0].Name }), $lines records in their first 1000 lines (more than 100 needed)"
    $t = @($F.threads); $low = $t | Sort-Object { $_.ReservedKB - $_.UsedKB } | Select-Object -First 1; $deep = $t | Sort-Object UsedKB -Descending | Select-Object -First 1
    # project_kb4 alone takes 459 KB: if no thread went that deep, it wasn't measured.
    $st = if (-not $low -or $F.ended_early -or ($low.ReservedKB - $low.UsedKB) -lt 128) { 'FAIL' } elseif ($Log -match 'Hand tracking running' -and $deep.UsedKB -ge 459) { 'PASS' } else { 'LOOK' }
    Add-Judged D4 'the threads have enough stack with the real Mercury' 'project_kb4 needs 459 KB of 1 MB (MSVC review)' $st $(if ($deep) { "deepest: $($deep.UsedKB) of $($deep.ReservedKB) KB$(if ($deep.UsedKB -lt 459) { ', so project_kb4 was not seen at work' }); closest to its end: $($low.UsedKB) of $($low.ReservedKB) KB; $($t.Count) threads; Mercury running: $($Log -match 'Hand tracking running'). PASS here means at least 128 KB left" } else { 'not measured' })
    Add-Row D4 'speed' 'plan open question 5' INFO "$($F.cpu_cores) cores on average, $($F.memory_mb) MB. The replay half of Phase 7 is not part of this session"
}

function Judge-Sense([string] $Dir, $F) {
    $s = 'plan open question 2 (extra check, not D2 itself)'; $n = @($F.first).Count
    foreach ($r in $F.first) {
        $w = $r.Side; if ($r.Error) { Add-Row CTRL "$w controller answers" $s FAIL $r.Error; continue }
        Add-Row CTRL "$w controller answers" $s $(if ($r.CalibOk) { 'PASS' } else { 'FAIL' }) ("calibration (0x05): {0} and {1} bytes (64 expected), {2:N0} and {3:N0} ms, checksums {4}; battery about {5} %; before it: {6}" -f $r.CalibSize1, $r.CalibSize2, $r.CalibMs1, $r.CalibMs2, $(if ($r.CalibOk) { 'right' } else { 'WRONG' }), $r.BatteryPercent, $r.BeforeFull)
        foreach ($q in @(@('its own', $r.Own), @("after the driver's setting (0x08)", $r.Pc))) {
            Add-Row CTRL "$w controller: report rate, $($q[0])" $s $(if ($q[1].Reports -gt 0) { 'INFO' } else { 'FAIL' }) ("{0:N0} reports a second of {1} bytes (motion samples {2:N0}); apart {3:N1} ms typically, {4:N1} at most for 99 %, {5:N0} the longest; {6} missed, {7} damaged, {8} of another kind" -f $q[1].PerSecond, $q[1].Size, $q[1].ImuPerSecond, $q[1].GapP50, $q[1].GapP99, $q[1].GapMax, $q[1].Missed, $q[1].BadCrc, $q[1].OtherReports)
        }
        Add-Row CTRL "$w controller: feature write 0x08" $s $(if ($r.SetRateResult -lt 0) { 'FAIL' } elseif ($r.Pc.PerSecond -ge 100 -and $r.Pc.PerSecond -le 170) { 'PASS' } else { 'LOOK' }) ("returned {0} after {1:N0} ms; {2:N0} reports a second after it (about 133 is what it asks for)" -f $r.SetRateResult, $r.SetRateMs, $r.Pc.PerSecond)
        Add-Row CTRL "$w controller: output reports" $s $(if ($r.WriteFails -or -not $r.Writes) { 'FAIL' } elseif ($r.Echoes -ge $r.Writes / 2) { 'PASS' } else { 'LOOK' }) ("{0} writes, {1} failed, returned {2}; each took {3:N2} ms on average, {4:N2} ms for 95 %, {5:N1} ms at most; there and back {6:N0} ms on average, {7:N0} at most ({8} answered by the controller, half needed)" -f $r.Writes, $r.WriteFails, $r.WriteReturned, $r.WriteMean, $r.WriteP95, $r.WriteMax, $r.EchoMean, $r.EchoMax, $r.Echoes)
        Add-Row CTRL "$w controller: buzz" $s $(if ($F."buzz_$w" -eq 'yes') { if ($r.Writes -gt $r.WriteFails) { 'PASS' } else { 'LOOK' } } elseif ($F."buzz_$w" -eq 'no') { 'FAIL' } else { 'NOT-RUN' }) "felt by you: $($F."buzz_$w")"
        $a = @($F.again | Where-Object { $_.Side -eq $w })
        if (-not $a.Count) { Add-Row CTRL "$w controller: does 0x08 outlast switching off?" $s NOT-RUN ''; continue }
        if ($a[0].Error) { Add-Row CTRL "$w controller: does 0x08 outlast switching off?" $s LOOK $a[0].Error; continue }
        $own = $r.Own.PerSecond; $pc = $r.Pc.PerSecond; $now = $a[0].Own.PerSecond
        $v = if ([Math]::Abs($own - $pc) -lt 0.15 * [Math]::Max($own, $pc)) { 'cannot be told: the rate was the same before and after 0x08' } elseif ([Math]::Abs($now - $own) -lt [Math]::Abs($now - $pc)) { "no: it is back at its own rate" } else { 'YES: it kept the setting' }
        Add-Row CTRL "$w controller: does 0x08 outlast switching off?" $s $(if ($v -like 'YES*') { 'LOOK' } else { 'INFO' }) ("{0} ({1:N0} a second at first, {2:N0} after 0x08, {3:N0} after off and on)" -f $v, $own, $pc, $now)
    }
}

function Judge([string] $Dir) {
    $f = Get-Content -LiteralPath (Join-Path $Dir 'facts.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $script:noDevice = [bool]$f.dry_run; $log = Read-Log (Join-Path $Dir 'service.log')
    Write-Host ''
    if ($f.error) { Add-Row $f.step.ToUpper() 'the step ran to its end' '' FAIL $f.error }
    if ($f.others_started) { Add-Row $f.step 'another VR program started during the step' '' LOOK $f.others_started }
    switch ($f.step) {
        'controllers' { Judge-Sense $Dir $f }
        'd1' { Judge-D1 $Dir $log $f }
        'd2' { Judge-D2 $Dir $log $f }
        'd3a' { Judge-D3a $Dir $log $f }
        'd3b' { Judge-D3b $Dir $log $f }
        'd4' { Judge-D4 $Dir $log $f }
    }
    if ($f.step -ne 'controllers') { Judge-Common $f.step.Substring(0, 2).ToUpper() $log $f }
}
function Save-Rows([string] $Path) { $rows | Export-Csv -LiteralPath $Path -NoTypeInformation -Encoding UTF8 }

if ($PSCmdlet.ParameterSetName -eq 'Analyze') {
    $DryRun = $false; Judge ((Resolve-Path -LiteralPath $Analyze).ProviderPath); Save-Rows (Join-Path $Analyze 'results-again.csv')
    exit $(if (@($rows | Where-Object { $_.Status -eq 'FAIL' }).Count) { 1 } else { 0 })
}

# ---- where things are ----
$tools = Join-Path $PSScriptRoot '..\..\build_tools\out'
if ($BinDir -eq '') { $BinDir = Join-Path $tools 'win-main-install\bin' }
if (-not (Test-Path -LiteralPath $BinDir -PathType Container)) { Write-Host "No such folder: $BinDir (give -BinDir, the bin folder build-driver.ps1 -Install filled)"; exit 2 }
$BinDir = (Resolve-Path -LiteralPath $BinDir).ProviderPath

if ($StopService) {
    $all = @(Get-Process -Name 'monado-service' -ErrorAction SilentlyContinue | Where-Object { $_.Path -and (Split-Path $_.Path) -eq $BinDir })
    if (-not $all.Count) { Write-Host "No monado-service from $BinDir is running."; exit 0 }
    foreach ($p in $all) {
        [void]$p.Handle; [void](Send-Key $p.Id)
        if ($p.WaitForExit(60000)) { Write-Host "Ended cleanly (process $($p.Id))." } else { Write-Host "Process $($p.Id) does not react. End it in Task Manager, then switch the headset off and on."; exit 1 }
    }
    exit 0
}

if ($ClientExe -eq '') { $ClientExe = Join-Path $tools 'hello_xr\build\src\tests\hello_xr\hello_xr.exe' }
if ($ResultsDir -eq '') { $ResultsDir = Join-Path $tools "hardware-session-$(Get-Date -Format yyyyMMdd)$(if ($DryRun) { '-dry' })" }
$ResultsDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ResultsDir)
$voice = $null
if (-not $Quiet -and -not $DryRun) { try { Add-Type -AssemblyName System.Speech; $voice = New-Object System.Speech.Synthesis.SpeechSynthesizer } catch { } }

$dir = ''; $facts = @{}; $stacks = @{}; $broken = $false; $failure = ''
function New-Step([string] $Name, [string] $Folder = '') {
    if ($Folder -eq '') { $Folder = $Name }
    $d = Join-Path $ResultsDir $Folder; $i = 2; while (Test-Path -LiteralPath $d) { $d = Join-Path $ResultsDir "$Folder-$i"; $i++ }
    New-Item -ItemType Directory -Force -Path $d | Out-Null
    $script:dir = $d; $script:stacks = @{}
    $exe = Get-Item -LiteralPath (Join-Path $BinDir 'monado-service.exe')
    $script:facts = @{ step = $Name; dry_run = [bool]$DryRun; bin_dir = $BinDir; service_date = $exe.LastWriteTime.ToString('s'); date = (Get-Date).ToString('s'); interfaces = (Get-HeadsetInterfaces) -join ', ' }
}
function Save-Step { ConvertTo-Json $script:facts -Depth 6 | Set-Content -LiteralPath (Join-Path $script:dir 'facts.json') -Encoding UTF8 }

# Runs one step around the service: $Body gets it. Whatever happens, the service is ended the clean way and judged.
function Invoke-Step([hashtable] $Settings, [scriptblock] $Body, [scriptblock] $After = $null) {
    $svc = $null; $err = $null
    try {
        $svc = Start-Driver $Settings
        & $Body $svc
    } catch { $err = $_ } finally {
        if ($null -eq $svc -and $running.Count) { $svc = $running[$running.Count - 1] }
        if ($svc) {
            Save-Facts $svc
            $r = Stop-Service2 $svc.P; foreach ($k in $r.Keys) { $script:facts[$k] = $r[$k] }
            [void]$running.Remove($svc); Start-Sleep -Milliseconds 500
        }
        if ($err) { $script:facts['error'] = $err.ToString() }
        Save-Step
    }
    if ($svc -and $After) { & $After; Save-Step }
    if ($svc) { Judge $script:dir }
    if ($err) { throw $err }
    if ($script:broken) { throw 'the service did not end cleanly: switch the headset off and on, then run the remaining steps one by one' }
}

# ---- the steps ----
function Step-D1 {
    Ask-Ready @'
D1: the headset's USB connection (about 1 minute).
  - Plug the headset in, switch it on, leave both controllers OFF.
  - Then put it on (its screens stay dark) and look around slowly until the voice says it is done.
'@
    Assert-Ready $true 'off'; New-Step d1
    Invoke-Step @{ PSVR2_LOG = 'debug'; PSVR2_RECORD_FILE = (Join-Path $dir 'headset.csv') } {
        param($svc)
        Say 'Recording. Look around slowly.'
        [void](Wait-Watching $svc (40 * $TimeScale)); Say 'Done.'
    }
}
function Step-D3a {
    Ask-Ready @'
D3, first part: camera pictures (about 1 minute, two short recordings).
  - Controllers OFF, headset on your head, some light in the room. Hold your hands in front of you in the second one.
'@
    Assert-Ready $true 'off'; New-Step d3a 'd3a-full'; $facts['part'] = 'full'
    Invoke-Step @{ PSVR2_RECORD_CAMERA = (Join-Path $dir 'cameras.pv2c'); PSVR2_RECORD_CAMERA_HZ = '1'; PSVR2_RECORD_IMAGES = $dir } {
        param($svc)
        Say 'First recording. Look around.'; [void](Wait-Watching $svc (12 * $TimeScale))
    } { Show-Picture 'bottom-pair.png' 'Does the picture that opened show your room, twice (left and right camera)?' }
    New-Step d3a 'd3a-four'; $facts['part'] = 'four'
    # Every transfer: with a rate limit the bottom and top pairs, which take turns, can end up as only one of the two.
    Invoke-Step @{ PSVR2_HAND_TRACKING = 'true'; MERCURY_LOG = 'info'; PSVR2_RECORD_CAMERA = (Join-Path $dir 'cameras.pv2c'); PSVR2_RECORD_CAMERA_HZ = '0' } {
        param($svc)
        Say 'Second recording. Look around.'; [void](Wait-Watching $svc (15 * $TimeScale)); Say 'Done. Take the headset off for a moment and look at the screen.'
    } { Show-Picture 'four-cameras.png' 'Does it show four pictures of your room (top cameras above, bottom cameras below)?' }
}
# Makes the picture before the step is judged, so that the answer can be part of it.
function Show-Picture([string] $Name, [string] $Question) {
    $png = Join-Path $script:dir $Name
    try {
        if ($Name -eq 'four-cameras.png') { [void][HwPictures]::Read((Join-Path $script:dir 'cameras.pv2c'), $png) }
        else { $a = @(Get-ChildItem -LiteralPath $script:dir -Filter 'cam0-*.pgm' | Sort-Object Name)[-1].FullName; $null = [HwPictures]::Pair($a, ($a -replace 'cam0-', 'cam1-'), $png) }
    } catch { }
    if (Test-Path -LiteralPath $png) { if (-not $DryRun) { Invoke-Item -LiteralPath $png }; $script:facts['answer'] = Ask-YesNo $Question } else { $script:facts['answer'] = 'no picture' }
}
function Step-D4 {
    Ask-Ready @'
D4: hand tracking (2 to 4 minutes).
  - Controllers OFF, headset on your head. When the voice says so, hold both hands up in front of you, open them,
    make fists, pinch, turn them.
'@
    Assert-Ready $true 'off'; New-Step d4
    Invoke-Step @{ PSVR2_HAND_TRACKING = 'true'; PSVR2_HT_LOG = 'info'; PSVR2_HT_DIAG = '1'; PSVR2_HT_DIAG_DIR = ($dir -replace '\\', '/'); PSVR2_HT_DIAG_ALL = '1'; MERCURY_LOG = 'info'
        PSVR2_RECORD_CAMERA = (Join-Path $dir 'cameras.pv2c'); PSVR2_RECORD_CAMERA_HZ = '0'; PSVR2_RECORD_CAMERA_SECONDS = '20' } {
        param($svc)
        Say 'Starting. Look straight ahead.'
        [void](Wait-Watching $svc (30 * $TimeScale) { (Read-Log $svc.Log) -match 'Hand tracking running' })
        # The driver first measures which way the top cameras look, once, and saves it: until then it finds hands with the bottom ones only.
        Say 'Look around the room slowly, at things a few metres away.'
        [void](Wait-Watching $svc (120 * $TimeScale) { (Read-Log $svc.Log) -match 'gestures read with the top cameras too' } 'the top cameras are being measured')
        $script:facts['hands_from'] = [HwProc]::Now
        Say 'Hold both hands up in front of you. Open them, close them, pinch.'; [void](Wait-Watching $svc (60 * $TimeScale)); Say 'Done. Hands down.'
    }
}
function Step-D2 {
    Ask-Ready @'
D2: the controllers with the headset (about 5 minutes).
  - Switch both controllers ON (PS button) and wait until their lights stay on.
  - Put the headset on and hold a controller in each hand, in front of you. The voice tells you what to do.
'@
    Assert-Ready $true 'on'; New-Step d2
    Invoke-Step @{ PSVR2_LOG = 'debug'; PSSENSE_LOG = 'debug'; CONSTELLATION_TRACKER_LOG = 'info'; T_LED_SYNC_REFINEMENT_LOG = 'info'
        PSVR2_RECORD_FILE = (Join-Path $dir 'headset.csv'); PSSENSE_RECORD_FILE = (Join-Path $dir 'sense') } {
        param($svc)
        $own = Join-Path $script:dir 'openxr_monado.json'
        [IO.File]::WriteAllText($own, (@{ file_format_version = '1.0.0'; runtime = @{ name = 'Monado'; library_path = (Join-Path $BinDir 'openxr_monado.dll') } } | ConvertTo-Json), (New-Object Text.UTF8Encoding($false)))
        $cenv = @{ XR_RUNTIME_JSON = $own }
        foreach ($key in 'HKLM:\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit', 'HKCU:\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit') {
            if (Test-Path $key) { foreach ($file in (Get-Item $key).Property) { $layer = try { (Get-Content -LiteralPath $file -Raw | ConvertFrom-Json).api_layer } catch { $null }; if ($layer.disable_environment) { $cenv[$layer.disable_environment] = '1' } } }
        }
        $client = [HwProc]::Start($ClientExe, '-g Vulkan2', (Split-Path $ClientExe), (Join-Path $script:dir 'client.log'), (New-ChildEnv $cenv), $true) # hello_xr ends when it reads a key, or finds its input closed
        try {
            Say 'Move both controllers slowly in front of you.'; if (-not (Wait-Watching $svc (100 * $TimeScale))) { return }
            foreach ($side in 'left', 'right') {
                Say "Squeeze the grip of the $side controller, a few times."; $script:facts["squeeze_from_$side"] = [HwProc]::Now; if (-not (Wait-Watching $svc (10 * $TimeScale))) { return }
                Say 'Let go.'; if (-not (Wait-Watching $svc (6 * $TimeScale))) { return }; $script:facts["squeeze_to_$side"] = [HwProc]::Now # the driver counts every 5 s
            }
            foreach ($side in 'right', 'left') {
                Say "Switch the $side controller off: hold its PS button until its light goes out."
                [void](Wait-Watching $svc (60 * $TimeScale) { -not (Test-Sense $side) }); if (Test-Sense $side) { Say "The $side controller is still on. Going on."; continue }
                Start-Sleep -Seconds 3; Say "Now switch the $side controller on again."
                [void](Wait-Watching $svc (60 * $TimeScale) { Test-Sense $side }); if (Test-Sense $side) { $script:facts["on_again_$side"] = [HwProc]::Now; $script:facts["on_again_ns_$side"] = [HwProc]::DriverNs; [void](Wait-Watching $svc (8 * $TimeScale)) }
            }
            Say 'Once more, move both controllers slowly in front of you.'; [void](Wait-Watching $svc (70 * $TimeScale)); Say 'Done.'
        } finally {
            $script:facts['client_ran'] = -not $client.P.HasExited
            if ($client.P.HasExited) { Write-Host '  The OpenXR test app had already ended: see client.log' -ForegroundColor Red } else { $client.P.StandardInput.WriteLine(); if (-not $client.P.WaitForExit(15000)) { $client.P.Kill() } }
            $script:facts['client_exit'] = $client.P.ExitCode
        }
    } { foreach ($side in 'left', 'right') { $script:facts["buzz_$side"] = Ask-YesNo "Did the $side controller buzz when you squeezed its grip?" } }
}
function Step-D3b {
    Ask-Ready @"
D3, second part: the long run ($LongMinutes minutes).
  - Wear the headset the whole time; move around now and then. Taken off, it stops sending. Such a pause isn't lost:
    the run goes on until $LongMinutes minutes are covered, but ends after $($LongMinutes * $longLimit) minutes in any case.
  - Don't start SteamVR or the PlayStation VR2 app, don't unplug anything. Controllers on or off, as you like.
"@
    Assert-Ready $true 'any'; New-Step d3b
    Invoke-Step @{ PSVR2_RECORD_FILE = (Join-Path $dir 'headset.csv') } {
        param($svc)
        Say 'Put the headset on.'
        $flows = { $t = Read-Log $svc.Log; $t -match 'first head-tracking \(SLAM\) pose' -and $t -match 'Four cameras:' }
        [void](Wait-Watching $svc (180 * $TimeScale) $flows 'waiting for head poses and pictures')
        if (-not $DryRun -and -not (& $flows)) { Say 'Nothing arrives from the cameras. Stopping.'; return }
        $follow = $null; if (-not $DryRun) { $follow = New-Object HwFollow (Join-Path $script:dir 'headset.csv') }
        $from = [HwProc]::Now; $script:facts['from_clock'] = $from; $script:facts['from_ns'] = [HwProc]::DriverNs
        Say 'The long run has started. Move around now and then, and keep the headset on.'
        if ($DryRun) { [void](Wait-Watching $svc ($LongMinutes * 60)); return }
        $follow.Begin($script:facts['from_ns']); $limit = $LongMinutes * $longLimit * 60; $script:warned = 0; $script:pausesSaid = 0; $script:nextLook = 0; $script:ending = ''
        try {
            [void](Wait-Watching $svc $limit {
                $follow.Poll(); $now = [HwProc]::DriverNs
                while ($script:pausesSaid -lt $follow.Pauses.Count) { $x = $follow.Pauses[$script:pausesSaid++]; Write-Host ("  head poses paused for {0:N1} s; that time is added at the end" -f $x[1]) -ForegroundColor Yellow }
                if (($now - $follow.LastS) / 1e9 -gt 5 -and $follow.LastS -ne $script:warned) { $script:warned = $follow.LastS; Say 'No head tracking. Is the headset on your head? The time stands still.' }
                if (($now - $follow.LastI) / 1e9 -gt 5) { $script:ending = 'the motion samples stopped'; return $true }
                if ([HwProc]::Now -lt $script:nextLook) { return $false }
                $script:nextLook = [HwProc]::Now + 5; $log = Read-Log $svc.Log
                if (@(Get-Resets $log).Count) { $script:ending = 'the headset was reset or a stream stopped'; return $true }
                $done = (Get-Coverage $log $follow.Pauses $from ([HwProc]::Now)).Covered; Write-Progress -Activity 'Long run' -Status ('{0:N1} of {1} minutes covered' -f ($done / 60), $LongMinutes) -PercentComplete ([Math]::Min(100, 100 * $done / ($LongMinutes * 60)))
                return $done -ge $LongMinutes * 60 + 1
            })
        } finally { $follow.Dispose(); Write-Progress -Activity 'Long run' -Completed }
        if ($script:ending) { $script:facts['ending'] = $script:ending; Say "Stopped early: $($script:ending)." } else { Say 'The long run is over. Thank you.' }
    }
}
function Step-Controllers {
    if ($HidApi -eq '') { if ($DryRun) { throw 'A dry run of this step needs -HidApi with a stand-in: it never uses the real one.' }; $script:HidApi = Join-Path $BinDir 'hidapi.dll' }
    Ask-Ready @'
Short check with only the controllers (about 3 minutes). The headset stays unplugged.
  - Switch both controllers ON (PS button), wait until their lights stay on, take them in your hands.
  - Halfway through, both buzz for half a second.
'@
    Assert-Ready $false 'on'; New-Step controllers; [HwSense]::Load((Resolve-Path -LiteralPath $HidApi).ProviderPath); $sec = 10 * $TimeScale
    Say 'Measuring. Keep the controllers in your hands.'
    $facts['first'] = [HwSense]::Both($sec, $false); Save-Step
    foreach ($side in 'left', 'right') { $facts["buzz_$side"] = Ask-YesNo "Did the $side controller buzz?" }
    if (@($facts['first'] | Where-Object { $_.Error }).Count -eq 0) {
        Ask-Ready @'
Does the report rate setting outlast switching off?
  - Switch both controllers OFF (hold PS until the light goes out), wait 5 seconds, switch both ON again.
'@
        Assert-Ready $false 'on'; Say 'Measuring again.'; $facts['again'] = [HwSense]::Both($sec, $true)
    }
    Save-Step; Judge $dir
}

$steps = switch ($Stage) { 'headset' { 'D1', 'D3a', 'D4', 'D2', 'D3b' } 'd3' { 'D3a', 'D3b' } 'check' { @() } default { $Stage } }
$code = 0; $finished = $false
try {
    New-Item -ItemType Directory -Force -Path $ResultsDir | Out-Null
    [HwNative]::KeepAwake($true)
    if ($Stage -eq 'check') {
        $h = Test-Headset; $l = Test-Sense left; $r = Test-Sense right
        Write-Host "Service: $BinDir ($((Get-Item -LiteralPath (Join-Path $BinDir 'monado-service.exe')).LastWriteTime))"
        Write-Host "Headset on USB: $h$(if ($h) { ", interfaces $((Get-HeadsetInterfaces) -join ', ')" }); controllers connected: left $l, right $r"
        Assert-Ready $h 'any'; Write-Host 'Ready.' -ForegroundColor Green
    }
    foreach ($x in $steps) {
        & "Step-$x"
        if ($x -eq 'D1' -and $steps.Count -gt 1) {
            $f = @($rows | Where-Object { $_.Step -eq 'D1' -and $_.Status -eq 'FAIL' })
            if ($f.Count) {
                throw @"
D1 failed ($(($f | ForEach-Object { $_.Criterion }) -join '; ')). The other steps build on it, so they are not run.
  1. Switch the headset off and on, plugged straight into the PC. Close SteamVR, Steam and the PlayStation VR2 app.
  2. Run D1 alone:  -Stage d1     When it has no FAIL, start again with -Stage headset.
  3. If it fails again, leave it there and pass on this folder: $dir
     (interfaces that can't be claimed or set: winusb-binding.md)
"@
            }
        }
    }
    $finished = $true
} catch {
    $finished = $true; $failure = $_.ToString(); $code = 2; Write-Host ''; Write-Host "Stopped: $failure" -ForegroundColor Red
} finally {
    # Ctrl+C lands here too, without having finished.
    foreach ($p in @($running)) { if (-not $p.P.HasExited) { Write-Host 'Ending the service...'; [void](Stop-Service2 $p.P) } }
    [HwNative]::KeepAwake($false)
    if ($rows.Count) { Save-Rows (Join-Path $ResultsDir "results-$Stage-$(Get-Date -Format HHmmss).csv") }
    if (-not $finished) {
        Write-Host ''
        if ($broken) { Write-Host 'Interrupted. The service did NOT stop cleanly: switch the headset off and on.' -ForegroundColor Red }
        else { Write-Host 'Interrupted. Everything was stopped cleanly; the headset can be used again. This step does not count.' -ForegroundColor Yellow }
        [Console]::Out.Flush(); [Environment]::Exit(130)
    }
}
if ($rows.Count) {
    Write-Host ''
    Write-Host (($rows | Group-Object Status | Sort-Object Name | ForEach-Object { "$($_.Count) $($_.Name)" }) -join ', ')
    Write-Host "Everything is in $ResultsDir"
    if ($code -eq 0 -and @($rows | Where-Object { $_.Status -eq 'FAIL' }).Count) { $code = 1 }
}
exit $code
