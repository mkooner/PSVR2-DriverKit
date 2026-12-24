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

Exit code: 0 = no FAIL, 1 = at least one FAIL, 2 = could not run.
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
    public int SMinutes, IMinutes; // minutes since the first line with at least one record a second
    public string Letters = "";
    static bool Num(string[] f, int from) {
        double d; for (int i = from; i < f.Length; i++) if (!double.TryParse(f[i], NumberStyles.Float, CultureInfo.InvariantCulture, out d) || double.IsNaN(d) || double.IsInfinity(d)) return false;
        return true;
    }
    // PSVR2_RECORD_FILE: I = motion sensor, S = head pose, C = camera 0 pose; D, H, L, V are extra lines (psvr2.c).
    public static HwCsv Headset(string path) {
        var r = new HwCsv(); var seen = new SortedDictionary<char, long>(); var sm = new Dictionary<int, int>(); var im = new Dictionary<int, int>();
        long i0 = 0, il = 0, s0 = 0, sl = 0, t0 = 0;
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
                        long t = long.Parse(p[1], CultureInfo.InvariantCulture); if (t0 == 0) t0 = t;
                        int m = (int)((t - t0) / 60000000000L); var d = k == 'I' ? im : sm; int c; d.TryGetValue(m, out c); d[m] = c + 1;
                        if (k == 'I') { if (i0 == 0) i0 = t; else r.LongestGapI = Math.Max(r.LongestGapI, (t - il) / 1e9); il = t; }
                        else {
                            if (s0 == 0) s0 = t; else r.LongestGapS = Math.Max(r.LongestGapS, (t - sl) / 1e9); sl = t;
                            for (int a = 0; a < 3; a++) { double v = double.Parse(p[3 + a], CultureInfo.InvariantCulture); r.Low[a] = Math.Min(r.Low[a], v); r.High[a] = Math.Max(r.High[a], v); }
                        }
                    }
                } else ok = "DHLV".IndexOf(k) >= 0;
                if (!ok && next != null) { r.Bad++; if (r.FirstBad == "") r.FirstBad = line.Length > 120 ? line.Substring(0, 120) : line; } // the last line may be cut off
                else if (k == 'I') r.I++; else if (k == 'S') r.S++; else if (k == 'C') r.C++; else r.Other++;
            }
        }
        r.ISeconds = (il - i0) / 1e9; r.SSeconds = (sl - s0) / 1e9;
        foreach (var e in sm) if (e.Value >= 60) r.SMinutes++;
        foreach (var e in im) if (e.Value >= 60) r.IMinutes++;
        foreach (var e in seen) r.Letters += (r.Letters == "" ? "" : ", ") + e.Key + " " + e.Value;
        return r;
    }
    // PSSENSE_RECORD_FILE: 12 numbers a line, times in ns; '#' lines are notes.
    public static HwCsv Sense(string path) {
        var r = new HwCsv(); long t0 = 0, tl = 0;
        using (var f = new StreamReader(new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))) {
            string line, next = f.ReadLine();
            while ((line = next) != null) {
                next = f.ReadLine(); if (line.Length == 0 || line[0] == '#') continue;
                var p = line.Split(',');
                if (p.Length != 12 || !Num(p, 0)) { if (next != null) { r.Bad++; if (r.FirstBad == "") r.FirstBad = line; } continue; }
                long t = long.Parse(p[1], CultureInfo.InvariantCulture); // the controller's own clock
                if (r.I++ == 0) t0 = t; else r.LongestGapI = Math.Max(r.LongestGapI, (t - tl) / 1e9);
                tl = t;
            }
        }
        r.ISeconds = (tl - t0) / 1e9; return r;
    }
}

public class HwPictures {
    public long Transfers, Bottom, Top, Full, OtherSize, Dropped; public double Seconds; public bool Cut; public string Png = ""; public string Contrast = "";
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
        var r = new HwPictures(); byte[] bottom = null, top = null; ulong first = 0, last = 0;
        using (var f = new BinaryReader(new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1 << 20))) {
            long size = f.BaseStream.Length;
            if (size < 8 || Encoding.ASCII.GetString(f.ReadBytes(4)) != "PV2C" || f.ReadUInt32() != 1) throw new InvalidDataException("not a camera recording: " + path);
            while (f.BaseStream.Position + 16 <= size) {
                ulong t = f.ReadUInt64(); uint len = f.ReadUInt32(); r.Dropped += f.ReadUInt32();
                if (f.BaseStream.Position + len > size) { r.Cut = true; break; }
                if (first == 0) first = t; last = t; r.Transfers++;
                if (len == 819456) {
                    var head = f.ReadBytes(256); bool isTop = (head[16] & 1) != 0; if (isTop) r.Top++; else r.Bottom++;
                    if (f.BaseStream.Position > size * 2 / 3 && (isTop ? top : bottom) == null) { var b = f.ReadBytes(819200); if (isTop) top = b; else bottom = b; }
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
            r.Png = png;
            r.Contrast = string.Format(CultureInfo.InvariantCulture, "top left {0:F1}, top right {1:F1}, bottom left {2:F1}, bottom right {3:F1}", Spread(top, 0, 1280, 640, 640), Spread(top, 640, 1280, 640, 640), Spread(bottom, 0, 1280, 640, 640), Spread(bottom, 640, 1280, 640, 640));
        }
        return r;
    }
    // Two of the driver's PGM files (PSVR2_RECORD_IMAGES) side by side; returns their contrast.
    public static string Pair(string a, string b, string png) {
        string c = ""; var paths = new[] { a, b };
        Bitmap m = null;
        for (int i = 0; i < 2; i++) {
            var d = File.ReadAllBytes(paths[i]); var h = Encoding.ASCII.GetString(d, 0, 32).Split(new[] { '\n' }, 4); var s = h[1].Split(' ');
            int w = int.Parse(s[0]), hh = int.Parse(s[1]), off = h[0].Length + h[1].Length + h[2].Length + 3;
            if (h[0] != "P5" || d.Length != off + w * hh) throw new InvalidDataException("not a whole picture: " + paths[i]);
            if (m == null) m = new Bitmap(w * 2, hh, PixelFormat.Format24bppRgb);
            Put(m, i * w, 0, d, off, w, w, hh); c += (i == 0 ? "left " : ", right ") + Spread(d, off, w, w, hh).ToString("F1", CultureInfo.InvariantCulture);
        }
        m.Save(png, ImageFormat.Png); m.Dispose(); return c;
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
    Add-Row $Step $Criterion $Source $(if ($noDevice) { 'DRY' } elseif ($Ok) { 'PASS' } else { 'FAIL' }) $Evidence
}

# ---- what is connected and running (opens no device) ----
function Get-HeadsetInterfaces { return @([HwNative]::Present('USB') | Where-Object { $_ -match "$headsetId&MI_([0-9A-F]{2})" } | ForEach-Object { [regex]::Match($_, 'MI_([0-9A-F]{2})').Groups[1].Value } | Sort-Object -Unique) }
function Test-Headset { return @([HwNative]::Present('USB') | Where-Object { $_ -match $headsetId }).Count -gt 0 }
function Test-Sense([string] $Side) { return @([HwNative]::Present('HID') | Where-Object { $_ -match "(PID&|PID_)$($sensePid[$Side])" }).Count -gt 0 }
function Get-Blockers { return @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -match '^(vrserver|vrmonitor|vrcompositor|vrdashboard|vrstartup|vrwebhelper|vrprismhost|steamtours|steamvr_room_setup|PlayStationVR2App|psvr2_overlay|psvr2_dialog|PlayAreaSetup.*)$' } | ForEach-Object { $_.ProcessName } | Sort-Object -Unique) }

# Returns the problems that forbid the stage. $Controllers: on, off or any.
function Test-Ready([bool] $NeedHeadset, [string] $Controllers) {
    $bad = @()
    if (([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        $bad += 'This window runs as administrator. Use a normal one: as administrator the service would take the realtime priority class.'
    }
    $run = Get-Blockers
    if ($run.Count) { $bad += "Close SteamVR and the PlayStation VR2 app first (only one program can use the headset). Running: $($run -join ', ')" }
    if (Get-Process -Name 'monado-service' -ErrorAction SilentlyContinue) { $bad += 'A monado-service is already running. If it was left over from this script: hardware-session.ps1 -StopService' }
    foreach ($f in 'monado-service.exe', 'hidapi.dll', 'libusb-1.0.dll', 'onnxruntime.dll', 'openxr_monado.dll') { if (-not (Test-Path -LiteralPath (Join-Path $BinDir $f))) { $bad += "Missing: $(Join-Path $BinDir $f). Run build-driver.ps1 -Install." } }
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
    if ($DryRun) { $base['SIMULATED_ENABLE'] = 'true'; $base['SIMULATED_LEFT'] = 'wmr'; $base['SIMULATED_RIGHT'] = 'wmr' }
    $base.GetEnumerator() | Sort-Object Name | ForEach-Object { "$($_.Name)=$($_.Value)" } | Set-Content -LiteralPath (Join-Path $dir 'settings.txt') -Encoding UTF8
    $s = [HwProc]::Start((Join-Path $BinDir 'monado-service.exe'), '', $BinDir, (Join-Path $dir 'service.log'), (New-ChildEnv $base), $false)
    [void]$running.Add($s); $script:facts['started'] = [HwProc]::Now
    $limit = [HwProc]::Now + 60
    while ([HwProc]::Now -lt $limit -and -not $s.P.HasExited) { if ((Read-Log $s.Log) -match 'Result: XRT_') { break }; Start-Sleep -Milliseconds 200 }
    if ($s.P.HasExited) { throw "the service ended while starting, exit code $(Format-Rc $s.P.ExitCode); see $($s.Log)" }
    if (-not $DryRun -and (Read-Log $s.Log) -notmatch 'startup: headset: driver created') { throw "the service did not open the headset: $(Get-Line (Read-Log $s.Log) 'Failed to|device creation failed'); see $($s.Log)" }
    return $s
}
# Waits, watching the service. $Until: ends early when it returns true. Returns whether the service is still there.
function Wait-Watching($Svc, [double] $Seconds, [scriptblock] $Until = $null, [string] $What = '') {
    $end = [HwProc]::Now + $Seconds; $nextLine = [HwProc]::Now + 15; $nextStack = 0
    while ([HwProc]::Now -lt $end) {
        if ($Svc.P.HasExited) { Write-Host "  The service ended by itself, exit code $(Format-Rc $Svc.P.ExitCode)" -ForegroundColor Red; return $false }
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
    $script:facts['ran_seconds'] = [HwProc]::Now - $script:facts['started']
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
    $s = 'runbook D1; plan I Phase 4'
    Add-Test D1 'the headset enumerates' $s ($Log -match 'Device scan: .*0cde PS VR2 headset \(USB\)' -and $Log -match 'Selected psvr2 because it was certain') "$(Get-Line $Log 'Device scan: \d+'); interfaces on WinUSB: $($F.interfaces)"
    $opened = $Log -match 'startup: headset: driver created' -and $Log -notmatch 'Failed to (open|init) USB'
    Add-Test D1 'seven interfaces are claimed' $s ($opened -and $Log -notmatch 'Failed to claim USB') $(if ($Log -match 'Failed to claim USB') { Get-Line $Log 'Failed to claim USB' } else { "no claim failed (the driver stops at the first that does); at the end: $(Get-Line $Log 'every interface released|letting go')" })
    Add-Test D1 'alternate settings are set (status 1, the others 0)' $s ($opened -and $Log -notmatch 'Failed to set USB') $(if ($Log -match 'Failed to set USB') { Get-Line $Log 'Failed to set USB' } else { 'none refused' })
    $ok = $Log -match 'Headset has firmware version of' -and $Log -match 'Lens calibration \(0x8f\): version' -and $Log -match "Sent Sony's LED detector settings \(0x14 ok, 0x09 ok\)" -and $Log -notmatch 'Failed to (get|send) report id'
    Add-Test D1 'vendor control requests go there and back' $s $ok "read: $(Get-Line $Log 'Headset has firmware'), $(Get-Line $Log 'Lens calibration'); written: $(Get-Line $Log 'Sent Sony'); seen in the headset's own data: $(Get-Line $Log 'LED detector settings (NOT )?applied') $(Get-Line $Log 'Failed to (get|send) report id')"
    $m = [regex]::Match($Log, 'stopping the streams \((\d+) status reports, calibration (\w+), camera (\w+), SLAM (\w+)\)')
    Add-Test D1 'status reports arrive (endpoint 8)' $s ($m.Success -and [int]$m.Groups[1].Value -ge 20) $(if ($m.Success) { "$($m.Groups[1].Value) reports" } else { 'the driver gave no count' })
    $file = Join-Path $Dir 'headset.csv'; $c = $null; if (Test-Path -LiteralPath $file) { $c = [HwCsv]::Headset($file) }
    Add-Test D1 'SLAM records arrive (endpoint 3)' $s ($c -and $c.S -gt 0 -and $c.I -gt 0) $(if ($c) { '{0} head poses ({1:N1} a second), {2} motion samples ({3:N0} a second, about 2000 expected)' -f $c.S, $(if ($c.SSeconds) { $c.S / $c.SSeconds } else { 0 }), $c.I, $(if ($c.ISeconds) { $c.I / $c.ISeconds } else { 0 }) } else { 'no recording' })
    Add-Test D1 'the recording has the Linux format (I, S and C lines)' $s ($c -and $c.Bad -eq 0 -and $c.I -gt 0 -and $c.S -gt 0 -and $c.C -gt 0) $(if ($c) { "lines: $($c.Letters); wrong: $($c.Bad) $($c.FirstBad). Checked against the format in psvr2.c, not against a file from Linux" } else { 'no recording' })
    Add-Row D1 'calibration' '' INFO "$(Get-Line $Log 'headset: calibration block'); $(Get-Line $Log 'Saved the headset|Couldn.t save the calibration')"
    $r = @(Get-Resets $Log); Add-Row D1 'restarts or resets of the USB streams' '' $(if ($r.Count) { 'LOOK' } else { 'INFO' }) $(if ($r.Count) { "$($r.Count): $($r[0])" } else { 'none' })
}

function Judge-D3a([string] $Dir, [string] $Log, $F) {
    $s = 'runbook D3; plan I Phase 5'
    if ($F.part -eq 'full') {
        $g = @(Get-ChildItem -LiteralPath $Dir -Filter 'cam*.pgm' | Sort-Object Name); $a = @($g | Where-Object { $_.Name -like 'cam0-*' }); $c = ''
        if ($a.Count) { $l = $a[-1].FullName; $c = [HwPictures]::Pair($l, ($l -replace 'cam0-', 'cam1-'), (Join-Path $Dir 'bottom-pair.png')) }
        Add-Test D3 'compressed camera pictures decode (bcdec, the bottom pair at full size)' $s ($a.Count -gt 0 -and $F.answer -ne 'no') "$($a.Count) pairs decoded by the driver, contrast $c; real pictures according to you: $($F.answer); $(Join-Path $Dir 'bottom-pair.png')"
        return
    }
    $file = Join-Path $Dir 'cameras.pv2c'; $p = $null; if (Test-Path -LiteralPath $file) { $p = [HwPictures]::Read($file, (Join-Path $Dir 'four-cameras.png')) }
    Add-Test D3 'all four cameras deliver pictures' $s ($p -and $p.Bottom -gt 0 -and $p.Top -gt 0 -and $p.Png -ne '' -and $F.answer -ne 'no') $(if ($p) { '{0} bottom and {1} top pairs in {2:N1} s, {3} left out by the recorder, contrast {4}; real pictures according to you: {5}; {6}' -f $p.Bottom, $p.Top, $p.Seconds, $p.Dropped, $p.Contrast, $F.answer, $p.Png } else { 'no recording' })
}

function Judge-D3b([string] $Dir, [string] $Log, $F) {
    $s = 'runbook D1 and D3; plan I Phase 5; supp 6.5 step 5'
    $m = [regex]::Match($Log, 'stopping the streams \((\d+) status reports, calibration (\w+), camera (\w+), SLAM (\w+)\)')
    $dead = Get-Count $Log 'USB stream stopped:|Could not (submit|alloc) USB|had already stopped'
    Add-Test D3 'all seven streams run' $s ($Log -match 'startup: headset: USB streams started' -and $dead -eq 0 -and $m.Success -and $m.Value -notmatch ' no\b') "$(Get-Line $Log 'stopping the streams'); $dead stopped early. The relocalizer and gaze streams are open but send nothing unless asked to, so for those this shows only that they stayed open"
    $q = [regex]::Matches($Log, 'Four cameras: (\d+) bottom and (\d+) top pairs; (\d+) and (\d+) without'); $lo = 0; $hi = 0; foreach ($x in $q) { $lo += [int]$x.Groups[1].Value; $hi += [int]$x.Groups[2].Value }
    Add-Test D3 'four cameras during the long run' $s ($lo -gt 0 -and $hi -gt 0) "$lo bottom and $hi top pairs counted; $(Get-Line $Log 'Four cameras:' -Last)"
    $file = Join-Path $Dir 'headset.csv'; $c = $null; if (Test-Path -LiteralPath $file) { $c = [HwCsv]::Headset($file) }
    $snap = [regex]::Matches($Log, 'Headset tracking \(\d+ s\): ([\d.]+) positions a second'); $filter = $Log -match 'Head position: (accelerometer-aided|SLAM only)'
    Add-Test D3 'head pose with the pose filter' $s ($c -and $c.S -gt 0 -and $Log -match 'first head-tracking \(SLAM\) pose' -and $filter) $(if ($c -and $c.S) { 'moved within {0:N2} x {1:N2} x {2:N2} m; {3} poses, longest gap {4:N1} s; {5}' -f ($c.High[0] - $c.Low[0]), ($c.High[1] - $c.Low[1]), ($c.High[2] - $c.Low[2]), $c.S, $c.LongestGapS, (Get-Line $Log 'Headset tracking \(\d+ s\)' -Last) } else { 'no head poses' })
    $r = @(Get-Resets $Log); $min = [double]$F.ran_seconds / 60
    $ev = '{0:N1} min; {1}' -f $min, $(if ($r.Count) { "$($r.Count) resets, restarts or stopped streams, first: $($r[0])" } else { 'no reset, restart or stopped stream' })
    if ($noDevice) { Add-Row D3 "no watchdog reset in $planMinutes minutes" $s DRY $ev }
    elseif ($r.Count -or $F.ended_early) { Add-Row D3 "no watchdog reset in $planMinutes minutes" $s FAIL $ev }
    elseif ($min -lt $planMinutes) { Add-Row D3 "no watchdog reset in $planMinutes minutes" $s SHORT $ev }
    else { Add-Row D3 "no watchdog reset in $planMinutes minutes" $s PASS $ev }
    if ($c) { Add-Row D3 'how much of that time the headset sent data' '' $(if ($noDevice -or $c.SMinutes -ge [Math]::Floor($min) - 1) { 'INFO' } else { 'LOOK' }) "head poses in $($c.SMinutes) of $([Math]::Ceiling($min)) minutes, motion samples in $($c.IMinutes); it sends pictures and poses only while it thinks it is worn" }
    Add-Row D3 'service memory and CPU' '' INFO "$($F.memory_mb) MB at the end, $($F.cpu_cores) cores on average"
}

function Judge-D2([string] $Dir, [string] $Log, $F) {
    $s = 'runbook D2; plan I Phase 6'
    # The tracker numbers its devices in the order they are added: left, right (target_builder_psvr2.c).
    foreach ($i in 0, 1) {
        $side = ('left', 'right')[$i]; $L = ('L', 'R')[$i]; $file = Join-Path $Dir "sense-$L.csv"; $c = $null; if (Test-Path -LiteralPath $file) { $c = [HwCsv]::Sense($file) }
        $calib = $Log -match "startup: $side controller: calibration read"
        Add-Test D2 "$side controller: motion sensor" $s ($calib -and $c -and $c.I -gt 0 -and $c.Bad -eq 0) $(if ($c) { "$(Get-Line $Log "$side controller: calibration read"); $($c.I) samples, $([Math]::Round($(if ($c.ISeconds) { $c.I / $c.ISeconds } else { 0 }))) a second (the driver asks for about 133; the protocol's ceiling is about 1000), longest gap $([Math]::Round($c.LongestGapI * 1000)) ms; $(Get-Line $Log "\[$side\] Motion sensor" -Last)" } else { "no recording; $(Get-Line $Log 'calibration')" })
        $j = @([regex]::Matches($Log, "Joint tracker: device $i found in ([\d.]+) % of (\d+) exposures, (\d+) losses") | ForEach-Object { [double]::Parse($_.Groups[1].Value, $inv) }); $best = if ($j.Count) { ($j | Measure-Object -Maximum).Maximum } else { 0 }
        $acc = 0; foreach ($x in [regex]::Matches($Log, "Tracker report device ${i}: .*?accepted (\d+)")) { $acc += [int]$x.Groups[1].Value }
        $st = if ($noDevice) { 'DRY' } elseif ($best -ge 50) { 'PASS' } elseif ($best -gt 0 -or $acc -gt 0) { 'LOOK' } else { 'FAIL' }
        Add-Row D2 "$side controller: found by the cameras (constellation)" $s $st "found in $($j -join ', ') % of the exposures, minute by minute; $acc poses accepted. The plan gives no number: PASS here means at least 50 % in one minute"
        $done = $Log -match "\[$side\] controller: LED timing found|\[$side\] Count calibration done|\[$side\] Entering STABLE"; $slip = Get-Count $Log "\[$side\] LED timing slipped"; $relatch = Get-Count $Log "\[$side\] Count calibration: LEDs visible when always on"
        $st = if ($noDevice) { 'DRY' } elseif (-not $done) { 'FAIL' } elseif ($slip + $relatch -eq 0) { 'PASS' } else { 'LOOK' }
        Add-Row D2 "$side controller: LED sync stable" $s $st "$(Get-Line $Log "\[$side\] (Count calibration done|Entering STABLE)"); slipped $slip times, started over $relatch times"
        $h = 0; foreach ($x in [regex]::Matches($Log, 'haptics (\d+),')) { $h += [int]$x.Groups[1].Value }
        $ans = $F."buzz_$side"
        Add-Row D2 "$side controller: haptics" $s $(if ($noDevice) { 'DRY' } elseif ($ans -eq 'yes') { 'PASS' } elseif ($ans -eq 'no') { 'FAIL' } else { 'NOT-RUN' }) "felt by you: $ans; $h reports with haptics sent to both"
        $on = $F."on_again_$side"; $back = $null
        if ($on) { foreach ($x in [regex]::Matches($Log, "(?m)^\[\s*([\d.]+)\].*$side Sense controller connected while running", 'IgnoreCase')) { $t = [double]::Parse($x.Groups[1].Value, $inv); if ($t -ge [double]$on - 1) { $back = $t; break } } }
        $st = if ($noDevice) { 'DRY' } elseif (-not $on) { 'NOT-RUN' } elseif ($null -eq $back) { 'FAIL' } elseif ($back - [double]$on -le 2) { 'PASS' } elseif ($back - [double]$on -le 3) { 'LOOK' } else { 'FAIL' }
        Add-Row D2 "$side controller: reconnects within the 2 s cycle" $s $st $(if ($null -ne $back) { 'the driver had it {0:N1} s after Windows did (the scan runs every 2 s and opening takes a moment more, so 2 to 3 s is for you to judge)' -f ($back - [double]$on) } else { "Windows had it again: $(if ($on) { 'yes' } else { 'no' }); the driver: no" })
    }
    Add-Row D2 'the OpenXR test app (for the haptics) ran to the end' '' $(if ($F.client_ran) { 'PASS' } else { 'FAIL' }) "$(Get-Line $Log 'Client \d+ connected'); $(Get-Line (Read-Log (Join-Path $Dir 'client.log')) 'XR_SESSION_STATE_FOCUSED')"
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
    Add-Test D4 'ONNX Runtime 1.32 is the one loaded' $s $ok "$($F.ort_path), $($F.ort_version); $(Get-Line $Log 'onnxruntime .* loaded')"
    Add-Test D4 'all four cameras are used for the hands' $s ($Log -match 'UmeTrack started: all four cameras' -and $Log -match 'Hands are found and gestures read with the top cameras too') "$(Get-Line $Log 'UmeTrack started'); $(Get-Line $Log 'top cameras too')$(Get-Line $Log 'UmeTrack didn.t start|Mercury failed to start')"
    $best = @(0, 0); foreach ($x in [regex]::Matches($Log, 'left hand found (\d+)%, right (\d+)%')) { $best[0] = [Math]::Max($best[0], [int]$x.Groups[1].Value); $best[1] = [Math]::Max($best[1], [int]$x.Groups[2].Value) }
    $st = if ($noDevice) { 'DRY' } elseif ($best[0] -ge 50 -and $best[1] -ge 50) { 'PASS' } elseif ($best[0] + $best[1] -gt 0) { 'LOOK' } else { 'FAIL' }
    Add-Row D4 'both hands are tracked live' $s $st "best 5 s: left found in $($best[0]) %, right in $($best[1]) % of the pictures. The plan gives no number: PASS here means at least 50 % for both. $(Get-Line $Log 'UmeTrack \x28' -Last)"
    $g = @(Get-ChildItem -LiteralPath $Dir -Filter 'hand-diag-*.csv' -ErrorAction SilentlyContinue)
    Add-Test D4 'the diagnostics file is written' $s ($g.Count -gt 0) "$($g.Count) files $(if ($g.Count) { $g[0].Name })"
    $t = @($F.threads); $low = $t | Sort-Object { $_.ReservedKB - $_.UsedKB } | Select-Object -First 1; $deep = $t | Sort-Object UsedKB -Descending | Select-Object -First 1
    $mercury = $Log -match 'Hand tracking running'
    $ok = $mercury -and $low -and ($low.ReservedKB - $low.UsedKB) -ge 128 -and -not $F.ended_early
    Add-Test D4 'the threads have enough stack with the real Mercury' 'project_kb4 needs 459 KB of 1 MB (MSVC review)' $ok $(if ($deep) { "deepest: '$($deep.Name)' $($deep.UsedKB) of $($deep.ReservedKB) KB; closest to its end: '$($low.Name)' $($low.UsedKB) of $($low.ReservedKB) KB; $($t.Count) threads; Mercury running: $mercury. PASS here means at least 128 KB left" } else { 'not measured' })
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
        Add-Row CTRL "$w controller: feature write 0x08" $s $(if ($r.SetRateResult -ge 0) { 'PASS' } else { 'FAIL' }) ("returned {0} after {1:N0} ms" -f $r.SetRateResult, $r.SetRateMs)
        Add-Row CTRL "$w controller: output reports" $s $(if ($r.WriteFails -eq 0 -and $r.Writes -gt 0) { 'PASS' } else { 'FAIL' }) ("{0} writes, {1} failed, returned {2}; each took {3:N2} ms on average, {4:N2} ms for 95 %, {5:N1} ms at most; there and back {6:N0} ms on average, {7:N0} at most ({8} seen)" -f $r.Writes, $r.WriteFails, $r.WriteReturned, $r.WriteMean, $r.WriteP95, $r.WriteMax, $r.EchoMean, $r.EchoMax, $r.Echoes)
        Add-Row CTRL "$w controller: buzz" $s $(if ($F."buzz_$w" -eq 'yes') { 'PASS' } elseif ($F."buzz_$w" -eq 'no') { 'FAIL' } else { 'NOT-RUN' }) "felt by you: $($F."buzz_$w")"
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
    Invoke-Step @{ PSVR2_HAND_TRACKING = 'true'; PSVR2_RECORD_CAMERA = (Join-Path $dir 'cameras.pv2c'); PSVR2_RECORD_CAMERA_HZ = '0' } {
        param($svc)
        Say 'Second recording. Look around.'; [void](Wait-Watching $svc (15 * $TimeScale)); Say 'Done. Take the headset off for a moment and look at the screen.'
    } { Show-Picture 'four-cameras.png' 'Does it show four pictures of your room (top cameras above, bottom cameras below)?' }
}
# Makes the picture before the step is judged, so that the answer can be part of it.
function Show-Picture([string] $Name, [string] $Question) {
    $png = Join-Path $script:dir $Name
    try {
        if ($Name -eq 'four-cameras.png') { [void][HwPictures]::Read((Join-Path $script:dir 'cameras.pv2c'), $png) }
        else { $a = @(Get-ChildItem -LiteralPath $script:dir -Filter 'cam0-*.pgm' | Sort-Object Name)[-1].FullName; [void][HwPictures]::Pair($a, ($a -replace 'cam0-', 'cam1-'), $png) }
    } catch { }
    if (Test-Path -LiteralPath $png) { if (-not $DryRun) { Invoke-Item -LiteralPath $png }; $script:facts['answer'] = Ask-YesNo $Question } else { $script:facts['answer'] = 'no picture' }
}
function Step-D4 {
    Ask-Ready @'
D4: hand tracking (about 2 minutes).
  - Controllers OFF, headset on your head. When the voice says so, hold both hands up in front of you, open them,
    make fists, pinch, turn them.
'@
    Assert-Ready $true 'off'; New-Step d4
    Invoke-Step @{ PSVR2_HAND_TRACKING = 'true'; PSVR2_HT_LOG = 'info'; PSVR2_HT_DIAG = '1'; PSVR2_HT_DIAG_DIR = ($dir -replace '\\', '/'); PSVR2_HT_DIAG_ALL = '1'
        PSVR2_RECORD_CAMERA = (Join-Path $dir 'cameras.pv2c'); PSVR2_RECORD_CAMERA_HZ = '0'; PSVR2_RECORD_CAMERA_SECONDS = '20' } {
        param($svc)
        Say 'Starting. Look straight ahead.'
        [void](Wait-Watching $svc (30 * $TimeScale) { (Read-Log $svc.Log) -match 'Hand tracking running' })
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
    if (-not (Test-Path -LiteralPath $ClientExe -PathType Leaf)) { throw "The OpenXR test app is missing (needed for the vibration): $ClientExe" }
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
            foreach ($side in 'left', 'right') { Say "Squeeze the grip of the $side controller, a few times."; if (-not (Wait-Watching $svc (12 * $TimeScale))) { return } }
            foreach ($side in 'right', 'left') {
                Say "Switch the $side controller off: hold its PS button until its light goes out."
                [void](Wait-Watching $svc (60 * $TimeScale) { -not (Test-Sense $side) }); if (Test-Sense $side) { Say "The $side controller is still on. Going on."; continue }
                Start-Sleep -Seconds 3; Say "Now switch the $side controller on again."
                [void](Wait-Watching $svc (60 * $TimeScale) { Test-Sense $side }); if (Test-Sense $side) { $script:facts["on_again_$side"] = [HwProc]::Now; [void](Wait-Watching $svc (8 * $TimeScale)) }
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
  - Wear the headset for the first minutes and move around. You can take it off afterwards, but it sends pictures only
    while it thinks it is worn: keep it on, or cover the small sensor between the lenses with a soft cloth.
  - Don't start SteamVR or the PlayStation VR2 app, don't unplug anything. Controllers on or off, as you like.
"@
    Assert-Ready $true 'any'; New-Step d3b
    Invoke-Step @{ PSVR2_RECORD_FILE = (Join-Path $dir 'headset.csv') } {
        param($svc)
        Say 'The long run has started. Move around.'
        [void](Wait-Watching $svc ($LongMinutes * 60 + 5)); Say 'The long run is over. Thank you.'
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
$code = 0
try {
    New-Item -ItemType Directory -Force -Path $ResultsDir | Out-Null
    [HwNative]::KeepAwake($true)
    if ($Stage -eq 'check') {
        $h = Test-Headset; $l = Test-Sense left; $r = Test-Sense right
        Write-Host "Service: $BinDir ($((Get-Item -LiteralPath (Join-Path $BinDir 'monado-service.exe')).LastWriteTime))"
        Write-Host "Headset on USB: $h$(if ($h) { ", interfaces $((Get-HeadsetInterfaces) -join ', ')" }); controllers connected: left $l, right $r"
        Assert-Ready $h 'any'; Write-Host 'Ready.' -ForegroundColor Green
    }
    foreach ($x in $steps) { & "Step-$x" }
} catch {
    $failure = $_.ToString(); $code = 2; Write-Host ''; Write-Host "Stopped: $failure" -ForegroundColor Red
} finally {
    # Ctrl+C lands here too.
    foreach ($p in @($running)) { if (-not $p.P.HasExited) { Write-Host 'Ending the service...'; [void](Stop-Service2 $p.P) } }
    [HwNative]::KeepAwake($false)
    if ($rows.Count) { Save-Rows (Join-Path $ResultsDir "results-$Stage-$(Get-Date -Format HHmmss).csv") }
}
if ($rows.Count) {
    Write-Host ''
    Write-Host (($rows | Group-Object Status | Sort-Object Name | ForEach-Object { "$($_.Count) $($_.Name)" }) -join ', ')
    Write-Host "Everything is in $ResultsDir"
    if ($code -eq 0 -and @($rows | Where-Object { $_.Status -eq 'FAIL' }).Count) { $code = 1 }
}
exit $code
