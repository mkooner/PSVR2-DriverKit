# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# What DriverKit's Windows scripts share: where things are, files that are replaced in one step, JSON, programs and their
# consoles, connected devices. Not started by itself: the other scripts load it (". driverkit-common.ps1").
#
# PSVR2_TEST_ROOT (windows\tests only): a folder with stand-ins. Only programs running from it are seen or ended, the
# registry isn't read, devices come from <root>\devices.txt, the active OpenXR runtime from <root>\active_runtime.txt.
# PSVR2_TEST_SESSION (with it): the number of the Windows session the scripts take for their own.

$ErrorActionPreference = 'Stop'
$DkUtf8 = New-Object Text.UTF8Encoding($false)
$DkTest = $env:PSVR2_TEST_ROOT
# The app keeps what a script says in a UTF-8 file; a terminal's own encoding is left alone.
if ([Console]::IsOutputRedirected -and [Console]::IsInputRedirected) { try { [Console]::OutputEncoding = $DkUtf8 } catch { Write-Verbose "$_" } }

function Say([string] $Text = '') { Write-Host $Text }

#
# Places. The kit is the folder with logs\, tools\ and analysis\ in it: the repository (the scripts are in windows\ there),
# or an installed kit (the scripts are in it, helpers in tools\).
#
$DkKit = $PSScriptRoot
if ((Split-Path -Leaf $DkKit) -in 'windows', 'tools') { $DkKit = Split-Path $DkKit }
$DkLogs = Join-Path $DkKit 'logs'
$DkLocal = if ($env:LOCALAPPDATA) { $env:LOCALAPPDATA } else { Join-Path $env:USERPROFILE 'AppData\Local' }
$DkConfig = Join-Path $DkLocal 'PSVR2-DriverKit' # Linux: ~/.config/PSVR2-DriverKit
# The file SteamVR reads its drivers from; DriverKit's record of a session and its locks are beside it.
$DkVrPath = if ($env:VR_PATHREG_OVERRIDE) { $env:VR_PATHREG_OVERRIDE } else { Join-Path $DkLocal 'openvr\openvrpaths.vrpath' }

# A file of the kit, wherever this kit has it; $null: not there.
function Find-KitFile([string] $Name) {
    foreach ($d in $PSScriptRoot, $DkKit, "$DkKit\windows", "$DkKit\tools", "$DkKit\windows\tools\bin") {
        $f = Join-Path $d $Name
        if (Test-Path -LiteralPath $f -PathType Leaf) { return $f }
    }
}

# The first of these that is in @p Folder; $null: none.
function Find-In([string] $Folder, [string[]] $Names) {
    foreach ($n in $Names) { $f = Join-Path $Folder $n; if (Test-Path -LiteralPath $f) { return $f } }
}

function Test-SamePath([string] $A, [string] $B) {
    if (-not $A -or -not $B) { return $false }
    try { return [IO.Path]::GetFullPath($A).TrimEnd('\', '/') -ieq [IO.Path]::GetFullPath($B).TrimEnd('\', '/') } catch { return $A -ieq $B }
}

# KEY=value or KEY="value" lines ($null: the key isn't there). Backslashes are plain characters.
function Get-EnvFileValue([string] $File, [string] $Key) {
    if (-not (Test-Path -LiteralPath $File -PathType Leaf)) { return $null }
    $found = $null
    foreach ($l in [IO.File]::ReadAllLines($File)) {
        $i = $l.IndexOf('=')
        if ($i -gt 0 -and $l.Substring(0, $i).Trim() -ceq $Key) { $found = $l.Substring($i + 1).Trim().Trim('"') }
    }
    return $found
}

# Where the driver is: MONADO_BUILD, else what DriverKit's Driver tab recorded, else a developer's build next to the kit.
function Get-DriverFolder {
    if ($env:MONADO_BUILD) { return $env:MONADO_BUILD }
    $b = Get-EnvFileValue (Join-Path $DkConfig 'driver.env') 'MONADO_BUILD'
    if ($b -and (Test-Path -LiteralPath $b -PathType Container)) { return $b }
    return Join-Path $DkKit '..\trial\build'
}
# Both an installed driver and a build folder.
function Find-Service([string] $Build) { Find-In $Build 'bin\monado-service.exe', 'src\xrt\targets\service\monado-service.exe' }
function Find-Manifest([string] $Build) { Find-In $Build 'openxr_monado.json', 'bin\openxr_monado.json', 'openxr_monado-dev.json' }

# A variable is on, off or unset, as the shell's ${NAME:-default}.
function Get-Var([string] $Name, [string] $Default = '') {
    $v = [Environment]::GetEnvironmentVariable($Name)
    if ($v) { $v } else { $Default }
}
# The same for a number of seconds.
function Get-Seconds([string] $Name, [double] $Default) {
    $v = Get-Var $Name; $n = 0.0
    if (-not $v) { return $Default }
    if ([double]::TryParse($v, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref] $n) -and $n -ge 0 -and $n -le 86400) { return $n }
    Say "  [??] $Name=$v isn't a number of seconds: using $Default"
    return $Default
}
function Set-Var([string] $Name, $Value) { [Environment]::SetEnvironmentVariable($Name, $(if ($null -eq $Value) { $null } else { [string] $Value })) }
# All of them back to how they were in @p Was ([Environment]::GetEnvironmentVariables()): in an open PowerShell window that goes on
# after a script, the script's variables are the window's.
function Reset-Variables([Collections.IDictionary] $Was) {
    $now = [Environment]::GetEnvironmentVariables()
    foreach ($n in @($now.Keys)) { if (-not $Was.ContainsKey($n)) { Set-Var $n $null } }
    foreach ($n in $Was.Keys) {
        if ($now.ContainsKey($n) -and $now[$n] -ceq $Was[$n]) { continue }
        # (One that is there but empty: .NET would delete it.)
        if ($Was[$n]) { Set-Var $n $Was[$n] } else { Import-DkNative; [DkNative]::SetEmpty($n) }
    }
}

#
# Files.
#
# Replaces the file in one step: a reader (SteamVR, a game) never sees half of it. Its permissions stay.
function Write-FileBytes([string] $Path, [byte[]] $Bytes) {
    $dir = Split-Path $Path
    if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force $dir | Out-Null }
    $tmp = Join-Path $dir ".psvr2-$PID-$(Split-Path -Leaf $Path)"
    try {
        $f = [IO.File]::Create($tmp)
        try { $f.Write($Bytes, 0, $Bytes.Length); $f.Flush($true) } finally { $f.Dispose() }
        for ($try = 1; ; $try++) {
            try {
                if ([IO.File]::Exists($Path)) { [IO.File]::Replace($tmp, $Path, [NullString]::Value) } else { [IO.File]::Move($tmp, $Path) }
                return
            } catch {
                # Someone reads it right now (Windows says "in use" or "access denied"): again. Read-only: that stays so.
                $readOnly = [IO.File]::Exists($Path) -and ([IO.File]::GetAttributes($Path) -band [IO.FileAttributes]::ReadOnly)
                if ($readOnly) { throw "$Path is read-only: right-click it, Properties, and take the tick off Read-only" }
                if ($try -ge 10) { throw }
                Start-Sleep -Milliseconds 200
            }
        }
    } finally {
        if ([IO.File]::Exists($tmp)) { [IO.File]::Delete($tmp) }
    }
}
function Write-FileText([string] $Path, [string] $Text) { Write-FileBytes $Path $DkUtf8.GetBytes($Text) }

# Copies a file that a program may have open for writing (SteamVR's logs).
function Copy-OpenFile([string] $From, [string] $To, [switch] $Append) {
    $in = New-Object IO.FileStream($From, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
    try {
        $out = New-Object IO.FileStream($To, $(if ($Append) { [IO.FileMode]::Append } else { [IO.FileMode]::Create }))
        try { $in.CopyTo($out) } finally { $out.Dispose() }
    } finally { $in.Dispose() }
}
# Only one program at a time gets this lock ($null: another had it all that time). Windows takes it back when the program
# ends, however it ends. Throws if the file can't be made at all (no write access to its folder).
function Enter-Lock([string] $File, [double] $Seconds) {
    $end = [DateTime]::UtcNow.AddSeconds($Seconds)
    while ($true) {
        try { return [IO.FileStream]::new($File, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 1, [IO.FileOptions]::DeleteOnClose) }
        catch {
            if ([DateTime]::UtcNow -ge $end) {
                $e = $_.Exception.GetBaseException()
                if (($e.HResult -band 0xFFFF) -in 32, 33) { return $null } # in use, by Windows' error codes
                throw "DriverKit can't write in $(Split-Path $File): $($e.Message)"
            }
        }
        Start-Sleep -Milliseconds 100
    }
}
# Has a program this lock right now? (A file that a power cut left there isn't one, and goes away here.)
function Test-Held([string] $File) {
    if (-not (Test-Path -LiteralPath $File)) { return $false }
    try { $l = Enter-Lock $File 0 } catch { return $false }
    if ($l) { $l.Dispose(); return $false }
    return $true
}
# launch-steamvr.ps1 sets this event of Windows' when it has ended by itself. It only exists while a stop-steamvr.ps1 waits for
# that, which can so tell it from one that was killed.
function Get-EndedName([string] $State) { return "Local\psvr2-driverkit-ended-$(Get-Hash $DkUtf8.GetBytes($State.ToLowerInvariant()))" }
function Get-Hash([byte[]] $Bytes) {
    $h = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($h.ComputeHash($Bytes)).Replace('-', '') } finally { $h.Dispose() }
}

#
# JSON. PowerShell 5.1's own cmdlets lose digits, cut deep objects and fail on keys that differ only in case.
#
function ConvertFrom-JsonText([string] $Text) {
    Add-Type -AssemblyName System.Web.Extensions
    $s = New-Object Web.Script.Serialization.JavaScriptSerializer
    $s.MaxJsonLength = [int]::MaxValue
    # "\/" is the same as "/", but this reader makes a date of "\/Date(1)\/".
    $plain = [regex]::Replace($Text.TrimStart([char] 0xFEFF), '(?<!\\)((?:\\\\)*)\\/', '$1/')
    return $s.DeserializeObject($plain)
}
function Read-Json([string] $Path) {
    try { $text = [IO.File]::ReadAllText($Path) } catch { throw "${Path}: $($_.Exception.GetBaseException().Message)" }
    try { $data = ConvertFrom-JsonText $text } catch { throw "$Path isn't valid JSON: SteamVR and games can't read it" }
    if ($data -isnot [Collections.IDictionary]) { throw "$Path isn't a JSON object" }
    return $data
}
# A file as it is now: its bytes and what is in it, or the problem: 'is gone', 'is empty', 'is damaged' (looked at again for
# some seconds: it may be being written), 'locked' (Why says it).
function Get-JsonNow([string] $File) {
    for ($try = 1; ; $try++) {
        $r = @{ Bytes = $null; Data = $null; Problem = ''; Why = '' }
        try {
            $r.Bytes = [IO.File]::ReadAllBytes($File)
            if (-not $r.Bytes.Length) { $r.Problem = 'is empty' }
            else {
                $data = try { ConvertFrom-JsonText $DkUtf8.GetString($r.Bytes) } catch { $null }
                if ($data -is [Collections.IDictionary]) { $r.Data = $data; return $r }
                $r.Problem = 'is damaged'
            }
        } catch {
            $e = $_.Exception.GetBaseException()
            if ($e -is [IO.FileNotFoundException] -or $e -is [IO.DirectoryNotFoundException]) { $r.Problem = 'is gone' } else { $r.Problem = 'locked'; $r.Why = $e.Message }
        }
        if ($try -ge 10) { return $r }
        Start-Sleep -Milliseconds 300
    }
}
function New-Object2 { New-Object 'Collections.Generic.Dictionary[string,object]' }
function ConvertTo-JsonText($Data) { Import-DkNative; return [DkJson]::Write($Data) + "`n" }

#
# Programs.
#
$DkSession = if ($DkTest -and $env:PSVR2_TEST_SESSION) { [int] $env:PSVR2_TEST_SESSION } else { [Diagnostics.Process]::GetCurrentProcess().SessionId }
# SteamVR's helpers with names that another program could have as well: they only count from the folder that vrserver.exe is in.
$DkHelpers = 'vrstartup', 'restarthelper'
# Those of this Windows session: the ones we may end. $AnySession: those of everyone who is signed in, only to know of them.
function Get-Running([string[]] $Names, [switch] $AnySession) {
    foreach ($p in @(Get-Process -Name $Names -ErrorAction SilentlyContinue)) {
        if (-not $AnySession -and $p.SessionId -ne $DkSession) { continue }
        if ($DkTest) {
            $path = try { $p.MainModule.FileName } catch { '' }
            if (-not $path -or -not $path.StartsWith("$DkTest\", [StringComparison]::OrdinalIgnoreCase)) { continue }
        }
        if ($p.ProcessName -in $DkHelpers) {
            $path = try { $p.MainModule.FileName } catch { '' }
            if (-not $path -or -not [IO.File]::Exists((Join-Path (Split-Path $path) 'vrserver.exe'))) { continue }
        }
        $p
    }
}
function Test-Running([string[]] $Names, [switch] $AnySession) { return @(Get-Running $Names -AnySession:$AnySession).Count -gt 0 }
$DkSteamVR = 'vrserver', 'vrmonitor'
# The same while it starts (vrstartup) or restarts itself (restarthelper waits for the old one to end, then starts the new one).
$DkSteamVRAny = $DkSteamVR + 'vrstartup', 'restarthelper'
$DkSteamVRAll = $DkSteamVRAny + 'vrcompositor', 'vrdashboard', 'vrwebhelper'
# So many seconds without any of $DkSteamVRAny mean that SteamVR was closed and isn't restarting. Most of a restart is covered
# by restarthelper; this is for the moment between it and the new SteamVR. That moment hasn't been timed. 10 s is longer than
# the slowest step of a start in SteamVR's own logs (3.9 to 8.7 s until vrmonitor was there, nine starts on 2026-12-24).
$DkQuiet = 10
# In words, if SteamVR runs for anyone on this PC (its settings are one file for all of them); '': it doesn't. @p And: more about
# it. $Refuse: with what to do about it, for a script that can't go on.
function Get-SteamVRText([string] $And = '', [switch] $Refuse) {
    $all = @(Get-Running $DkSteamVRAny -AnySession)
    if (-not $all.Count) { return '' }
    if (@($all | Where-Object { $_.SessionId -eq $DkSession }).Count) { return "SteamVR is running$And$(if ($Refuse) { ': close it first' })" }
    return "SteamVR is running for another user who is signed in on this PC$And$(if ($Refuse) { ': that user has to close it or sign out first' })"
}
# What SteamVR's log in @p Folder says since the vrserver that runs now started; nothing: not a word of it (yet).
function Get-ServerLog([string] $Folder) {
    if (-not $Folder -or -not (Test-Path -LiteralPath "$Folder\vrserver.txt")) { return }
    Import-DkNative
    try { $all = (New-Object DkLog "$Folder\vrserver.txt").Lines } catch { return }
    $ids = @(Get-Running 'vrserver' | ForEach-Object { $_.Id }); $first = -1
    for ($i = 0; $i -lt $all.Count; $i++) { if ($all[$i] -match 'vrserver \S+ startup with PID=(\d+)' -and [int] $Matches[1] -in $ids) { $first = $i } }
    if ($first -ge 0) { $all[$first..($all.Count - 1)] }
}
# What the user can do when the scripts can't put SteamVR's setup back. @p Folder: where SteamVR's driver list is.
function Show-ByHand([string] $Folder) {
    Say '  By hand, in SteamVR (start it from Steam):'
    Say '    - Settings (Advanced Settings: Show) > Startup / Shutdown > Manage Add-Ons: switch playstation_vr2 on, and'
    Say '      every other add-on that you use and that is off. Switch monado_psvr2 off.'
    Say '    - Settings > Video: set Refresh Rate and Render Resolution as you had them. Then restart SteamVR.'
    Say "  Or with SteamVR's files, as they were before each start: $DkLogs\*.backup-<date>-<time>"
    Say '    - Close SteamVR. Take the newest ones from before the trouble, without ".backup-..." in the name:'
    Say "      steamvr.vrsettings belongs in Steam's config folder, openvrpaths.vrpath in $Folder."
    Say '    - Then delete every file there whose name starts with openvrpaths.vrpath.psvr2-driverkit-session.'
}

# One argument for a command line, as Windows programs take it apart.
function Get-Quoted([string] $Arg) {
    if ($Arg -and $Arg -notmatch '[\s"]') { return $Arg }
    return '"' + (($Arg -replace '(\\*)"', '$1$1\"') -replace '(\\+)$', '$1$1') + '"'
}
function Join-Arguments([string[]] $List) { return (@($List | ForEach-Object { Get-Quoted $_ }) -join ' ') }

# Starts a program without a window but with a console of its own (Send-Console reaches it there), output in files.
function Start-Quiet([string] $Exe, [string[]] $Arguments, [string] $Out, [string] $Err = $Out, [string] $Folder = '') {
    Import-DkNative
    if (-not $Folder) { $Folder = Split-Path $Exe }
    return [DkNative]::Start($Exe, (Join-Arguments (@($Exe) + $Arguments)), $Folder, $Out, $Err)
}
$DkPowerShell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
function Start-QuietScript([string] $Script, [string[]] $Arguments, [string] $Out, [string] $Err = $Out) {
    return Start-Quiet $DkPowerShell (@('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $Script) + $Arguments) $Out $Err $DkKit
}

# Ctrl+C ('CtrlC', as kill -INT) or a key press ('Key') in the console of a program started with Start-Quiet. A program can
# only be in one console at a time, so a second PowerShell goes there. True: it was sent.
function Send-Console([Diagnostics.Process] $Process, [string] $What) {
    if ($Process.HasExited) { return $false }
    $h = Start-QuietScript (Find-KitFile 'send-console.ps1') @('-What', $What, '-Id', $Process.Id) $null
    return $h.WaitForExit(20000) -and $h.ExitCode -eq 0
}
# Ends a program started with Start-Quiet: asks it, waits, then by force.
function Stop-Quiet([Diagnostics.Process] $Process, [string] $What = 'CtrlC', [int] $Seconds = 10) {
    if (-not $Process -or $Process.HasExited) { return $true }
    $sent = Send-Console $Process $What
    if ($sent -and $Process.WaitForExit($Seconds * 1000)) { return $true }
    if (-not $Process.HasExited) { try { $Process.Kill(); $null = $Process.WaitForExit(5000) } catch { Write-Verbose "$_" } }
    return $false
}

# Python with numpy, for the analysis scripts; $null: none. (Windows' own "python3" may only open the Store.)
$script:DkPython = $null
function Find-Python([switch] $NumPy) {
    if (-not $script:DkPython) {
        $script:DkPython = @{ Exe = $null; NumPy = $false }
        foreach ($c in $env:PYTHON, 'python', 'python3', 'py') {
            $cmd = if ($c) { Get-Command $c -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1 }
            if (-not $cmd -or ((Get-Item -LiteralPath $cmd.Source -ErrorAction SilentlyContinue).Length -eq 0)) { continue }
            $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
            try { $said = & $cmd.Source -I -c "import sys`ntry:`n import numpy`n n = 1`nexcept ImportError:`n n = 0`nprint(n, sys.executable)" 2>$null } finally { $ErrorActionPreference = $old }
            if ($LASTEXITCODE -ne 0 -or "$said" -notmatch '^([01]) (.+)$') { continue }
            if (-not $script:DkPython.Exe -or $Matches[1] -eq '1') { $script:DkPython = @{ Exe = $Matches[2].Trim(); NumPy = $Matches[1] -eq '1' } }
            if ($script:DkPython.NumPy) { break }
        }
    }
    if ($NumPy -and -not $script:DkPython.NumPy) { return $null }
    return $script:DkPython.Exe
}
# Runs one of the kit's Python analyses: its lines, or one that says why not.
function Invoke-Analysis([string] $Script, [string[]] $Arguments) {
    $file = Join-Path $DkKit $Script
    $py = Find-Python -NumPy
    if (-not (Test-Path -LiteralPath $file)) { return "  [??] $Script isn't in this kit: not analysed" }
    if (-not $py) { return "  [??] not analysed: that needs Python with numpy (python.org, then: python -m pip install numpy). Later: python `"$file`" $(Join-Arguments $Arguments)" }
    $oldEnc = [Environment]::GetEnvironmentVariable('PYTHONIOENCODING'); $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $py -I -X utf8 $file @Arguments 2>&1 | ForEach-Object { "$_" } } finally { Set-Var 'PYTHONIOENCODING' $oldEnc; $ErrorActionPreference = $old }
}

#
# Devices: Windows' list of them. Nothing is opened.
#
$script:DkDevices = $null
function Get-SonyDevices([switch] $Again) {
    if ($null -eq $script:DkDevices -or $Again) {
        $script:DkDevices = @(if ($DkTest) {
                foreach ($l in [IO.File]::ReadAllLines("$DkTest\devices.txt")) {
                    $x = $l.Split('|')
                    if ($x.Count -eq 3) { [pscustomobject] @{ Present = $x[0] -eq '1'; FriendlyName = $x[1]; InstanceId = $x[2] } }
                }
            } else {
                Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match 'VID[_&](0002)?054C|BTHENUM\\DEV_' -or $_.Class -eq 'Bluetooth' }
            })
    }
    return $script:DkDevices
}
function Test-Headset { return @(Get-SonyDevices | Where-Object { $_.Present -and $_.InstanceId -match '^USB\\VID_054C&PID_0CDE' }).Count -gt 0 }
function Test-BluetoothAdapter { return @(Get-SonyDevices | Where-Object { $_.Present -and $_.InstanceId -match '^BTH\\MS_BTHBRB' }).Count -gt 0 }
# The Sense controllers Windows knows: left and right, how they're connected ('Bluetooth', 'USB' or ''), and their address.
function Get-SenseControllers {
    $d = @(Get-SonyDevices)
    foreach ($c in @(@('left', '0E45'), @('right', '0E46'))) {
        $bt = @($d | Where-Object { $_.InstanceId -match "^BTHENUM\\\{00001124.*PID&$($c[1])" })
        $link = if ($d | Where-Object { $_.Present -and $_.InstanceId -match "^USB\\VID_054C&PID_$($c[1])" }) { 'USB' }
        elseif ($d | Where-Object { $_.Present -and $_.InstanceId -match "^HID\\\{00001124.*PID&$($c[1])" }) { 'Bluetooth' } else { '' }
        $mac = if ($bt.Count -and $bt[0].InstanceId -match '&([0-9A-F]{12})_C') { $Matches[1] } else { '' }
        if ($bt.Count -or $link) { [pscustomobject] @{ Side = $c[0]; Id = $c[1]; Link = $link; Address = $mac } }
    }
}

#
# Windows' own functions.
#
function Import-DkNative {
    if ('DkNative' -as [type]) { return }
    Add-Type -ReferencedAssemblies 'System.Core' -TypeDefinition @'
using System;
using System.Collections;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Management.Automation;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

public static class DkJson {
    public static string Write(object o) { var b = new StringBuilder(); Put(b, o, ""); return b.ToString(); }
    static void Put(StringBuilder b, object o, string pad) {
        if (o == System.Management.Automation.Internal.AutomationNull.Value) o = null; // PowerShell's "nothing"
        if (o is PSObject) o = ((PSObject)o).BaseObject;
        string s = o as string; var d = o as IDictionary; var l = o as IEnumerable; string sep = "";
        if (o == null) b.Append("null");
        else if (o is bool) b.Append((bool)o ? "true" : "false");
        else if (s != null) Text(b, s);
        else if (d != null) {
            b.Append('{');
            foreach (DictionaryEntry e in d) { b.Append(sep).Append('\n').Append(pad).Append('\t'); Text(b, (string)e.Key); b.Append(": "); Put(b, e.Value, pad + "\t"); sep = ","; }
            if (sep != "") b.Append('\n').Append(pad);
            b.Append('}');
        } else if (l != null) {
            b.Append('[');
            foreach (object e in l) { b.Append(sep).Append('\n').Append(pad).Append('\t'); Put(b, e, pad + "\t"); sep = ","; }
            if (sep != "") b.Append('\n').Append(pad);
            b.Append(']');
        } else if (o is double) b.Append(((double)o).ToString("R", CultureInfo.InvariantCulture));
        else b.Append(((IFormattable)o).ToString(null, CultureInfo.InvariantCulture));
    }
    static void Text(StringBuilder b, string s) {
        b.Append('"');
        foreach (char c in s) {
            if (c == '"' || c == '\\') b.Append('\\').Append(c);
            else if (c == '\n') b.Append("\\n"); else if (c == '\r') b.Append("\\r"); else if (c == '\t') b.Append("\\t");
            else if (c < ' ') b.Append("\\u").Append(((int)c).ToString("x4")); else b.Append(c);
        }
        b.Append('"');
    }
}

// A log as grep sees it, read once.
public class DkLog {
    public string[] Lines; Dictionary<string, Regex> made = new Dictionary<string, Regex>();
    public DkLog(string path) {
        var all = new List<string>();
        using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
        using (var r = new StreamReader(f, new UTF8Encoding(false))) { string l; while ((l = r.ReadLine()) != null) all.Add(l); }
        Lines = all.ToArray();
    }
    Regex Get(string p) {
        Regex r;
        if (!made.TryGetValue(p, out r)) { r = new Regex(p, RegexOptions.CultureInvariant | RegexOptions.Compiled); made[p] = r; }
        return r;
    }
    public int Count(string p) { var r = Get(p); int n = 0; foreach (var l in Lines) if (r.IsMatch(l)) n++; return n; }
    public string[] Grep(string p) { var r = Get(p); return Array.FindAll(Lines, l => r.IsMatch(l)); }
}

public static class DkNative {
    // ---- starting a program, output in files (null: nowhere) ----
    [StructLayout(LayoutKind.Sequential)] struct SECURITY { public int n; public IntPtr sd; public int inherit; }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct STARTUP {
        public int cb; public string r1, desktop, title; public int x, y, xs, ys, xc, yc, fill, flags; public short show, r2; public IntPtr r3, i, o, e;
    }
    [StructLayout(LayoutKind.Sequential)] struct PROCINFO { public IntPtr p, t; public int pid, tid; }
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool CreateProcessW(string app, StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string dir, ref STARTUP si, out PROCINFO pi);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CreateFileW(string n, uint access, uint share, ref SECURITY sa, uint how, uint f, IntPtr t);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    static readonly IntPtr Bad = new IntPtr(-1);
    static IntPtr Open(string file, bool write) {
        var sa = new SECURITY(); sa.n = Marshal.SizeOf(typeof(SECURITY)); sa.inherit = 1;
        bool nul = string.IsNullOrEmpty(file);
        IntPtr h = CreateFileW(nul ? "NUL" : file, write ? 0x40000000u : 0x80000000u, 7, ref sa, nul ? 3u : 2u, 0x80, IntPtr.Zero);
        if (h == Bad) throw new Win32Exception(Marshal.GetLastWin32Error(), "can't write " + file);
        return h;
    }
    public static Process Start(string exe, string commandLine, string dir, string outFile, string errFile) {
        IntPtr i = Open(null, false), o = Open(outFile, true), e = errFile == outFile ? o : Open(errFile, true);
        try {
            var si = new STARTUP(); si.cb = Marshal.SizeOf(typeof(STARTUP)); si.flags = 0x100; si.i = i; si.o = o; si.e = e;
            PROCINFO pi;
            if (!CreateProcessW(exe, new StringBuilder(commandLine), IntPtr.Zero, IntPtr.Zero, true, 0x08000000, IntPtr.Zero, string.IsNullOrEmpty(dir) ? null : dir, ref si, out pi))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "can't start " + exe + ": " + new Win32Exception(Marshal.GetLastWin32Error()).Message);
            try { var p = Process.GetProcessById(pi.pid); var keep = p.Handle; return p; } // (the handle keeps the exit code)
            finally { CloseHandle(pi.t); CloseHandle(pi.p); }
        } finally { CloseHandle(i); CloseHandle(o); if (e != o) CloseHandle(e); }
    }

    // The program that started this one, also if that has ended since; 0: Windows doesn't say.
    [DllImport("ntdll.dll")] static extern int NtQueryInformationProcess(IntPtr h, int what, [Out] IntPtr[] info, int n, out int got);
    [DllImport("kernel32.dll")] static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    public static int Parent(int pid) {
        IntPtr h = OpenProcess(0x1000, false, pid); if (h == IntPtr.Zero) return 0;
        try { var i = new IntPtr[6]; int got; return NtQueryInformationProcess(h, 0, i, 6 * IntPtr.Size, out got) == 0 ? (int)i[5].ToInt64() : 0; } finally { CloseHandle(h); }
    }

    // A variable that is there and empty.
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool SetEnvironmentVariableW(string name, string value);
    public static void SetEmpty(string name) { SetEnvironmentVariableW(name, ""); }

    // ---- Ctrl+C: noted instead of ending the script, as a shell script's trap ----
    delegate bool Handler(uint type);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetConsoleCtrlHandler(Handler h, bool add);
    [DllImport("kernel32.dll", SetLastError = true, EntryPoint = "SetConsoleCtrlHandler")] static extern bool IgnoreCtrl(IntPtr h, bool add);
    static Handler handler; public static volatile bool Interrupted;
    static bool Note(uint type) { if (type > 1) return false; Interrupted = true; return true; } // Ctrl+C and Ctrl+Break
    public static void CatchCtrlC() { if (handler == null) { IgnoreCtrl(IntPtr.Zero, false); handler = Note; SetConsoleCtrlHandler(handler, true); } }
    public static void ReleaseCtrlC() { if (handler != null) { SetConsoleCtrlHandler(handler, false); handler = null; } Interrupted = false; }

    // ---- another program's console (send-console.ps1) ----
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool FreeConsole();
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AttachConsole(uint pid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GenerateConsoleCtrlEvent(uint type, uint group);
    [StructLayout(LayoutKind.Explicit, Size = 20)] struct INPUT_RECORD {
        [FieldOffset(0)] public ushort EventType; [FieldOffset(4)] public int KeyDown; [FieldOffset(8)] public ushort Repeat;
        [FieldOffset(10)] public ushort Vk; [FieldOffset(12)] public ushort Scan; [FieldOffset(14)] public ushort Char; [FieldOffset(16)] public uint Control;
    }
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool WriteConsoleInputW(IntPtr h, INPUT_RECORD[] r, uint n, out uint written);
    // 0 or Windows' error code.
    public static int CtrlC(uint pid) {
        FreeConsole();
        if (!AttachConsole(pid)) return Marshal.GetLastWin32Error();
        IgnoreCtrl(IntPtr.Zero, true); // everyone in that console gets it, this program too
        if (!GenerateConsoleCtrlEvent(0, 0)) return Marshal.GetLastWin32Error();
        System.Threading.Thread.Sleep(300); // (leaving at once could take it along)
        return 0;
    }
    public static int Key(uint pid) {
        FreeConsole();
        if (!AttachConsole(pid)) return Marshal.GetLastWin32Error();
        var sa = new SECURITY(); sa.n = Marshal.SizeOf(typeof(SECURITY));
        IntPtr h = CreateFileW("CONIN$", 0xC0000000, 3, ref sa, 3, 0, IntPtr.Zero);
        if (h == Bad) return Marshal.GetLastWin32Error();
        var r = new INPUT_RECORD[2];
        for (int i = 0; i < 2; i++) { r[i].EventType = 1; r[i].KeyDown = 1 - i; r[i].Repeat = 1; r[i].Vk = 0x0D; r[i].Scan = 0x1C; r[i].Char = (ushort)13; }
        uint n; return WriteConsoleInputW(h, r, 2, out n) && n == 2 ? 0 : Math.Max(1, Marshal.GetLastWin32Error());
    }

    // ---- windows ----
    delegate bool EnumProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc p, IntPtr l);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", SetLastError = true)] static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    // Asks the visible windows of these programs to close, as their X does. How many were asked.
    public static int CloseWindows(int[] pids) {
        int n = 0;
        EnumWindows((h, l) => { uint pid; GetWindowThreadProcessId(h, out pid); if (Array.IndexOf(pids, (int)pid) >= 0 && IsWindowVisible(h) && PostMessageW(h, 0x10, IntPtr.Zero, IntPtr.Zero)) n++; return true; }, IntPtr.Zero);
        return n;
    }

    // ---- named pipes: only the list of them ----
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct FIND {
        public uint a; public System.Runtime.InteropServices.ComTypes.FILETIME c, l, w; public uint sh, sl, r0, r1;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string name; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 14)] public string alt;
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr FindFirstFileW(string p, out FIND d);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool FindNextFileW(IntPtr h, out FIND d);
    [DllImport("kernel32.dll")] static extern bool FindClose(IntPtr h);
    public static bool HasPipe(string part) {
        FIND d; IntPtr h = FindFirstFileW(@"\\.\pipe\*", out d); if (h == Bad) return false;
        try { do { if (d.name.IndexOf(part, StringComparison.OrdinalIgnoreCase) >= 0) return true; } while (FindNextFileW(h, out d)); return false; } finally { FindClose(h); }
    }

    // ---- can the driver be loaded ----
    [DllImport("kernel32.dll")] static extern uint SetErrorMode(uint m);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr LoadLibraryExW(string f, IntPtr r, uint flags);
    public static int Load(string dll) { SetErrorMode(0x8003); return LoadLibraryExW(dll, IntPtr.Zero, 8) != IntPtr.Zero ? 0 : Math.Max(1, Marshal.GetLastWin32Error()); }

    // ---- where a new file really ends up ----
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern uint GetFinalPathNameByHandleW(IntPtr h, StringBuilder b, uint n, uint flags);
    // Makes this file, asks Windows for its real path, and takes it away again.
    public static string FinalPath(string file) {
        var sa = new SECURITY(); sa.n = Marshal.SizeOf(typeof(SECURITY));
        IntPtr h = CreateFileW(file, 0x40010000u, 7, ref sa, 1, 0x04000000u, IntPtr.Zero); // write and delete; only a new one; gone when closed
        if (h == Bad) throw new Win32Exception(Marshal.GetLastWin32Error());
        try {
            var b = new StringBuilder(32768); uint n = GetFinalPathNameByHandleW(h, b, (uint)b.Capacity, 0);
            if (n == 0 || n >= b.Capacity) throw new Win32Exception(Marshal.GetLastWin32Error());
            string s = b.ToString(); return s.StartsWith(@"\\?\UNC\") ? @"\\" + s.Substring(8) : s.StartsWith(@"\\?\") ? s.Substring(4) : s;
        } finally { CloseHandle(h); }
    }

    // ---- Bluetooth: disconnect a device (it stays paired) ----
    [StructLayout(LayoutKind.Sequential)] struct RADIOS { public int n; }
    [DllImport("bthprops.cpl", SetLastError = true)] static extern IntPtr BluetoothFindFirstRadio(ref RADIOS p, out IntPtr radio);
    [DllImport("bthprops.cpl", SetLastError = true)] static extern bool BluetoothFindNextRadio(IntPtr f, out IntPtr radio);
    [DllImport("bthprops.cpl", SetLastError = true)] static extern bool BluetoothFindRadioClose(IntPtr f);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(IntPtr h, uint code, ref long i, int ni, IntPtr o, int no, out int got, IntPtr ov);
    // 0 or Windows' error code: IOCTL_BTH_DISCONNECT_DEVICE on every adapter until one had it.
    public static int Disconnect(string address) {
        long a = Convert.ToInt64(address, 16); var p = new RADIOS(); p.n = Marshal.SizeOf(typeof(RADIOS)); IntPtr radio; int got, err;
        IntPtr f = BluetoothFindFirstRadio(ref p, out radio); if (f == IntPtr.Zero) return Math.Max(1, Marshal.GetLastWin32Error());
        do { bool ok = DeviceIoControl(radio, 0x41000C, ref a, 8, IntPtr.Zero, 0, out got, IntPtr.Zero); err = ok ? 0 : Math.Max(1, Marshal.GetLastWin32Error()); CloseHandle(radio); } while (err != 0 && BluetoothFindNextRadio(f, out radio));
        BluetoothFindRadioClose(f); return err;
    }
}
'@
}
