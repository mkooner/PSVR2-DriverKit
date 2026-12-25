<#
Lets Windows see the PS VR2's display on an NVIDIA card, so that monado-service can take it (direct mode without
SteamVR). Why and what is proven so far: headset-display.md.

  powershell -NoProfile -ExecutionPolicy Bypass -File headset-display.ps1 status   what is set and who sees the headset
  powershell -NoProfile -ExecutionPolicy Bypass -File headset-display.ps1 show     the exact change; changes nothing
  powershell -NoProfile -ExecutionPolicy Bypass -File headset-display.ps1 apply    makes it (as administrator)
  powershell -NoProfile -ExecutionPolicy Bypass -File headset-display.ps1 undo     takes it back (as administrator)

  -NewEntry   with show and apply: also for the DisplayPort output that the headset is on now, where Windows has no entry
              for it yet. Only if apply without it did nothing.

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
    [switch] $NewEntry
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

$Displays = 'SYSTEM\CurrentControlSet\Enum\DISPLAY'
$Headset = "$Displays\SNYC207"
$Own = 0x4D, 0xD9      # "SNY", as the headset says
$Other = 0x62, 0x54    # "XRT", also in comp_mswin_headset.cpp
$Product = 0x07, 0xC2
$Note = 'SOFTWARE\PSVR2DriverKit\HeadsetDisplay'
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
    public class Output { public uint Id, Target, CardLow; public int CardHigh; public byte[] Edid; }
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
    public static Output[] Connected() {
        if (F<Init>(0x0150e828)() != 0) throw new Exception("NVIDIA's driver didn't answer");
        IntPtr[] gpus = new IntPtr[64]; uint gpuCount;
        if (F<EnumGpus>(0xe5ac921f)(gpus, out gpuCount) != 0) throw new Exception("NVIDIA's driver lists no graphics card");
        GetIds getIds = F<GetIds>(0x785210a2); GetEdid getEdid = F<GetEdid>(0x37d32e69); GetInfo getInfo = F<GetInfo>(0xbae8aa5e);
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
    'NVIDIA''s driver:'
    $h = $null
    try {
        $h = Get-Headset
        $maker = 'SNY (its own)'; if (Test-Bytes $h.Edid 8 $Other) { $maker = 'XRT (ours)' }
        "  headset on output $($h.Target), maker $maker, version of Microsoft's headset block: $(Get-HeadsetBlockVersion $h.Edid)"
    } catch { "  $($_.Exception.Message)" }
    'Windows'' own list of displays:'
    try {
        [void][Windows.Devices.Display.Core.DisplayManager, Windows.Devices.Display.Core, ContentType = WindowsRuntime]
        $manager = [Windows.Devices.Display.Core.DisplayManager]::Create([Windows.Devices.Display.Core.DisplayManagerOptions]::None)
        $listed = 'NOT in the list'
        try {
            foreach ($t in $manager.GetCurrentTargets()) {
                if (-not $t.IsConnected) { continue }
                $monitor = $t.TryGetMonitor(); $name = 'no name'
                if ($monitor -and $monitor.DisplayName) { $name = $monitor.DisplayName }
                "  output $($t.AdapterRelativeId): $name ($($t.UsageKind))"
                $card = $t.Adapter.Id
                if ($h -and $t.AdapterRelativeId -eq $h.Target -and $card.LowPart -eq $h.CardLow -and $card.HighPart -eq $h.CardHigh) { $listed = "listed as $($t.UsageKind)" }
            }
        } finally { $manager.Dispose() }
        if ($h) { "The headset for Windows: $listed" }
    } catch { "  could not be read (needs Windows PowerShell 5.1): $($_.Exception.Message)" }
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
    [pscustomobject]@{ Paths = $paths; NewKeys = $keys; Edid = Get-ChangedEdid $h.Edid; Before = $h.Edid }
}

function Show-Change($Change) {
    foreach ($key in $Change.NewKeys) { "New key: HKLM\$key" }
    foreach ($path in $Change.Paths) {
        "In HKLM\$path\Device Parameters\EDID_OVERRIDE:"
        for ($b = 0; $b -lt $Change.Edid.Length / 128; $b++) { "  $b = REG_BINARY, 128 bytes, block $b of the headset's EDID" }
    }
    "Note for undo: HKLM\$Note"
    "Version of Microsoft's headset block, stays as it is: $(Get-HeadsetBlockVersion $Change.Before) (2 = a headset for other programs than Windows Mixed Reality)"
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
    if ($noted) { 'Taken back. Now turn the headset off and on again.' } else { 'Nothing of ours is set.' }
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

# Only the functions, for the tests.
if ($MyInvocation.InvocationName -eq '.') { return }

try {
    switch ($Action) {
        'status' { Show-Status }
        'show' { Show-Change (Get-Change); 'Nothing was changed.' }
        'apply' {
            Assert-Ready
            $change = Get-Change
            Show-Change $change
            Set-Ours $change
            'Set. Now turn the headset off and on again, then look at: status'
            'Before SteamVR: undo, and turn the headset off and on again.'
        }
        'undo' {
            Assert-Ready
            Undo-Ours
        }
    }
} catch {
    Write-Host "NOT DONE: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
exit 0
