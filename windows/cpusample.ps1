# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of tools/cpusample.py: per-thread CPU use of the programs that matter in a VR session, every 100 ms.
#
#   cpusample.ps1 out.csv [program names...]   (default: wwhd vrserver vrcompositor monado-service); Ctrl+C ends it and
#                                              writes a per-thread summary to the error output
#
# CSV: t_mono_s, pid, process, tid, thread, run_ms, wait_ms, cpu, as on Linux, with two differences. Windows counts a
# thread's CPU time in steps of a clock tick (15.6 ms), so one line can be off by that; over seconds it is right. And it keeps
# no count of the time a thread waited for a free CPU (Linux's schedstat): wait_ms and cpu are empty, and the summary has
# how often a thread was found ready but not running instead.

#Requires -Version 5.1
param ([Parameter(Position = 0)] [string] $Out = 'cpusample.csv', [Parameter(ValueFromRemainingArguments = $true)] [string[]] $Names = @())
. "$PSScriptRoot\driverkit-common.ps1"
if (-not $Names.Count) { $Names = 'wwhd', 'vrserver', 'vrcompositor', 'monado-service' }
Import-DkNative
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
public class DkSampler {
    // NtQuerySystemInformation(SystemProcessInformation), 64-bit: each program with its threads, in one call.
    [DllImport("ntdll.dll")] static extern int NtQuerySystemInformation(int what, IntPtr buf, int size, out int need);
    [DllImport("kernel32.dll")] static extern IntPtr OpenThread(uint access, bool inherit, uint id);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll")] static extern int GetThreadDescription(IntPtr h, out IntPtr text);
    [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr p);
    class T { public string Process, Name; public long Last, Run; public int Samples, Ready; }
    Dictionary<long, T> threads = new Dictionary<long, T>();
    IntPtr buf; int size = 1 << 20; StreamWriter w; long t0 = Stopwatch.GetTimestamp();
    public DkSampler(string file) { buf = Marshal.AllocHGlobal(size); w = new StreamWriter(file); w.NewLine = "\n"; w.WriteLine("t_mono_s,pid,process,tid,thread,run_ms,wait_ms,cpu"); }
    static string NameOf(long tid) {
        IntPtr h = OpenThread(0x0800, false, (uint)tid), p; if (h == IntPtr.Zero) return "";
        try { if (GetThreadDescription(h, out p) < 0 || p == IntPtr.Zero) return ""; string s = Marshal.PtrToStringUni(p); LocalFree(p); return s.Replace(',', ' '); }
        catch (EntryPointNotFoundException) { return ""; } finally { CloseHandle(h); }
    }
    public void Sample(Dictionary<int, string> wanted) {
        int need;
        while (NtQuerySystemInformation(5, buf, size, out need) == unchecked((int)0xC0000004)) { Marshal.FreeHGlobal(buf); size = need + (1 << 18); buf = Marshal.AllocHGlobal(size); }
        double now = Stopwatch.GetTimestamp() / (double)Stopwatch.Frequency; IntPtr p = buf;
        while (true) {
            int next = Marshal.ReadInt32(p), n = Marshal.ReadInt32(p, 4), pid = (int)Marshal.ReadInt64(p, 0x50); string name;
            if (wanted.TryGetValue(pid, out name)) for (int i = 0; i < n; i++) {
                IntPtr t = p + 0x100 + i * 0x50; // SYSTEM_THREAD_INFORMATION: kernel, user time at 0 and 8; thread id at 0x30; state at 0x44
                long cpu = Marshal.ReadInt64(t) + Marshal.ReadInt64(t, 8), tid = Marshal.ReadInt64(t, 0x30); int state = Marshal.ReadInt32(t, 0x44); T k;
                if (!threads.TryGetValue(tid, out k)) { threads[tid] = new T { Process = name, Name = NameOf(tid), Last = cpu }; continue; }
                long run = cpu - k.Last; if (run < 0) { k.Last = cpu; continue; }
                k.Last = cpu; k.Run += run; k.Samples++; if (state == 1 || state == 7) k.Ready++; // Ready, DeferredReady
                if (run > 0) w.WriteLine(string.Format(CultureInfo.InvariantCulture, "{0:0.000},{1},{2},{3},{4},{5:0.000},,", now, pid, name, tid, k.Name, run / 1e4));
            }
            if (next == 0) break; p += next;
        }
    }
    public string[] Finish() {
        w.Dispose(); double span = (Stopwatch.GetTimestamp() - t0) / (double)Stopwatch.Frequency;
        var sum = new Dictionary<string, T>();
        foreach (var t in threads.Values) {
            string key = t.Process + "\0" + t.Name; T s; if (!sum.TryGetValue(key, out s)) sum[key] = s = new T { Process = t.Process, Name = t.Name == "" ? "(no name)" : t.Name };
            s.Run += t.Run; s.Samples += t.Samples; s.Ready += t.Ready;
        }
        var l = new List<T>(sum.Values); l.Sort((a, b) => b.Run.CompareTo(a.Run));
        var o = new List<string>(); o.Add(string.Format(CultureInfo.InvariantCulture, "{0:0} s sampled; per thread: CPU use, how often it was ready but waiting for a CPU", span));
        foreach (var t in l) { if (o.Count > 40) break; double c = t.Run / 1e5 / span; if (c < 0.2 && t.Ready == 0) continue;
            o.Add(string.Format(CultureInfo.InvariantCulture, "  {0,-15} {1,-20} CPU {2,6:0.0}%  ready, not running in {3,5:0.0}% of {4} looks", t.Process, t.Name, c, 100.0 * t.Ready / Math.Max(1, t.Samples), t.Samples)); }
        return o.ToArray();
    }
}
'@
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$sampler = New-Object DkSampler $Out
[DkNative]::CatchCtrlC()
$looked = [DateTime]::MinValue
$wanted = New-Object 'Collections.Generic.Dictionary[int,string]'
while (-not [DkNative]::Interrupted) {
    $now = [DateTime]::UtcNow
    if (($now - $looked).TotalSeconds -gt 1) { $wanted.Clear(); foreach ($p in @(Get-Running $Names)) { $wanted[$p.Id] = $p.Name }; $looked = $now }
    if ($wanted.Count) { $sampler.Sample($wanted) }
    Start-Sleep -Milliseconds ([int] [Math]::Max(1, 100 - ([DateTime]::UtcNow - $now).TotalMilliseconds))
}
$sampler.Finish() | ForEach-Object { [Console]::Error.WriteLine($_) }
exit 0
