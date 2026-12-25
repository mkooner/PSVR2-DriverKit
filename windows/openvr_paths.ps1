# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of tools/openvr_paths.py: SteamVR's registration file (which runtime games reach, which drivers SteamVR
# loads), and our driver in SteamVR for one session. No Python needed.
#
#   openvr_paths.ps1 path                                       the file SteamVR reads
#   openvr_paths.ps1 find-steamvr                               SteamVR's folder, in any Steam library
#   openvr_paths.ps1 dir config|log                             SteamVR's config or log folder
#   openvr_paths.ps1 start -Plugin P -SteamVR S -State F [-RefreshHz 89.91] [-Session <id>] [-Stamp <time>]
#                                                               only our driver for this session, S as the runtime; copies
#                                                               of both files, and of the room setup (never put back by a
#                                                               script), go to logs\ first (*.backup-<time>)
#   openvr_paths.ps1 end -State F [-Session <id>]               take that back; what others changed meanwhile stays. With an
#                                                               id only that session's changes
#   openvr_paths.ps1 check -SteamVR S                           what would keep games from reaching SteamVR
#   openvr_paths.ps1 guard -State F -Session <id>               waits until that launcher is done (its lock F.running is free:
#                                                               Windows sees to that) and SteamVR has closed, then "end"
#                                                               if the launcher couldn't, again and again until it's done;
#                                                               its log: logs\restore-<id>.log (by launch-steamvr.ps1)
#
# How only our driver runs: SteamVR keeps an on/off switch per driver in steamvr.vrsettings ("driver_<name>": "enable"),
# the one under Settings > Startup/Shutdown > Manage Add-Ons. "start" puts ours first on the list of drivers and switches the other external
# ones (Sony's playstation_vr2) off; they stay registered. Before anything is changed, everything needed to undo it is
# written to F, twice (F.copy). SteamVR writes its settings when it closes, so "start" and "end" only work while it's closed.
# A file that "end" finds empty, damaged, gone or made anew is put back whole. F is never deleted before all is back, nor while
# SteamVR runs: one that was started in the meantime has read our values and writes them again when it closes.
# Exit codes: 0 fine, 1 nothing found, 2 it couldn't be done, also "end" after a record was lost (3: "end" has to wait, SteamVR
# still runs).

#Requires -Version 5.1
param (
    [Parameter(Mandatory = $true, Position = 0)] [ValidateSet('path', 'find-steamvr', 'dir', 'start', 'end', 'check', 'guard')] [string] $Command,
    [Parameter(Position = 1)] [ValidateSet('', 'config', 'log')] [string] $Which = '',
    [string] $Plugin = '', [string] $SteamVR = '', [string] $State = '', [string] $RefreshHz = '', [string] $Session = '', [string] $Stamp = ''
)
. "$PSScriptRoot\driverkit-common.ps1"
$vrpath = $DkVrPath

function Get-Strings($Data, [string] $Key) {
    if ($null -ne $Data -and $Data.ContainsKey($Key) -and $Data[$Key] -is [Collections.IEnumerable] -and $Data[$Key] -isnot [string]) { foreach ($x in $Data[$Key]) { if ($x -is [string]) { $x } } }
}

#
# Steam and SteamVR.
#
function Get-SteamRoots {
    if ($env:STEAM_ROOT) { $env:STEAM_ROOT }
    if ($DkTest) { return }
    foreach ($r in @('HKCU:\SOFTWARE\Valve\Steam', 'SteamPath'), @('HKLM:\SOFTWARE\WOW6432Node\Valve\Steam', 'InstallPath')) {
        $v = (Get-ItemProperty $r[0] -ErrorAction SilentlyContinue).($r[1])
        if ($v) { [IO.Path]::GetFullPath($v) }
    }
    Join-Path ${env:ProgramFiles(x86)} 'Steam'
}
function Get-Libraries([string] $Root) {
    $Root
    $vdf = Join-Path $Root 'steamapps\libraryfolders.vdf'
    if (Test-Path -LiteralPath $vdf) { foreach ($l in [IO.File]::ReadAllLines($vdf)) { if ($l -match '^\s*"path"\s+"(.+)"\s*$') { $Matches[1].Replace('\\', '\') } } }
}
function Test-SteamVR([string] $Folder) { return $Folder -and [IO.File]::Exists("$Folder\bin\win64\vrstartup.exe") }
function Find-SteamVR {
    if ($env:STEAMVR_DIR) { if (Test-SteamVR $env:STEAMVR_DIR) { return $env:STEAMVR_DIR } else { return } }
    $found = @()
    if (-not $env:STEAM_ROOT) { try { $found += Get-Strings (Read-Json $vrpath) 'runtime' } catch { Write-Verbose "$_" } }
    foreach ($r in Get-SteamRoots) { foreach ($l in Get-Libraries $r) { $found += Join-Path $l 'steamapps\common\SteamVR' } }
    foreach ($f in $found) { if (Test-SteamVR $f) { return $f } }
}
function Get-SettingsFile($Paths) {
    $dir = @(Get-Strings $Paths 'config')[0]
    if ($dir) { return Join-Path $dir 'steamvr.vrsettings' }
}

# The folder where Windows really puts a new file beside this one, if that is another; '': it is this one. Programs started
# by some apps (from the Microsoft Store, the Claude app) get a private copy of AppData for what they write: SteamVR, started
# by Steam, would never see it.
function Get-Redirected([string] $File) {
    $dir = [IO.Path]::GetFullPath((Split-Path $File))
    if (-not [IO.Directory]::Exists($dir)) { return '' }
    Import-DkNative
    $probe = Join-Path $dir ".psvr2-$PID-where"; $real = ''
    try { $real = [DkNative]::FinalPath($probe) } catch { Write-Verbose "$_" } # (no access: said where the file is written)
    if (-not $real -or (Test-SamePath $real $probe)) { return '' }
    $real = Split-Path $real
    if ($real -match '\\Packages\\[^\\]+\\LocalCache(\\|$)') { return $real }
    # The user's own link on the way there, or a short name (MEHRAB~1): SteamVR gets to the same file.
    for ($d = $dir; $d; $d = Split-Path $d) { if ($d -match '~\d' -or ([IO.File]::GetAttributes($d) -band [IO.FileAttributes]::ReparsePoint)) { return '' } }
    return $real
}
function Get-RedirectedText([string] $File, [string] $Real) {
    return "SteamVR's real files can't be reached from here: what this window writes next to $File goes to $Real instead, where SteamVR doesn't look. Nothing was changed. Use the DriverKit app, or a PowerShell opened from the Start menu"
}
function Assert-RealFolder { $real = Get-Redirected $vrpath; if ($real) { throw (Get-RedirectedText $vrpath $real) } }

#
# Our session.
#
# The name SteamVR has for a driver: its manifest's, else its folder's.
function Get-DriverName([string] $Folder) {
    $f = Join-Path $Folder 'driver.vrdrivermanifest'
    if (-not (Test-Path -LiteralPath $f)) { return $null }
    try { $n = (Read-Json $f)['name'] } catch { $n = $null }
    if ($n -is [string] -and $n) { return $n }
    return Split-Path -Leaf $Folder.TrimEnd('\', '/')
}
# (SteamVR keeps numbers as floats: 89.91 comes back as 89.910003662109375.)
function Test-Number($V) { return $V -is [int] -or $V -is [long] -or $V -is [decimal] -or $V -is [double] }
function Test-Same($A, $B) {
    if ((Test-Number $A) -and (Test-Number $B)) { return [Math]::Abs([double] $A - [double] $B) -lt 0.001 }
    return (ConvertTo-JsonText $A) -ceq (ConvertTo-JsonText $B)
}
# One value in SteamVR's settings, and how it was: {section, key, had, before, ours, always}. "always": put back whatever it is then.
function Set-Setting($Data, [string] $Section, [string] $Key, $Value, [bool] $Always = $false) {
    if (-not $Data.ContainsKey($Section) -or $Data[$Section] -isnot [Collections.IDictionary]) { $Data[$Section] = New-Object2 }
    $s = $Data[$Section]
    $r = New-Object2
    $r['section'] = $Section; $r['key'] = $Key; $r['had'] = $s.ContainsKey($Key); $r['before'] = $(if ($r['had']) { $s[$Key] }); $r['ours'] = $Value; $r['always'] = $Always
    if (-not $r['had'] -or -not (Test-Same $s[$Key] $Value)) { $s[$Key] = $Value }
    return $r
}
function Reset-Setting($Data, $Was) {
    $name = $Was['section']
    if (-not $Data.ContainsKey($name) -or $Data[$name] -isnot [Collections.IDictionary]) {
        if (-not $Was['had']) { return }
        $Data[$name] = New-Object2
    }
    $s = $Data[$name]
    $has = $s.ContainsKey($Was['key'])
    # Changed by someone else since: stays. (SteamVR leaves out what is at its default.)
    if (-not $Was['always'] -and $has -and -not (Test-Same $s[$Was['key']] $Was['ours'])) { return }
    if ($Was['had']) { $s[$Was['key']] = $Was['before'] } elseif ($has) { $null = $s.Remove($Was['key']) }
    if ($s.Count -eq 0) { $null = $Data.Remove($name) }
}

# (The copy counts too: it is written first and deleted first, so alone it means that the record itself got lost.)
function Test-Record { return (Test-Path -LiteralPath $State) -or (Test-Path -LiteralPath "$State.copy") }

# Records that Read-Record had to set aside, and that no start has dealt with since.
function Get-Lost {
    $leaf = Split-Path -Leaf $State
    foreach ($f in @(Get-ChildItem -LiteralPath (Split-Path $State) -File -ErrorAction SilentlyContinue)) { if ($f.Name.StartsWith($leaf, [StringComparison]::OrdinalIgnoreCase) -and $f.Name -match '\.unreadable-\d{8}-\d{6}$') { $f } }
}
# How one setting was in @p Old ($null: not known), for Reset-Setting.
function Get-Change($Old, [string] $Section, [string] $Key, $Ours) {
    $s = if ($null -ne $Old -and $Old[$Section] -is [Collections.IDictionary]) { $Old[$Section] }
    $r = New-Object2
    $r['section'] = $Section; $r['key'] = $Key; $r['had'] = $null -ne $s -and $s.ContainsKey($Key); $r['before'] = $(if ($r['had']) { $s[$Key] }); $r['ours'] = $Ours; $r['always'] = $false
    return $r
}
# SteamVR first, the others behind it.
function Get-OurRuntime([string[]] $Runtime) {
    if ($Runtime.Count -and (Test-SamePath $Runtime[0] $SteamVR)) { return $Runtime }
    return @($SteamVR) + @($Runtime | Where-Object { $_ -and -not (Test-SamePath $_ $SteamVR) })
}
# What a lost record still tells of its session: when it began, which is how its copies in logs\ are named, and the refresh rate
# it set; '': not readable.
function Get-LostFacts($Files) {
    $r = @{ Stamp = ''; Hz = '' }
    foreach ($f in $Files) {
        $text = try { [IO.File]::ReadAllText($f.FullName) } catch { '' }
        if (-not $r.Stamp -and $text -match '"session"\s*:\s*"(?:\d+-)?(\d{8}-\d{6})"') { $r.Stamp = $Matches[1] }
        if (-not $r.Hz -and $text -match '"key"\s*:\s*"preferredRefreshRate"[^{}]*"ours"\s*:\s*(\d+(?:\.\d+)?)') { $r.Hz = $Matches[1] }
    }
    return $r
}
# The record of an earlier session was lost, so its values may still be there. They aren't the player's: Sony's driver would
# stay off for good. What is still as that session set it goes back to how the copies in logs\ from before it have it. Without
# such a copy the other drivers go on again and ours goes off the list. Every change is said, and which copy it comes from.
function Repair-Lost($Paths, $Set, $Files, [string] $Ours) {
    Say '  [??] The record of an earlier session was lost. What is still as that session set it goes back after this one:'
    $before = (ConvertTo-JsonText $Paths) + (ConvertTo-JsonText $Set)
    $facts = Get-LostFacts $Files
    $when = if ($facts.Stamp) { $facts.Stamp } else { @($Files | ForEach-Object { $_.Name.Substring($_.Name.Length - 15) } | Sort-Object)[-1] }
    $old = @{}
    foreach ($n in 'openvrpaths.vrpath', 'steamvr.vrsettings') {
        $f = @(Get-ChildItem -LiteralPath $DkLogs -Filter "$n.backup-*" -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '-(\d{8}-\d{6})$' -and $Matches[1] -le $when } | Sort-Object Name)
        if (-not $f.Count) { Say "       (no copy of $n from before it in ${DkLogs}: how that was isn't known)"; continue }
        try { $old[$n] = Read-Json $f[-1].FullName } catch { Say "  [??] $_"; continue }
        if (-not $facts.Stamp) { Say "       (as in $($f[-1].Name), the newest copy from before the record was found damaged: when that session began can't be read)" }
        elseif ($f[-1].Name -ne "$n.backup-$when") { Say "       (that session's own copy, $n.backup-$when, isn't there: as in the older $($f[-1].Name). What you changed between the two may be missing)" }
        else { Say "       (as in that session's own copy, $($f[-1].Name))" }
    }
    $oldPaths = $old['openvrpaths.vrpath']; $oldSet = $old['steamvr.vrsettings']
    # Puts one setting back and says so, if it is still that session's.
    $put = {
        param([string] $Section, [string] $Key, $Value, [string] $What)
        $show = { if ($Set[$Section] -is [Collections.IDictionary] -and $Set[$Section].ContainsKey($Key)) { (ConvertTo-JsonText $Set[$Section][$Key]).Trim() } else { 'not set' } }
        $is = & $show
        Reset-Setting $Set (Get-Change $oldSet $Section $Key $Value)
        $now = & $show
        if ($now -cne $is) { Say "       ${What}: $is -> $now" }
    }
    foreach ($d in @(Get-Strings $Paths 'external_drivers')) {
        $n = Get-DriverName $d; $s = $Set["driver_$n"]
        if (-not $n -or $n -ieq $Ours -or $s -isnot [Collections.IDictionary] -or $s['enable'] -ne $false) { continue }
        $c = Get-Change $oldSet "driver_$n" 'enable' $false
        if ($c['had'] -and $c['before'] -eq $false) { continue } # the player's own choice, from before that session
        & $put "driver_$n" 'enable' $false "the switch of the driver $n (it is on again)"
    }
    # Our switch isn't as that session set it: someone has been at the drivers since, so the list is theirs.
    $still = $Set["driver_$Ours"] -is [Collections.IDictionary] -and $Set["driver_$Ours"]['enable'] -eq $true
    & $put "driver_$Ours" 'enable' $true "the switch of our driver, $Ours"
    $sv = $Set['steamvr']; $c = [Globalization.CultureInfo]::InvariantCulture
    foreach ($hz in $(if ($facts.Hz) { [double]::Parse($facts.Hz, $c) } else { 89.91, 119.88 })) {
        if ($sv -isnot [Collections.IDictionary] -or -not $sv.ContainsKey('preferredRefreshRate') -or -not (Test-Same $sv['preferredRefreshRate'] $hz)) { continue }
        if ($null -eq $oldSet) { Say "  [??] SteamVR's refresh rate and resolution may still be that session's: check them in SteamVR (Settings > Video)"; break }
        & $put 'steamvr' 'supersampleManualOverride' $true "SteamVR's own resolution setting (supersampleManualOverride)"
        & $put 'steamvr' 'supersampleScale' 1.0 "SteamVR's resolution (supersampleScale)"
        & $put 'steamvr' 'preferredRefreshRate' $hz "SteamVR's refresh rate"
        break
    }
    $isOurs = { Test-SamePath $_ $Plugin }
    if (@(Get-Strings $Paths 'external_drivers' | Where-Object $isOurs).Count -and -not @(Get-Strings $oldPaths 'external_drivers' | Where-Object $isOurs).Count) {
        if ($still) {
            $Paths['external_drivers'] = @(Get-Strings $Paths 'external_drivers' | Where-Object { -not (Test-SamePath $_ $Plugin) })
            Say "       SteamVR's driver list: without $Plugin"
        } else { Say "       (SteamVR's driver list stays as it is: $Ours was switched off or reset since)" }
    }
    $r = @(Get-Strings $oldPaths 'runtime')
    if ($r.Count -and -not (Test-Same $r @(Get-Strings $Paths 'runtime')) -and (Test-Same @(Get-Strings $Paths 'runtime') @(Get-OurRuntime $r))) { $Paths['runtime'] = $r; Say "       games' VR runtime: $($r[0])" }
    if ($before -ceq (ConvertTo-JsonText $Paths) + (ConvertTo-JsonText $Set)) { Say '       nothing: none of it is there any more' }
}

function Start-Session {
    $runs = Get-SteamVRText -Refuse; if ($runs) { throw $runs }
    if (Test-Record) { if ((Stop-Session '') -ne 0) { throw "the last session's changes couldn't be taken back (see above)" } }
    $paths = Read-Json $vrpath; $pathNow = [IO.File]::ReadAllBytes($vrpath); $pathBytes = $pathNow
    $setFile = Get-SettingsFile $paths
    if (-not $setFile -or -not (Test-Path -LiteralPath $setFile)) { throw "SteamVR's settings aren't there ($setFile): run SteamVR once from Steam first" }
    $set = Read-Json $setFile; $setNow = [IO.File]::ReadAllBytes($setFile); $setBytes = $setNow
    $pathWas = ConvertTo-JsonText $paths; $setWas = ConvertTo-JsonText $set
    $ours = Get-DriverName $Plugin
    if (-not $ours) { throw "no driver in $Plugin" }
    $lost = @(Get-Lost)
    if ($lost.Count) {
        # From here on that is how the files were before this session: in the copies and in the record too.
        Repair-Lost $paths $set $lost $ours
        $text = ConvertTo-JsonText $paths; if ($text -cne $pathWas) { $pathBytes = $DkUtf8.GetBytes($text) }
        $text = ConvertTo-JsonText $set; if ($text -cne $setWas) { $setBytes = $DkUtf8.GetBytes($text) }
    }
    if ($Stamp) {
        New-Item -ItemType Directory -Force $DkLogs | Out-Null
        [IO.File]::WriteAllBytes("$DkLogs\steamvr.vrsettings.backup-$Stamp", $setBytes); [IO.File]::WriteAllBytes("$DkLogs\openvrpaths.vrpath.backup-$Stamp", $pathBytes)
        # The room setup too, in case one is made in this session: the play area that SteamVR has for every headset without a
        # file of its own (Sony's driver has one, config\playstation_vr2). Nothing here ever writes it back.
        $room = Join-Path (Split-Path $setFile) 'chaperone_info.vrchap'
        if (Test-Path -LiteralPath $room) { Copy-OpenFile $room "$DkLogs\chaperone_info.vrchap.backup-$Stamp" }
        Say "  copies of SteamVR's settings, driver list and room setup as they were before: $DkLogs\*.backup-$Stamp"
    }

    $drivers = @(Get-Strings $paths 'external_drivers'); $runtime = @(Get-Strings $paths 'runtime')
    $newRuntime = @(Get-OurRuntime $runtime)
    $rest = @($drivers | Where-Object { -not (Test-SamePath $_ $Plugin) })
    $said = @(); $changes = @(); $names = @{}
    foreach ($d in $rest) {
        $n = Get-DriverName $d
        if (-not $n -or $names[$n]) { continue } # gone, or registered twice
        $names[$n] = $true
        if ($n -ieq $ours) { $said += "  another copy of our driver is registered and not used: $d"; continue }
        $sec = $set["driver_$n"]
        if ($sec -is [Collections.IDictionary] -and $sec.ContainsKey('enable') -and $sec['enable'] -eq $false) { $said += "  already off in SteamVR, and stays off afterwards: $n ($d)" } else { $said += "  switched off for this session: $n ($d)" }
        $changes += Set-Setting $set "driver_$n" 'enable' $false
        # It doesn't run in this session: a block SteamVR puts on it after a crash (safe mode) isn't its doing.
        $w = New-Object2; $sec = $set["driver_$n"]
        $w['section'] = "driver_$n"; $w['key'] = 'blocked_by_safe_mode'; $w['had'] = $sec.ContainsKey('blocked_by_safe_mode'); $w['before'] = $(if ($w['had']) { $sec['blocked_by_safe_mode'] }); $w['ours'] = $null; $w['always'] = $true
        $changes += $w
    }
    # Ours on for the session: off before (the player's own choice in Manage Add-Ons) is off again afterwards, or it would
    # run beside Sony's then. And unblocked: SteamVR blocks a driver after a crash and then leaves it out without a word. As
    # on Linux that isn't taken back.
    $own = "driver_$ours"
    if (-not $set.ContainsKey($own) -or $set[$own] -isnot [Collections.IDictionary]) { $set[$own] = New-Object2 }
    if ($set[$own].ContainsKey('blocked_by_safe_mode') -and $set[$own]['blocked_by_safe_mode'] -eq $true) { $said += "  unblocked $own (was blocked by a previous SteamVR safe mode event)" }
    $set[$own]['blocked_by_safe_mode'] = $false
    $changes += Set-Setting $set $own 'enable' $true
    if ($RefreshHz) {
        # SteamVR picks the panel's mode from its own refresh rate, and the size games render at from its own resolution
        # setting times the driver's: both follow DriverKit's while our driver runs.
        $hz = [double]::Parse($RefreshHz, [Globalization.CultureInfo]::InvariantCulture)
        $sv = if ($set.ContainsKey('steamvr') -and $set['steamvr'] -is [Collections.IDictionary]) { $set['steamvr'] } else { @{} }
        $old = if ($sv.ContainsKey('preferredRefreshRate')) { [double] $sv['preferredRefreshRate'] } else { 0 }
        if ([Math]::Abs($old - $hz) -gt 0.01) { $said += '  SteamVR refresh setting: {0} -> {1:0.00} Hz for this session' -f $(if ($old) { '{0:0.00}' -f $old } else { 'unset' }), $hz }
        $manual = $sv.ContainsKey('supersampleManualOverride') -and $sv['supersampleManualOverride'] -eq $true
        $scale = if ($sv.ContainsKey('supersampleScale')) { [double] $sv['supersampleScale'] } else { 1 }
        if (-not $manual -or [Math]::Abs($scale - 1) -gt 0.001) { $said += "  SteamVR resolution setting: $(if ($manual) { '{0:0}%' -f ($scale * 100) } else { 'automatic' }) -> 100% for this session (games get DriverKit's render size)" }
        $changes += Set-Setting $set 'steamvr' 'preferredRefreshRate' $hz
        $changes += Set-Setting $set 'steamvr' 'supersampleManualOverride' $true
        $changes += Set-Setting $set 'steamvr' 'supersampleScale' 1.0
    }
    $paths['external_drivers'] = @($Plugin) + $rest
    $paths['runtime'] = $newRuntime
    # (A file in which nothing changes isn't written: it may be read-only.)
    $newPath = $pathNow; $text = ConvertTo-JsonText $paths; $writePath = $text -cne $pathWas; if ($writePath) { $newPath = $DkUtf8.GetBytes($text) }
    $newSet = $setNow; $text = ConvertTo-JsonText $set; $writeSet = $text -cne $setWas; if ($writeSet) { $newSet = $DkUtf8.GetBytes($text) }

    # Written before the change: whatever happens next, it can be taken back.
    $was = New-Object2
    $was['session'] = $Session; $was['plugin'] = $Plugin; $was['drivers'] = $drivers; $was['runtime'] = $runtime; $was['our_runtime'] = $newRuntime
    $was['paths_file'] = $vrpath; $was['paths_ours'] = Get-Hash $newPath; $was['paths_before'] = [Convert]::ToBase64String($pathBytes)
    $was['settings_file'] = $setFile; $was['settings_ours'] = Get-Hash $newSet; $was['settings_before'] = [Convert]::ToBase64String($setBytes)
    $was['settings'] = $changes
    $was['own'] = $own
    Write-FileText "$State.copy" (ConvertTo-JsonText $was)
    Write-FileText $State (ConvertTo-JsonText $was)
    foreach ($f in $lost) { Move-Item -LiteralPath $f.FullName -Destination $f.FullName.Replace('.unreadable-', '.dealt-with-') -Force } # (it is in the new record)
    if ($writePath) { Write-FileBytes $vrpath $newPath }
    if ($writeSet) { Write-FileBytes $setFile $newSet }
    $said | ForEach-Object { Say $_ }
    if (-not (Test-SamePath $newRuntime[0] $runtime[0])) { Say "  games' VR runtime for this session: $SteamVR (it was $(if ($runtime.Count) { $runtime[0] } else { 'not set' }))" }
    Say "  registered: $Plugin"
    # SteamVR's own tool has to find it too (it only reads for this).
    $reg = Join-Path $SteamVR 'bin\win64\vrpathreg.exe'
    if (Test-Path -LiteralPath $reg) {
        $old = $env:VR_PATHREG_OVERRIDE; $env:VR_PATHREG_OVERRIDE = $vrpath; $ErrorActionPreference = 'Continue'
        try { $null = & $reg finddriver $ours 2>$null; $code = $LASTEXITCODE } finally { Set-Var 'VR_PATHREG_OVERRIDE' $old; $ErrorActionPreference = 'Stop' }
        if ($code -eq 1) { Say "  [??] SteamVR's vrpathreg.exe doesn't find $ours" } else { Say "  SteamVR's vrpathreg.exe finds $ours" }
    }
}

# The record of the session, or a number: Stop-Session's answer without one.
function Read-Record {
    if (-not (Test-Record)) { return 0 }
    $problem = ''
    foreach ($f in $State, "$State.copy") {
        $n = Get-JsonNow $f; $data = $n.Data
        if ($n.Problem -eq 'locked') { Say "  [!!] the record of the last session can't be read now ($($n.Why)): kept for another try ($f)"; return 2 }
        if ($data -and $data.ContainsKey('paths_before') -and $data.ContainsKey('settings_before') -and $data.ContainsKey('settings')) {
            if ($problem) { Say "  [??] the record of the last session $problem; its copy is used" }
            return $data
        }
        if (-not $problem) { $problem = if ($n.Problem) { $n.Problem } else { 'is incomplete' } }
    }
    $aside = @(foreach ($f in $State, "$State.copy") {
            if (Test-Path -LiteralPath $f) { $to = "$f.unreadable-$(Get-Date -Format 'yyyyMMdd-HHmmss')"; Move-Item -LiteralPath $f -Destination $to; $to }
        }) -join ', '
    Say "  [!!] the record of the last session $problem, and its copy can't be used either, so SteamVR's drivers are left as they are: Sony's may still be off."
    Say "       (the record is kept as $aside)"
    Show-ByHand (Split-Path $State)
    return 2
}
# Puts one file back. $Fresh: is what's there now a new file, without what was in the old one? $Merge: takes only our
# changes out of what's there now.
function Restore-File([string] $File, [byte[]] $Before, [string] $OurHash, [scriptblock] $Fresh, [scriptblock] $Merge) {
    $n = Get-JsonNow $File
    if ($n.Problem -eq 'locked') { throw $n.Why }
    if ($n.Data) {
        $hash = Get-Hash $n.Bytes
        if ($hash -eq (Get-Hash $Before)) { return }
        if ($hash -eq $OurHash) { Write-FileBytes $File $Before; return }
        $new = & $Fresh $n.Data (ConvertFrom-JsonText $DkUtf8.GetString($Before))
        if (-not $new) {
            $text = ConvertTo-JsonText $n.Data
            & $Merge $n.Data
            $now = ConvertTo-JsonText $n.Data
            if ($now -cne $text) { Write-FileText $File $now }
            return
        }
        $n.Problem = 'was made anew'
    }
    if (-not (Test-Path -LiteralPath (Split-Path $File))) { throw "$(Split-Path $File) isn't there (a drive that isn't connected, or Steam was moved or removed). If it is gone for good, delete $State and $State.copy" }
    if ($n.Bytes -and $n.Bytes.Length) { [IO.File]::WriteAllBytes("$File.psvr2-replaced-$(Get-Date -Format 'yyyyMMdd-HHmmss')", $n.Bytes) }
    Write-FileBytes $File $Before
    Say "  [??] $File $($n.Problem): put back whole, as it was before the session"
}

# 0: all is back (or there was nothing to do), 2: something isn't (kept for the next try), 3: SteamVR runs (kept too).
# @p Only: only this session's changes; '': whoever's.
function Stop-Session([string] $Only) {
    $was = Read-Record
    if ($was -is [int]) {
        $lost = @(if ($was -eq 0 -and -not $Only) { Get-Lost }) # (a session's own end knows that there was nothing else)
        if (-not $lost.Count) { return $was }
        Say '  [!!] There is no record to put back, but an earlier one was damaged and set aside, and nothing has dealt with that since:'
        $lost | ForEach-Object { Say "       $($_.FullName)" }
        Say "       SteamVR's setup may still be as that session left it (Sony's driver off). DriverKit's next SteamVR start puts back"
        Say '       what it can, after its session.'
        Show-ByHand (Split-Path $State)
        return 2
    }
    if ($Only -and $was['session'] -ne $Only) { return 0 } # another start's by now
    $runs = Get-SteamVRText; if ($runs) { Say "  [!!] ${runs}: its drivers and settings are put back once it is closed"; return 3 }
    $result = 0; $done = @()
    try {
        Restore-File $was['paths_file'] ([Convert]::FromBase64String($was['paths_before'])) $was['paths_ours'] {
            param($Now, $Old)
            # Every driver of the old list (that still exists) is missing, and so is ours: SteamVR has made a new file.
            $list = @(Get-Strings $Now 'external_drivers')
            $lost = @(Get-Strings $Old 'external_drivers' | Where-Object { Test-Path -LiteralPath $_ })
            return $lost.Count -gt 0 -and @($list | Where-Object { $d = $_; @(@($lost) + $was['plugin'] | Where-Object { Test-SamePath $_ $d }).Count }).Count -eq 0
        } {
            param($Data)
            $before = @($was['drivers']); $now = @(Get-Strings $Data 'external_drivers')
            $back = [Collections.ArrayList] @($now | Where-Object { -not (Test-SamePath $_ $was['plugin']) })
            for ($i = 0; $i -lt $before.Count; $i++) {
                # Registered before our start as well: in its old place, unless it was taken off the list since.
                if ((Test-SamePath $before[$i] $was['plugin']) -and @($now | Where-Object { Test-SamePath $_ $was['plugin'] }).Count) { $back.Insert([Math]::Min($i, $back.Count), $before[$i]) }
            }
            $Data['external_drivers'] = $back.ToArray()
            if (Test-Same @(Get-Strings $Data 'runtime') @($was['our_runtime'])) { $Data['runtime'] = @($was['runtime']) }
        }
        $done += "Restored SteamVR's driver list ($($was['paths_file']))."
    } catch { Say "  [!!] SteamVR's driver list not restored: $($_.Exception.GetBaseException().Message)"; $result = 2 }
    try {
        Restore-File $was['settings_file'] ([Convert]::FromBase64String($was['settings_before'])) $was['settings_ours'] {
            param($Now, $Old)
            # SteamVR gives each settings file a number of its own; without one: most of its sections are missing.
            $id = { param($D) if ($D.ContainsKey('steamvr') -and $D['steamvr'] -is [Collections.IDictionary] -and $D['steamvr'].ContainsKey('installID')) { "$($D['steamvr']['installID'])" } }
            $oldId = & $id $Old
            if ($oldId) { return $oldId -ne (& $id $Now) }
            return $Old.Count -ge 3 -and @($Old.Keys | Where-Object { $Now.ContainsKey($_) }).Count * 2 -lt $Old.Count
        } {
            param($Data)
            # Our driver switches SteamVR's Facet renderer off for a session if the player had it on, and notes that in its own
            # section. It switches it on again when SteamVR closes, but not after a crash.
            $o = $Data[$was['own']]; $note = 'facetRendererTurnedOffByDriver'
            if ($o -is [Collections.IDictionary] -and $o.ContainsKey($note)) {
                if ($o[$note] -eq $true) {
                    if (-not $Data.ContainsKey('steamvr') -or $Data['steamvr'] -isnot [Collections.IDictionary]) { $Data['steamvr'] = New-Object2 }
                    $Data['steamvr']['useFacetRenderer'] = $true
                }
                $null = $o.Remove($note)
            }
            foreach ($c in $was['settings']) { Reset-Setting $Data $c }
        }
        $off = @($was['settings'] | Where-Object { $_['key'] -eq 'enable' -and $_['section'] -ne $was['own'] } | ForEach-Object { $_['section'] -replace '^driver_' })
        $done += "Restored SteamVR's settings ($($was['settings_file']))$(if ($off.Count) { ": $($off -join ', ') as before" })."
    } catch { Say "  [!!] SteamVR's settings not restored: $($_.Exception.GetBaseException().Message)"; $result = 2 }
    # Started since the look above (a file in use can hold this up for seconds): it may have read our values, and then writes them
    # again when it closes. One that starts after this look reads the files as they are now.
    $runs = Get-SteamVRText; if ($runs) { Say "  [!!] ${runs}, started while its setup was being put back: that is done again once it is closed"; return 3 }
    $done | ForEach-Object { Say $_ }
    if ($result -ne 0) { Say "  kept for another try: $State (launch-steamvr.ps1 -Restore)"; return $result }
    foreach ($f in "$State.copy", $State) { if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f -Force } }
    return 0
}

# One at a time changes the files.
function Invoke-Locked([scriptblock] $What) {
    if (-not (Test-Path -LiteralPath (Split-Path $State))) { return & $What }
    $lock = Enter-Lock "$State.lock" 30
    if (-not $lock) { throw "another DriverKit script is changing SteamVR's setup right now: try again" }
    try { return & $What } finally { $lock.Dispose() }
}

#
# What games get.
#
function Test-Games {
    $bad = $false
    $fix = 'in SteamVR: Settings > OpenXR > Set SteamVR as OpenXR runtime'
    try { $data = Read-Json $vrpath } catch { Say "  [!!] $_"; return 2 }
    $runtime = @(Get-Strings $data 'runtime')
    if ($runtime.Count -and (Test-SamePath $runtime[0] $SteamVR)) { Say '  [ok] OpenVR games get SteamVR' }
    else { Say "  [??] OpenVR games get $(if ($runtime.Count) { $runtime[0] + $(if (-not (Test-Path -LiteralPath $runtime[0])) { ' (gone)' }) } else { 'nothing' }), not ${SteamVR}: set to SteamVR for this session" }
    foreach ($f in $vrpath, (Get-SettingsFile $data)) {
        if (-not $f) { continue }
        $real = Get-Redirected $f
        if ($real) { Say "  [!!] $(Get-RedirectedText $f $real)"; $bad = $true; continue }
        $probe = Join-Path (Split-Path $f) ".psvr2-$PID-probe"
        try { [IO.File]::WriteAllText($probe, ''); [IO.File]::Delete($probe) } catch { Say "  [!!] $f can't be replaced (no write access to its folder): our driver can't be registered"; $bad = $true }
    }
    # OpenXR: one runtime for the whole PC, which only an administrator can change.
    $key = 'SOFTWARE\Khronos\OpenXR\1'
    $active = if ($DkTest) { if (Test-Path "$DkTest\active_runtime.txt") { [IO.File]::ReadAllText("$DkTest\active_runtime.txt").Trim() } } else { (Get-ItemProperty "HKLM:\$key" -ErrorAction SilentlyContinue).ActiveRuntime }
    if (-not $active) { Say "  [??] no OpenXR runtime is set: OpenXR games won't find SteamVR ($fix)" }
    elseif (-not (Test-Path -LiteralPath $active)) { Say "  [??] the OpenXR runtime $active is gone: OpenXR games won't start ($fix)" }
    elseif ([IO.Path]::GetFullPath($active).StartsWith([IO.Path]::GetFullPath($SteamVR).TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) { Say '  [ok] OpenXR games get SteamVR' }
    else {
        $name = $active; try { $r = (Read-Json $active)['runtime']; if ($r['name']) { $name = $r['name'] } } catch { Write-Verbose "$_" }
        Say "  [??] OpenXR games get $name, not SteamVR ($active); $fix"
    }
    if (-not $DkTest) {
        foreach ($hive in 'HKLM', 'HKCU') {
            $k = Get-Item "${hive}:\$key\ApiLayers\Implicit" -ErrorAction SilentlyContinue
            if (-not $k) { continue }
            foreach ($layer in $k.GetValueNames()) {
                if ($k.GetValue($layer) -ne 0) { continue }
                $n = 'unreadable'; try { $n = (Read-Json $layer)['api_layer']['name'] } catch { Write-Verbose "$_" }
                Say "  [--] OpenXR layer in every OpenXR game: $n ($layer)"
            }
        }
    }
    $why = [ordered] @{ VR_OVERRIDE = 'it replaces SteamVR for every OpenVR game'; VR_PATHREG_OVERRIDE = 'SteamVR and games read another registration file'
        XR_RUNTIME_JSON = 'it replaces the OpenXR runtime for every OpenXR game'; XR_ENABLE_API_LAYERS = 'it puts layers into every OpenXR game'; XR_API_LAYER_PATH = 'OpenXR games look for layers there' }
    foreach ($n in $why.Keys) {
        # What Steam and its games are started with: the variables saved for this user and this PC.
        $saved = if (-not $DkTest) { foreach ($t in 'User', 'Machine') { [Environment]::GetEnvironmentVariable($n, $t) } }
        $who = 'Windows sets'; $v = @($saved | Where-Object { $_ })[0]
        if (-not $v) { $who = 'this shell has'; $v = [Environment]::GetEnvironmentVariable($n); if ($n -eq 'VR_PATHREG_OVERRIDE') { $v = '' } }
        if (-not $v -or ($n -eq 'VR_OVERRIDE' -and (Test-SamePath $v $SteamVR)) -or ($n -eq 'XR_RUNTIME_JSON' -and $v -like "$SteamVR\*")) { continue }
        Say "  [??] $who $n=${v}: $($why[$n])"
    }
    if ($bad) { return 2 }
    return 0
}

try {
    switch ($Command) {
        'path' { $vrpath; exit 0 }
        'find-steamvr' { $f = Find-SteamVR; if (-not $f) { exit 1 }; $f; exit 0 }
        'dir' { $f = try { @(Get-Strings (Read-Json $vrpath) $Which)[0] } catch { $null }; if (-not $f) { exit 1 }; $f; exit 0 }
        'start' { Import-DkNative; Assert-RealFolder; Invoke-Locked { Start-Session }; exit 0 }
        'end' { Assert-RealFolder; exit (Invoke-Locked { Stop-Session $Session }) }
        'check' { exit (Test-Games) }
        'guard' {
            $guardLog = "$DkLogs\restore-$Session.log"; $script:saidBefore = @{}
            # (Into its log, the same thing once.)
            function Say([string] $Text = '') {
                if ($script:saidBefore[$Text]) { return }
                $script:saidBefore[$Text] = $true
                try { [IO.File]::AppendAllText($guardLog, "$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') $Text`r`n") } catch { Write-Verbose "$_" }
            }
            # (Whatever program runs the launcher, and whether that goes on afterwards: Windows frees the lock when either ends.)
            while (Test-Held "$State.running") { Start-Sleep 1 }
            $said = $false; $pause = 2; $result = 2; $closed = $null
            while ($true) {
                try {
                    if (-not (Test-Record)) { if ($said -and $result -eq 0) { Say 'Done.' }; exit $(if ($said) { $result } else { 0 }) }
                    $n = Get-JsonNow $State; if ($n.Problem -eq 'is gone') { $n = Get-JsonNow "$State.copy" }
                    if ($n.Data -and $n.Data['session'] -ne $Session) { exit 0 } # a new start's: that one looks after it
                    if (-not $said) { Say "launch-steamvr.ps1 ended without putting SteamVR's setup back: that is done here once SteamVR has closed"; $said = $true }
                    if (Test-Running $DkSteamVRAny -AnySession) { $closed = $null }
                    elseif (-not $closed) { $closed = [DateTime]::UtcNow }
                    elseif (([DateTime]::UtcNow - $closed).TotalSeconds -ge $DkQuiet) { # (it isn't restarting)
                        $result = Invoke-Locked { Stop-Session $Session }
                        if ($result -eq 2) { $pause = [Math]::Min(30, $pause * 2) }
                        if (-not (Test-Record)) { continue }
                    }
                } catch { Say "  [!!] $($_.Exception.GetBaseException().Message)"; $pause = [Math]::Min(30, $pause * 2) }
                Start-Sleep $pause
            }
        }
    }
} catch {
    Say "  [!!] $($_.Exception.GetBaseException().Message)"
    exit 2
}
