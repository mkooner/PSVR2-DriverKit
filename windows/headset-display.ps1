<#
Lets Windows see the PS VR2's display on an NVIDIA card, so that monado-service can take it (direct mode without
SteamVR). Why and what is proven so far: headset-display.md.

  powershell -NoProfile -ExecutionPolicy Bypass -File headset-display.ps1 status   what is set and who sees the headset
  powershell -NoProfile -ExecutionPolicy Bypass -File headset-display.ps1 show     the exact change; changes nothing in Windows
  powershell -NoProfile -ExecutionPolicy Bypass -File headset-display.ps1 apply    makes it (as administrator)
  powershell -NoProfile -ExecutionPolicy Bypass -File headset-display.ps1 undo     takes it back (as administrator)

  -NewEntry   with show and apply: also for the DisplayPort output that the headset is on now, where Windows has no entry
              for it yet. Without it the change is very likely to do nothing: Windows' own entry for the PS VR2 can belong
              to its basic display driver and not to the NVIDIA card.
  -OutDir     the folder for what is saved; PSVR2-DriverKit\headset-display in %LOCALAPPDATA% without it

status ends with the result in words: A = Windows has the headset, B = Windows has it as a monitor, C = NVIDIA's driver uses
the change and hides the headset all the same, D = NVIDIA's driver doesn't use the change. What follows from each is in
headset-display.md. Every status, apply and undo is also written to the folder of -OutDir. status, show and apply
save the headset's complete EDID there too. It holds the headset's serial number: not for the repository.

What it changes: Windows' EDID_OVERRIDE for the PS VR2 only, in the registry. An EDID is what a display says about itself.
The override is the headset's own, with another maker ("XRT" for "SNY", 2 bytes and the checksum), because NVIDIA's driver
keeps the headsets it knows by maker and product from Windows. Nothing is written to the headset, no other display is
touched, no driver is changed or restarted. What apply makes is noted first, in HKLM\SOFTWARE\PSVR2DriverKit\HeadsetDisplay,
so undo takes back exactly that, also if apply was interrupted; undo removes the note too.

WHILE IT IS SET, STEAMVR IS EXPECTED NOT TO FIND THE HEADSET'S DISPLAY: undo first, then turn the headset off and on.

Exit code: 0 = done, 1 = not done, and why is said.
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)] [ValidateSet('status', 'show', 'apply', 'undo')] [string] $Action = 'status',
    [switch] $NewEntry,
    [string] $OutDir = (Join-Path $env:LOCALAPPDATA 'PSVR2-DriverKit\headset-display')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

$Displays = 'SYSTEM\CurrentControlSet\Enum\DISPLAY'
$Headset = "$Displays\SNYC207"
$Own = 0x4D, 0xD9      # "SNY", as the headset says
$Other = 0x62, 0x54    # "XRT", also in comp_mswin_headset.cpp
$Product = 0x07, 0xC2
$Shown = "$Displays\XRTC207"    # what Windows may call the headset once it sees it with our maker
$Note = 'SOFTWARE\PSVR2DriverKit\HeadsetDisplay'
$Folder = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
# The tests (tests\headset-display.tests.ps1) put a stand-in here.
$Base = [Microsoft.Win32.RegistryKey]::OpenBaseKey('LocalMachine', 'Registry64')

# Functions and numbers from nvapi.h and nvapi_interface.h, which NVIDIA publishes (github.com/NVIDIA/nvapi). Reads only.
$NvSource = @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class PsVr2Nv {
    [DllImport("nvapi64.dll", CallingConvention = CallingConvention.Cdecl)] static extern IntPtr nvapi_QueryInterface(uint id);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int Init();
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int EnumGpus([Out] IntPtr[] gpus, out uint count);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int GetIds(IntPtr gpu, IntPtr ids, ref uint count);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int GetEdid(IntPtr gpu, uint id, IntPtr edid);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] delegate int GetInfo(uint id, IntPtr info);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int GetEdidData(uint id, IntPtr data, IntPtr kind);
    // Edid: from NvAPI_GPU_GetEDID, which NVIDIA doesn't say more about. Active: the one "actively used by the driver", and
    // ActiveKind the kind that the driver says it is. Null if the driver gives none, then the code says why.
    public class Output {
        public uint Id, Target, CardLow; public int CardHigh, ActiveCode, ActiveKind, MonitorCode, RegistryCode;
        public byte[] Edid, Active, Monitor, Registry;
    }
    static T F<T>(uint id) where T : class {
        IntPtr p = nvapi_QueryInterface(id);
        if (p == IntPtr.Zero) throw new Exception("NVIDIA's driver lacks a function (0x" + id.ToString("x8") + ")");
        return (T)(object)Marshal.GetDelegateForFunctionPointer(p, typeof(T));
    }
    static void Clear(IntPtr p, int n) { for (int i = 0; i < n; i++) Marshal.WriteByte(p, i, 0); }
    static byte[] ReadEdid(GetEdid get, IntPtr gpu, uint id) {
        const int size = 272; // NV_EDID_V3: version, 256 bytes, size, id, offset
        List<byte> all = new List<byte>();
        IntPtr p = Marshal.AllocHGlobal(size);
        try {
            while (true) {
                Clear(p, size);
                Marshal.WriteInt32(p, size | (3 << 16));
                Marshal.WriteInt32(p, 268, all.Count);
                if (get(gpu, id, p) != 0) return all.ToArray();
                int total = Marshal.ReadInt32(p, 260), n = Math.Min(256, total - all.Count);
                if (n <= 0) return all.ToArray();
                byte[] part = new byte[n];
                Marshal.Copy(IntPtr.Add(p, 4), part, 0, n);
                all.AddRange(part);
                if (all.Count >= total) return all.ToArray();
            }
        } finally { Marshal.FreeHGlobal(p); }
    }
    public const int InUse = 0, FromMonitor = 5, FromRegistry = 4; // NV_EDID_FLAG_DEFAULT, _HW, _INF
    // said: the kind that the driver writes back.
    public static byte[] ReadKind(GetEdidData get, uint id, int kind, out int code, out int said) {
        const int size = 56; // NV_EDID_DATA_V2: version, pointer (at 8), size (at 16), reserved
        IntPtr p = Marshal.AllocHGlobal(size), k = Marshal.AllocHGlobal(4), edid = IntPtr.Zero;
        try {
            Clear(p, size); Marshal.WriteInt32(p, size | (2 << 16)); Marshal.WriteInt32(k, kind);
            code = get(id, p, k); // first only the size
            said = Marshal.ReadInt32(k);
            int n = Marshal.ReadInt32(p, 16);
            if (code != 0 || n <= 0 || n > 1024) return null; // NV_EDID_DATA_SIZE_MAX
            edid = Marshal.AllocHGlobal(n); Clear(edid, n);
            Clear(p, size); Marshal.WriteInt32(p, size | (2 << 16)); Marshal.WriteInt32(k, kind);
            Marshal.WriteIntPtr(p, 8, edid); Marshal.WriteInt32(p, 16, n);
            code = get(id, p, k);
            said = Marshal.ReadInt32(k);
            if (code != 0) return null;
            byte[] all = new byte[Math.Min(n, Math.Max(0, Marshal.ReadInt32(p, 16)))];
            Marshal.Copy(edid, all, 0, all.Length);
            return all;
        } finally { Marshal.FreeHGlobal(p); Marshal.FreeHGlobal(k); if (edid != IntPtr.Zero) Marshal.FreeHGlobal(edid); }
    }
    public static void ReadKinds(GetEdidData get, Output o) {
        int said;
        o.Active = ReadKind(get, o.Id, InUse, out o.ActiveCode, out o.ActiveKind);
        o.Monitor = ReadKind(get, o.Id, FromMonitor, out o.MonitorCode, out said);
        o.Registry = ReadKind(get, o.Id, FromRegistry, out o.RegistryCode, out said);
    }
    public static Output[] Connected() {
        if (F<Init>(0x0150e828)() != 0) throw new Exception("NVIDIA's driver didn't answer");
        IntPtr[] gpus = new IntPtr[64]; uint gpuCount;
        if (F<EnumGpus>(0xe5ac921f)(gpus, out gpuCount) != 0) throw new Exception("NVIDIA's driver lists no graphics card");
        GetIds getIds = F<GetIds>(0x785210a2); GetEdid getEdid = F<GetEdid>(0x37d32e69); GetInfo getInfo = F<GetInfo>(0xbae8aa5e);
        GetEdidData getData = F<GetEdidData>(0x436ced76);
        List<Output> found = new List<Output>();
        for (int g = 0; g < gpuCount; g++) {
            uint n = 0;
            if (getIds(gpus[g], IntPtr.Zero, ref n) != 0 || n == 0) continue;
            const int size = 16; // NV_GPU_DISPLAYIDS_V2: version, connector, id, flags
            uint room = n;
            IntPtr p = Marshal.AllocHGlobal((int)room * size), info = Marshal.AllocHGlobal(32);
            try {
                Clear(p, (int)room * size);
                for (int i = 0; i < room; i++) Marshal.WriteInt32(p, i * size, size | (3 << 16));
                if (getIds(gpus[g], p, ref n) != 0) continue;
                for (int i = 0; i < Math.Min(n, room); i++) {
                    int flags = Marshal.ReadInt32(p, i * size + 12);
                    if ((flags & (1 << 6)) == 0) continue; // isConnected
                    Output o = new Output();
                    o.Id = (uint)Marshal.ReadInt32(p, i * size + 8);
                    o.Edid = ReadEdid(getEdid, gpus[g], o.Id);
                    ReadKinds(getData, o);
                    Clear(info, 32); // NV_DISPLAY_ID_INFO_DATA_V1: version, adapter (8 bytes), target, reserved
                    Marshal.WriteInt32(info, 32 | (1 << 16));
                    if (getInfo(o.Id, info) == 0) {
                        o.CardLow = (uint)Marshal.ReadInt32(info, 4);
                        o.CardHigh = Marshal.ReadInt32(info, 8);
                        o.Target = (uint)Marshal.ReadInt32(info, 12);
                    }
                    found.Add(o);
                }
            } finally { Marshal.FreeHGlobal(p); Marshal.FreeHGlobal(info); }
        }
        return found.ToArray();
    }
}
'@

function Test-Bytes($Bytes, [int] $At, $Wanted) { $Bytes[$At] -eq $Wanted[0] -and $Bytes[$At + 1] -eq $Wanted[1] }

function Test-Headset($Edid) {
    $Edid.Length -ge 128 -and (Test-Bytes $Edid 10 $Product) -and ((Test-Bytes $Edid 8 $Own) -or (Test-Bytes $Edid 8 $Other))
}

function Assert-Checksums([byte[]] $Edid, [string] $Whose) {
    for ($b = 0; $b -lt $Edid.Length; $b += 128) {
        $sum = 0; for ($i = 0; $i -lt 128; $i++) { $sum += $Edid[$b + $i] }
        if ($sum % 256) { throw "Block $($b / 128) of $Whose EDID has a wrong checksum. Nothing was changed." }
    }
}

# The headset's EDID with the other maker.
function Get-ChangedEdid([byte[]] $Edid) {
    if ($Edid.Length -lt 128 -or $Edid.Length -ne 128 * ($Edid[126] + 1)) { throw "The headset's EDID is incomplete ($($Edid.Length) bytes). Nothing was changed." }
    Assert-Checksums $Edid "the headset's"
    $new = [byte[]] $Edid.Clone()
    $new[8] = $Other[0]; $new[9] = $Other[1]
    $sum = 0; for ($i = 0; $i -lt 127; $i++) { $sum += $new[$i] }
    $new[127] = (256 - $sum % 256) % 256
    Assert-Checksums $new 'the changed'
    , $new
}

# The version in Microsoft's block for headsets, 0 if there is none. 1: Windows Mixed Reality, 2: headsets for other
# programs, 3: displays that aren't headsets.
function Get-HeadsetBlockVersion([byte[]] $Edid) {
    for ($b = 128; $b + 128 -le $Edid.Length; $b += 128) {
        if ($Edid[$b] -ne 2) { continue }
        $i = $b + 4; $end = $b + [Math]::Min(127, [int] $Edid[$b + 2])
        while ($i -lt $end) {
            $length = $Edid[$i] -band 31
            if (($Edid[$i] -shr 5) -eq 3 -and $length -ge 4 -and $i + $length -lt $end -and
                $Edid[$i + 1] -eq 0x5C -and $Edid[$i + 2] -eq 0x12 -and $Edid[$i + 3] -eq 0xCA) { return [int] $Edid[$i + 4] }
            $i += 1 + $length
        }
    }
    0
}

# The free bytes in each extension block, -1 for a kind of block that isn't known here.
function Get-FreeBytes([byte[]] $Edid) {
    for ($b = 128; $b + 128 -le $Edid.Length; $b += 128) {
        switch ($Edid[$b]) {
            2 { # CTA-861: data blocks up to byte 2's value, then timings of 18 bytes
                $end = [int] $Edid[$b + 2]
                if ($end -eq 0) { $end = 4 } elseif ($end -lt 4 -or $end -gt 127) { -1; break }
                while ($end + 18 -le 127 -and ($Edid[$b + $end] -or $Edid[$b + $end + 1])) { $end += 18 }
                127 - $end
            }
            0x70 { [Math]::Max(0, 121 - $Edid[$b + 2]) } # DisplayID: 5 bytes, as many as byte 2 says, a checksum
            default { -1 }
        }
    }
}

# With less room NVIDIA's driver is said to ignore the whole change (CRU's page), and trying it would say nothing.
function Assert-Room([byte[]] $Edid) {
    $block = 0
    foreach ($free in Get-FreeBytes $Edid) {
        $block++
        if ($free -ge 0 -and $free -lt 2) { throw "Block $block of the headset's EDID has $free free bytes. NVIDIA's driver is said to need 2, else it ignores the change. Nothing was changed." }
    }
}

function Get-Maker($Edid) {
    if (-not $Edid -or $Edid.Length -lt 128) { return 'none' }
    if (Test-Bytes $Edid 8 $Own) { return 'SNY (its own)' }
    if (Test-Bytes $Edid 8 $Other) { return 'XRT (ours)' }
    'another one'
}

# NV_EDID_FLAG in words.
function Get-KindName([int] $Kind) {
    switch ($Kind) {
        0 { 'not said' } 1 { 'unchanged by the driver' } 2 { 'changed by the driver' } 3 { 'forced by a program' }
        4 { 'from the registry' } 5 { 'from the headset' } default { "unknown, $Kind" }
    }
}

function Open-Key([string] $Path) { $Base.OpenSubKey($Path) }

function Test-Key([string] $Path) { $key = Open-Key $Path; if ($key) { $key.Close(); $true } else { $false } }

# The keys that apply made or was about to make.
function Get-Noted {
    $key = Open-Key $Note
    if (-not $key) { return }
    try { $key.GetValue('Keys', [string[]] @()) } finally { $key.Close() }
}

function Set-Noted([string[]] $Keys) {
    $key = $Base.CreateSubKey($Note)
    try { $key.SetValue('Keys', $Keys, 'MultiString') } finally { $key.Close() }
}

# What an EDID_OVERRIDE key holds: 'none' (no such key), 'empty', 'ours' or 'other'.
function Get-OverrideKind([string] $Path) {
    $key = Open-Key $Path
    if (-not $key) { return 'none' }
    try {
        if ($key.ValueCount -eq 0 -and $key.SubKeyCount -eq 0) { return 'empty' }
        $block = $key.GetValue('0')
        if ($block -is [byte[]] -and $block.Length -eq 128 -and (Test-Bytes $block 8 $Other) -and (Test-Bytes $block 10 $Product)) { return 'ours' }
        'other'
    } finally { $key.Close() }
}

# Windows' entries for the PS VR2, one per place where it was seen.
function Get-Entries {
    $key = Open-Key $Headset
    if (-not $key) { return }
    try { $names = $key.GetSubKeyNames() } finally { $key.Close() }
    $noted = @(Get-Noted)
    foreach ($name in $names) {
        $override = "$Headset\$name\Device Parameters\EDID_OVERRIDE"
        [pscustomobject]@{ Path = "$Headset\$name"; Name = $name; Override = $override; Kind = Get-OverrideKind $override; Noted = $noted -contains $override }
    }
}

# The name Windows would give the headset on output $Target: as other displays on that output of this card were named.
function Get-NewEntryPath([uint32] $Target) {
    $cards = @(Get-CimInstance Win32_VideoController | Where-Object { $_.PNPDeviceID -like 'PCI\VEN_10DE*' } | ForEach-Object { $_.PNPDeviceID })
    $root = Open-Key $Displays
    try {
        foreach ($model in $root.GetSubKeyNames()) {
            $key = $root.OpenSubKey($model); $names = $key.GetSubKeyNames(); $key.Close()
            foreach ($name in $names) {
                if ($name -notlike "*&UID$Target") { continue }
                $parent = Get-PnpDeviceProperty -InstanceId "DISPLAY\$model\$name" -KeyName DEVPKEY_Device_Parent -ErrorAction SilentlyContinue
                if ($parent -and $cards -contains $parent.Data) { return "$Headset\$name" }
            }
        }
    } finally { $root.Close() }
    throw "No display was ever seen on the headset's output ($Target), so the name of its entry isn't known."
}

function Get-Headset {
    Add-Type -TypeDefinition $NvSource
    try { $outputs = @([PsVr2Nv]::Connected()) } catch { throw "This is for NVIDIA cards only: $($_.Exception.InnerException.Message)" }
    $found = @($outputs | Where-Object { Test-Headset $_.Edid })
    if ($found.Count -ne 1) { throw "NVIDIA's driver lists $($found.Count) PS VR2 displays instead of 1. Is the headset on, and its DisplayPort cable in the NVIDIA card?" }
    $found[0]
}

function Assert-Ready {
    $me = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw "Start PowerShell as administrator for '$Action'. Nothing was changed." }
    $running = @(Get-Process vrserver, vrmonitor, vrcompositor, monado-service -ErrorAction SilentlyContinue | ForEach-Object { $_.ProcessName } | Sort-Object -Unique)
    if ($running) { throw "Close this first: $($running -join ', '). Nothing was changed." }
}

# Windows' own list of the connected displays.
function Get-WindowsDisplays {
    [void][Windows.Devices.Display.Core.DisplayManager, Windows.Devices.Display.Core, ContentType = WindowsRuntime]
    $manager = [Windows.Devices.Display.Core.DisplayManager]::Create([Windows.Devices.Display.Core.DisplayManagerOptions]::None)
    try {
        foreach ($t in $manager.GetCurrentTargets()) {
            if (-not $t.IsConnected) { continue }
            $monitor = $t.TryGetMonitor(); $name = 'no name'
            if ($monitor -and $monitor.DisplayName) { $name = $monitor.DisplayName }
            [pscustomobject]@{ Output = $t.AdapterRelativeId; Name = $name; Usage = "$($t.UsageKind)"; CardLow = $t.Adapter.Id.LowPart; CardHigh = $t.Adapter.Id.HighPart }
        }
    } finally { $manager.Dispose() }
}

# Windows' entries under our maker. Windows makes them, so undo leaves them.
function Get-ShownEntries {
    $key = Open-Key $Shown
    if (-not $key) { return }
    try { $key.GetSubKeyNames() } finally { $key.Close() }
}

# What is left to do for somebody who still sees the old state. Never throws: undo mustn't fail because of it.
function Get-RestartHint {
    'If status says the same as before after that, restart the PC, turn the headset on and look at status again.'
    try {
        $key = Open-Key 'SYSTEM\CurrentControlSet\Control\Session Manager'
        if (-not $key) { return }
        try { $checks = @($key.GetValue('BootExecute', [string[]] @()) | Where-Object { $_ -match 'autochk|chkdsk' -and $_ -notmatch '^\s*autocheck\s+autochk\s+\*\s*$' }) } finally { $key.Close() }
        if ($checks) { "CAREFUL: a disk repair is waiting for the next restart, which can take long: $($checks -join '; ')" }
    } catch { "Whether a disk repair is waiting for the next restart could not be read: $($_.Exception.Message)" }
}

function Get-BootTime { (Get-CimInstance Win32_OperatingSystem).LastBootUpTime }

# When apply or undo last did something, by the names of what was saved. Nothing if never.
function Get-LastRun([string] $Name) {
    $last = @(Get-ChildItem -LiteralPath $Folder -Filter "$Name-*.txt" -ErrorAction SilentlyContinue | Where-Object { $_.BaseName -match "^$Name-\d{8}-\d{6}$" } | Sort-Object Name)
    if ($last) { [datetime]::ParseExact($last[-1].BaseName.Substring($Name.Length + 1), 'yyyyMMdd-HHmmss', [Globalization.CultureInfo]::InvariantCulture) }
}

# Never throws: a change that was made isn't "not done" because of a file.
function Save-Text([string] $Name, $Lines) {
    try {
        [void][IO.Directory]::CreateDirectory($Folder)
        $file = Join-Path $Folder "$Name-$(Get-Date -Format 'yyyyMMdd-HHmmss').txt"
        [IO.File]::WriteAllLines($file, [string[]] @($Lines))
        "Saved: $file"
    } catch { "Could not be saved: $($_.Exception.Message)" }
}

# Each EDID once, named by its content.
function Save-Edids($Headset) {
    try {
        [void][IO.Directory]::CreateDirectory($Folder)
        $kinds = [ordered]@{ gpu = $Headset.Edid; active = $Headset.Active; monitor = $Headset.Monitor; registry = $Headset.Registry }
        foreach ($kind in $kinds.Keys) {
            if (-not $kinds[$kind]) { continue }
            $sha = [Security.Cryptography.SHA256]::Create()
            try { $id = [BitConverter]::ToString($sha.ComputeHash([byte[]] $kinds[$kind])).Replace('-', '').Substring(0, 8) } finally { $sha.Dispose() }
            $file = Join-Path $Folder "edid-$kind-$id.bin"
            if (-not (Test-Path -LiteralPath $file)) { [IO.File]::WriteAllBytes($file, [byte[]] $kinds[$kind]) }
            "Saved: $file"
        }
    } catch { "The EDID could not be saved: $($_.Exception.Message)" }
}

function Get-SteamVrLog {
    $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue)
    if ($steam -and $steam.PSObject.Properties['SteamPath']) { Join-Path $steam.SteamPath 'logs\vrcompositor.txt' }
}

# When SteamVR last took the headset's display, from its own log. Reads only.
function Get-SteamVrText($Log, $Undone) {
    if (-not $Log -or -not (Test-Path -LiteralPath $Log)) { return 'no log found' }
    $stream = New-Object IO.FileStream($Log, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare] 'ReadWrite, Delete')
    try { $lines = (New-Object IO.StreamReader($stream)).ReadToEnd() -split "`r?`n" } finally { $stream.Dispose() }
    $when = $null; $size = ''; $rate = ''
    foreach ($line in $lines) {
        if ($line -match '^\w+ (\w+ +\d+ \d+ [\d:]+)\.\d+ .*Creating nvapi display\. requested size: (\d+) (\d+)') {
            $size = "$($Matches[2])x$($Matches[3])"; $rate = ''
            $when = [datetime]::ParseExact(($Matches[1] -replace ' +', ' '), 'MMM d yyyy HH:mm:ss', [Globalization.CultureInfo]::InvariantCulture)
        } elseif ($when -and $line -match 'Current headset frequency: ([\d.]+)') { $rate = $Matches[1] }
    }
    if (-not $when) { return "hasn't taken the headset's display since its log began" }
    $text = "tried to take the headset's display"
    if ($rate) { $text = "took the headset's display ($size, $rate Hz)" }
    $text += " on $($when.ToString('yyyy-MM-dd HH:mm:ss'))"
    if ($Undone -and $when -gt $Undone -and $rate) { return "$text, after the last undo: it finds the headset again" }
    if ($Undone -and $when -gt $Undone) { return "$text, after the last undo, but no picture rate followed" }
    if ($Undone) { return "$text, before the last undo: start SteamVR to see whether it finds the headset again" }
    $text
}

# The four results of the visit, in words. Listed: how Windows lists the headset, '' if it doesn't, '?' if that is unknown.
# Here: whether our change is set for the output that the headset is on.
function Get-Result([bool] $IsSet, [bool] $Here, $Headset, [string] $Listed, [bool] $Restarted) {
    if (-not $Headset) { return 'RESULT: none yet. NVIDIA''s driver doesn''t show one PS VR2: is it on, and its cable in the card?' }
    if ($Listed -eq '?') { return 'RESULT: none, because Windows'' list could not be read.' }
    $maker = Get-Maker $Headset.Active
    $used = $maker -eq 'XRT (ours)'
    if (-not $IsSet) {
        if ($used) { return 'RESULT: nothing of ours is set any more, but NVIDIA''s driver still works with it. Turn the headset off and on; if that doesn''t help, restart the PC.' }
        if ($Listed) { return "RESULT: nothing of ours is set, and Windows lists the headset all the same ($Listed)." }
        return 'RESULT: nothing of ours is set, and the headset is hidden from Windows, as usual. SteamVR should be able to use it.'
    }
    # Only what the driver itself says and where our change is set can be put down to it.
    $through = 'Our change did it.'
    if (-not $Here) { $through = 'That can''t be put down to our change, which is set for another output.' }
    elseif (-not $used) { $through = "That can't be put down to our change: maker the driver works with: $maker." }
    if ($Listed -eq 'Standard') { return "RESULT B: Windows has the headset now, but as an ordinary monitor. $through The service can't take it like that. Next: undo." }
    if ($Listed) { return "RESULT A: Windows has the headset. $through Next: see whether the service gets its display." }
    $again = 'Next: headset off and on; if that was done, restart the PC, headset on, status again.'
    if ($used) {
        if ($Restarted) { return 'RESULT C: NVIDIA''s driver uses our change and hides the headset all the same, also after a restart. Next: undo.' }
        return "RESULT C so far: NVIDIA's driver uses our change and hides the headset all the same. $again"
    }
    if (-not $Here) { return 'RESULT: none yet. Our change is set, but not for the output that the headset is on now. Next: undo, then apply -NewEntry.' }
    if ($maker -eq 'none') { return "RESULT: C or D. NVIDIA's driver doesn't say which EDID it works with (code $($Headset.ActiveCode)). $again" }
    $why = 'doesn''t read our change'
    if ((Get-Maker $Headset.Registry) -eq 'XRT (ours)') { $why = 'reads our change but doesn''t use it' }
    elseif (-not $Headset.Monitor) { $why = 'doesn''t use our change. Why is unknown, because reading from the headset itself fails as well' }
    if ($Restarted) { return "RESULT D: NVIDIA's driver $why, also after a restart. Next: undo." }
    "RESULT D so far: NVIDIA's driver $why. $again"
}

function Show-Status {
    'Windows'' entries for the PS VR2:'
    $entries = @(Get-Entries)
    if (-not $entries) { '  none' }
    foreach ($e in $entries) {
        $what = 'no override'
        if ($e.Kind -ne 'none') { $what = 'an override that is not ours' }
        if ($e.Kind -eq 'ours') { $what = 'OUR OVERRIDE IS SET' }
        if ($e.Kind -eq 'empty') { $what = 'an empty override, without effect' }
        "  $($e.Name): $what"
    }
    if (@(Get-Noted)) { '  apply was run: undo takes it back' }
    foreach ($name in Get-ShownEntries) { "  XRTC207\${name}: made by Windows for the headset with our maker. Harmless, undo leaves it" }
    'NVIDIA''s driver:'
    $h = $null
    try {
        $h = Get-Headset
        "  headset on output $($h.Target), version of Microsoft's headset block: $(Get-HeadsetBlockVersion $h.Edid)"
        "  maker the driver works with: $(Get-Maker $h.Active) (kind: $(Get-KindName $h.ActiveKind), NVIDIA's code $($h.ActiveCode))"
        "  maker in its older answer:   $(Get-Maker $h.Edid) (NvAPI_GPU_GetEDID, for comparison only)"
        "  maker read from the headset: $(Get-Maker $h.Monitor) (NVIDIA's code $($h.MonitorCode))"
        "  maker from the registry:     $(Get-Maker $h.Registry) (NVIDIA's code $($h.RegistryCode))"
    } catch { "  $($_.Exception.Message)" }
    'Windows'' own list of displays:'
    $listed = '?'
    try {
        $seen = @(Get-WindowsDisplays); $listed = ''
        foreach ($d in $seen) {
            "  output $($d.Output): $($d.Name) ($($d.Usage))"
            if ($h -and $d.Output -eq $h.Target -and $d.CardLow -eq $h.CardLow -and $d.CardHigh -eq $h.CardHigh) { $listed = $d.Usage }
        }
        if ($h) { if ($listed) { "The headset for Windows: listed as $listed" } else { 'The headset for Windows: NOT in the list' } }
    } catch { "  could not be read (needs Windows PowerShell 5.1): $($_.Exception.Message)" }
    try { "SteamVR: $(Get-SteamVrText (Get-SteamVrLog) (Get-LastRun 'undo'))" } catch { "SteamVR: its log could not be read: $($_.Exception.Message)" }
    $applied = Get-LastRun 'apply'; $restarted = $false
    if ($applied) { try { $restarted = (Get-BootTime) -gt $applied } catch { } }
    $ours = @($entries | Where-Object { $_.Kind -eq 'ours' })
    Get-Result ([bool] $ours) ([bool] ($h -and @($ours | Where-Object { $_.Name -like "*&UID$($h.Target)" }))) $h $listed $restarted
    if ($h) { Save-Edids $h }
}

# Where to write, and the blocks. Reads only.
function Get-Change {
    $h = Get-Headset
    $entries = @(Get-Entries)
    $foreign = @($entries | Where-Object { $_.Kind -eq 'other' -or ($_.Kind -ne 'none' -and -not $_.Noted) })
    if ($foreign) {
        $why = switch ($foreign[0].Kind) {
            'ours' { 'Our override is set already, but the note that apply made it is lost; undo says how to delete it' }
            'empty' { 'There is an empty override that this script has no note of, it stays' }
            default { "There is an override that isn't ours, it stays" }
        }
        throw "${why}: HKLM\$($foreign[0].Override). Nothing was changed."
    }
    $paths = @($entries | ForEach-Object { $_.Path })
    if ($NewEntry) {
        $path = Get-NewEntryPath $h.Target
        if ($paths -notcontains $path) { $paths += $path }
    }
    if (-not $paths) { throw 'Windows has no entry for the PS VR2 yet. Look at: show -NewEntry' }
    # From the outside in, as they are made.
    $keys = @()
    if (-not (Test-Key $Headset)) { $keys += $Headset }
    foreach ($path in $paths) {
        foreach ($key in $path, "$path\Device Parameters", "$path\Device Parameters\EDID_OVERRIDE") { if (-not (Test-Key $key)) { $keys += $key } }
    }
    $new = Get-ChangedEdid $h.Edid
    Assert-Room $new
    [pscustomobject]@{ Paths = $paths; NewKeys = $keys; Edid = $new; Before = $h.Edid; Headset = $h }
}

function Show-Change($Change) {
    foreach ($key in $Change.NewKeys) { "New key: HKLM\$key" }
    foreach ($path in $Change.Paths) {
        "In HKLM\$path\Device Parameters\EDID_OVERRIDE:"
        for ($b = 0; $b -lt $Change.Edid.Length / 128; $b++) { "  $b = REG_BINARY, 128 bytes, block $b of the headset's EDID" }
    }
    "Note for undo: HKLM\$Note"
    "Version of Microsoft's headset block, stays as it is: $(Get-HeadsetBlockVersion $Change.Before) (2 = a headset for other programs than Windows Mixed Reality)"
    "Free bytes in its extension blocks: $(@(Get-FreeBytes $Change.Before) -join ', ') (at least 2 are needed, -1 = unknown)"
    'Different from what the headset says itself:'
    for ($i = 0; $i -lt $Change.Edid.Length; $i++) {
        if ($Change.Edid[$i] -ne $Change.Before[$i]) { '  byte {0}: {1:X2} -> {2:X2}' -f $i, $Change.Before[$i], $Change.Edid[$i] }
    }
}

# Takes back what is noted, and nothing else. Can be repeated.
function Remove-Ours {
    $noted = @(Get-Noted)
    [array]::Reverse($noted)
    $stays = @()
    foreach ($path in $noted) {
        $key = Open-Key $path
        if (-not $key) { continue }
        $empty = $key.ValueCount -eq 0 -and $key.SubKeyCount -eq 0
        $key.Close()
        if ($path -like '*\EDID_OVERRIDE') {
            if ((Get-OverrideKind $path) -eq 'other') { $stays += $path; continue }
            $Base.DeleteSubKeyTree($path)
        } elseif ($empty) {
            $Base.DeleteSubKey($path)
        } else {
            # Windows uses the entry by now, as for any display it has seen.
            $stays += $path; continue
        }
        Write-Host "Removed: HKLM\$path"
    }
    foreach ($path in $noted) { if ($stays -notcontains $path -and (Test-Key $path)) { throw "Still there: HKLM\$path" } }
    foreach ($path in $stays) { Write-Host "Stays, something else has written to it since: HKLM\$path" }
    if (Test-Key $Note) { $Base.DeleteSubKeyTree($Note) }
    $parent = Split-Path $Note
    $key = Open-Key $parent
    if ($key) { $empty = $key.ValueCount -eq 0 -and $key.SubKeyCount -eq 0; $key.Close(); if ($empty) { $Base.DeleteSubKey($parent) } }
}

# undo. Deletes only what is noted: an override of ours without a note is named, for the user to delete.
function Undo-Ours {
    $noted = Test-Key $Note
    if ($noted) { Remove-Ours }
    $left = @(Get-Entries | Where-Object { $_.Kind -eq 'ours' } | ForEach-Object { "HKLM\$($_.Override)" })
    if ($left) {
        throw ("Our override is still set, but the note that apply made it is lost, so it isn't deleted here:`n  $($left -join "`n  ")`n" +
            'By hand: start the registry editor (regedit), go to that key, and delete it: only EDID_OVERRIDE, not the keys above it. ' +
            'Then turn the headset off and on again.')
    }
    if ($noted) { 'Taken back. Now turn the headset off and on again, then look at: status' } else { 'Nothing of ours is set.' }
}

function Write-Block($Key, [string] $Name, [byte[]] $Block) { $Key.SetValue($Name, $Block, 'Binary') }

function Write-Ours($Change) {
    # Before anything is made: whatever happens from here on, undo knows.
    Set-Noted (@(Get-Noted) + $Change.NewKeys)
    foreach ($path in $Change.Paths) {
        $key = $Base.CreateSubKey("$path\Device Parameters\EDID_OVERRIDE")
        try {
            for ($b = 0; $b -lt $Change.Edid.Length / 128; $b++) {
                $block = New-Object byte[] 128
                [Array]::Copy($Change.Edid, 128 * $b, $block, 0, 128)
                Write-Block $key "$b" $block
            }
        } finally { $key.Close() }
    }
}

function Set-Ours($Change) {
    try { Write-Ours $Change } catch {
        $why = $_.Exception.Message
        try { Remove-Ours } catch { throw "Writing failed ($why), and so did taking it back ($($_.Exception.Message)). Run: undo" }
        throw "Writing failed, everything was taken back: $why"
    }
}

function Start-Action([string] $What) {
    switch ($What) {
        'status' { $said = @(Show-Status); $said; Save-Text 'status' $said }
        'show' { $change = Get-Change; Show-Change $change; Save-Edids $change.Headset; 'Nothing was changed.' }
        'apply' {
            Assert-Ready
            $change = Get-Change
            # Everything that can fail comes before the change, so that "NOT DONE" stays true.
            $said = @(Show-Change $change) + @(Save-Edids $change.Headset)
            $hint = @(Get-RestartHint)
            $said
            Set-Ours $change
            $done = @('Set. Now turn the headset off and on again, then look at: status') + $hint + 'Before SteamVR: undo, and turn the headset off and on again.'
            $done
            Save-Text 'apply' ($said + $done)
        }
        'undo' {
            Assert-Ready
            $hint = @(Get-RestartHint)
            $said = @(Undo-Ours)
            $said
            if ($said -like 'Taken back*') { $hint; Save-Text 'undo' ($said + $hint) }
        }
    }
}

# Only the functions, for the tests.
if ($MyInvocation.InvocationName -eq '.') { return }

try { Start-Action $Action } catch {
    Write-Host "NOT DONE: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
exit 0
