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
#                                                               of both files go to logs\ first (*.backup-<time>)
#   openvr_paths.ps1 end -State F [-Session <id>]               take that back; what others changed meanwhile stays. With an
#                                                               id only that session's changes
#   openvr_paths.ps1 check -SteamVR S                           what would keep games from reaching SteamVR
#   openvr_paths.ps1 guard -State F -Id <pid> -Session <id>     waits until that launcher and SteamVR have ended, then "end"
#                                                               if the launcher couldn't, again and again until it's done;
#                                                               its log: logs\restore-<id>.log (by launch-steamvr.ps1)
#
# How only our driver runs: SteamVR keeps an on/off switch per driver in steamvr.vrsettings ("driver_<name>": "enable"),
# the one under Settings > Startup/Shutdown > Manage Add-Ons. "start" puts ours first on the list of drivers and switches the other external
# ones (Sony's playstation_vr2) off; they stay registered. Before anything is changed, everything needed to undo it is
# written to F, twice (F.copy). SteamVR writes its settings when it closes, so "start" and "end" only work while it's closed.
# A file that "end" finds empty, damaged, gone or made anew is put back whole. F is never deleted before all is back.
# Exit codes: 0 fine, 1 nothing found, 2 it couldn't be done (3: "end" has to wait, SteamVR still runs).

#Requires -Version 5.1
param (
    [Parameter(Mandatory = $true, Position = 0)] [ValidateSet('path', 'find-steamvr', 'dir', 'start', 'end', 'check', 'guard')] [string] $Command,
    [Parameter(Position = 1)] [ValidateSet('', 'config', 'log')] [string] $Which = '',
    [string] $Plugin = '', [string] $SteamVR = '', [string] $State = '', [string] $RefreshHz = '', [string] $Session = '', [string] $Stamp = '', [int] $Id = 0
)
. "$PSScriptRoot\driverkit-common.ps1"
$vrpath = if ($env:VR_PATHREG_OVERRIDE) { $env:VR_PATHREG_OVERRIDE } else { Join-Path $DkLocal 'openvr\openvrpaths.vrpath' }

function Get-Strings($Data, [string] $Key) {
    if ($Data.ContainsKey($Key) -and $Data[$Key] -is [Collections.IEnumerable] -and $Data[$Key] -isnot [string]) { foreach ($x in $Data[$Key]) { if ($x -is [string]) { $x } } }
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

function Start-Session {
    if (Test-Running $DkSteamVR) { throw 'SteamVR is running: close it first' }
    if (Test-Path -LiteralPath $State) { if ((Stop-Session '') -ne 0) { throw "the last session's changes couldn't be taken back (see above)" } }
    $paths = Read-Json $vrpath; $pathBytes = [IO.File]::ReadAllBytes($vrpath)
    $setFile = Get-SettingsFile $paths
    if (-not $setFile -or -not (Test-Path -LiteralPath $setFile)) { throw "SteamVR's settings aren't there ($setFile): run SteamVR once from Steam first" }
    $set = Read-Json $setFile; $setBytes = [IO.File]::ReadAllBytes($setFile)
    $pathWas = ConvertTo-JsonText $paths; $setWas = ConvertTo-JsonText $set
    if ($Stamp) {
        New-Item -ItemType Directory -Force $DkLogs | Out-Null
        [IO.File]::WriteAllBytes("$DkLogs\steamvr.vrsettings.backup-$Stamp", $setBytes); [IO.File]::WriteAllBytes("$DkLogs\openvrpaths.vrpath.backup-$Stamp", $pathBytes)
        Say "  copies of SteamVR's settings and driver list as they are now: $DkLogs\*.backup-$Stamp"
    }

    $drivers = @(Get-Strings $paths 'external_drivers'); $runtime = @(Get-Strings $paths 'runtime')
    $ours = Get-DriverName $Plugin
    if (-not $ours) { throw "no driver in $Plugin" }
    $newRuntime = $runtime
    if (-not $runtime.Count -or -not (Test-SamePath $runtime[0] $SteamVR)) { $newRuntime = @($SteamVR) + @($runtime | Where-Object { -not (Test-SamePath $_ $SteamVR) }) }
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
    $newPath = $pathBytes; $text = ConvertTo-JsonText $paths; $writePath = $text -cne $pathWas; if ($writePath) { $newPath = $DkUtf8.GetBytes($text) }
    $newSet = $setBytes; $text = ConvertTo-JsonText $set; $writeSet = $text -cne $setWas; if ($writeSet) { $newSet = $DkUtf8.GetBytes($text) }

    # Written before the change: whatever happens next, it can be taken back.
    $was = New-Object2
    $was['session'] = $Session; $was['plugin'] = $Plugin; $was['drivers'] = $drivers; $was['runtime'] = $runtime; $was['our_runtime'] = $newRuntime
    $was['paths_file'] = $vrpath; $was['paths_ours'] = Get-Hash $newPath; $was['paths_before'] = [Convert]::ToBase64String($pathBytes)
    $was['settings_file'] = $setFile; $was['settings_ours'] = Get-Hash $newSet; $was['settings_before'] = [Convert]::ToBase64String($setBytes)
    $was['settings'] = $changes
    $was['own'] = $own
    Write-FileText "$State.copy" (ConvertTo-JsonText $was)
    Write-FileText $State (ConvertTo-JsonText $was)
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
    $n = Get-JsonNow $State
    if ($n.Problem -eq 'is gone') { return 0 }
    if ($n.Problem -eq 'locked') { Say "  [!!] the record of the last session can't be read now ($($n.Why)): kept for another try ($State)"; return 2 }
    foreach ($data in $n.Data, $(if (-not $n.Data -or -not $n.Data.ContainsKey('settings_before')) { (Get-JsonNow "$State.copy").Data })) {
        if ($data -and $data.ContainsKey('paths_before') -and $data.ContainsKey('settings_before') -and $data.ContainsKey('settings')) { return $data }
    }
    $aside = "$State.unreadable-$(Get-Date -Format 'yyyyMMdd-HHmmss')"
    Move-Item -LiteralPath $State -Destination $aside
    Say "  [!!] the record of the last session $($n.Problem), so SteamVR's drivers are left as they are: Sony's may still be off."
    Say "       In SteamVR: Settings > Startup/Shutdown > Manage Add-Ons, switch playstation_vr2 on. The files as they were: $DkLogs\*.backup-*"
    Say "       (the record is kept as $aside)"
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
    if (-not (Test-Path -LiteralPath (Split-Path $File))) { Say "  [??] $(Split-Path $File) is gone (Steam moved or removed?): nothing to put back there"; return }
    if ($n.Bytes -and $n.Bytes.Length) { [IO.File]::WriteAllBytes("$File.psvr2-replaced-$(Get-Date -Format 'yyyyMMdd-HHmmss')", $n.Bytes) }
    Write-FileBytes $File $Before
    Say "  [??] $File $($n.Problem): put back whole, as it was before the session"
}

# 0: all is back (or there was nothing to do), 2: something isn't (kept for the next try), 3: SteamVR still runs.
# @p Only: only this session's changes; '': whoever's.
function Stop-Session([string] $Only) {
    $was = Read-Record
    if ($was -is [int]) { return $was }
    if ($Only -and $was['session'] -ne $Only) { return 0 } # another start's by now
    if (Test-Running $DkSteamVR) { Say '  [!!] SteamVR is running: its drivers and settings are put back once it is closed'; return 3 }
    $result = 0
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
        Say "Restored SteamVR's driver list ($($was['paths_file']))."
    } catch { Say "  [!!] SteamVR's driver list not restored: $($_.Exception.GetBaseException().Message)"; $result = 2 }
    try {
        Restore-File $was['settings_file'] ([Convert]::FromBase64String($was['settings_before'])) $was['settings_ours'] {
            param($Now, $Old)
            # SteamVR gives each settings file a number of its own; without one: most of its sections are missing.
            $id = { param($D) if ($D.ContainsKey('steamvr') -and $D['steamvr'] -is [Collections.IDictionary] -and $D['steamvr'].ContainsKey('installID')) { "$($D['steamvr']['installID'])" } }
            $oldId = & $id $Old
            if ($oldId) { return $oldId -ne (& $id $Now) }
            return $Old.Count -ge 3 -and @($Old.Keys | Where-Object { $Now.ContainsKey($_) }).Count * 2 -lt $Old.Count
        } { param($Data) foreach ($c in $was['settings']) { Reset-Setting $Data $c } }
        $off = @($was['settings'] | Where-Object { $_['key'] -eq 'enable' -and $_['section'] -ne $was['own'] } | ForEach-Object { $_['section'] -replace '^driver_' })
        Say "Restored SteamVR's settings ($($was['settings_file']))$(if ($off.Count) { ": $($off -join ', ') as before" })."
    } catch { Say "  [!!] SteamVR's settings not restored: $($_.Exception.GetBaseException().Message)"; $result = 2 }
    if ($result -ne 0) { Say "  kept for another try: $State (launch-steamvr.ps1 -Restore)"; return $result }
    Remove-Item -LiteralPath $State -Force
    if (Test-Path -LiteralPath "$State.copy") { Remove-Item -LiteralPath "$State.copy" -Force }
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
        'start' { Import-DkNative; Invoke-Locked { Start-Session }; exit 0 }
        'end' { exit (Invoke-Locked { Stop-Session $Session }) }
        'check' { exit (Test-Games) }
        'guard' {
            $guardLog = "$DkLogs\restore-$Session.log"; $script:saidBefore = @{}
            # (Into its log, the same thing once.)
            function Say([string] $Text = '') {
                if ($script:saidBefore[$Text]) { return }
                $script:saidBefore[$Text] = $true
                try { [IO.File]::AppendAllText($guardLog, "$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') $Text`r`n") } catch { Write-Verbose "$_" }
            }
            $p = Get-Process -Id $Id -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -in 'powershell', 'pwsh', 'powershell_ise' }
            if ($p) { $p.WaitForExit() }
            $said = $false; $pause = 2; $result = 2
            while ($true) {
                try {
                    if (-not (Test-Path -LiteralPath $State)) { if ($said -and $result -eq 0) { Say 'Done.' }; exit $(if ($said) { $result } else { 0 }) }
                    $n = Get-JsonNow $State
                    if ($n.Data -and $n.Data['session'] -ne $Session) { exit 0 } # a new start's: that one looks after it
                    if (-not $said) { Say "launch-steamvr.ps1 ended without putting SteamVR's setup back: that is done here once SteamVR has closed"; $said = $true }
                    if (-not (Test-Running $DkSteamVR)) {
                        Start-Sleep 2 # (its window may start it again)
                        if (-not (Test-Running $DkSteamVR)) {
                            $result = Invoke-Locked { Stop-Session $Session }
                            if ($result -eq 2) { $pause = [Math]::Min(30, $pause * 2) }
                            if (-not (Test-Path -LiteralPath $State)) { continue }
                        }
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
