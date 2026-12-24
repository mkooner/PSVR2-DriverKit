# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of tools/openvr_paths.py: SteamVR's registration file (which runtime games reach, which drivers SteamVR
# loads), and our driver in SteamVR for one session. No Python needed.
#
#   openvr_paths.ps1 path                                       the file SteamVR reads
#   openvr_paths.ps1 find-steamvr                               SteamVR's folder, in any Steam library
#   openvr_paths.ps1 dir config|log                             SteamVR's config or log folder
#   openvr_paths.ps1 start -Plugin P -SteamVR S -State F [-RefreshHz 89.91]
#                                                               only our driver for this session, S as the runtime
#   openvr_paths.ps1 end -State F                               take that back; what others changed meanwhile stays
#   openvr_paths.ps1 check -SteamVR S                           what would keep games from reaching SteamVR
#   openvr_paths.ps1 guard -State F -Id <pid> -Session <id>     waits until that launcher and SteamVR have ended, then "end"
#                                                               if the launcher couldn't (started by launch-steamvr.ps1)
#
# How only our driver runs: SteamVR keeps an on/off switch per driver in steamvr.vrsettings ("driver_<name>": "enable"),
# the one under Settings > Startup/Shutdown > Manage Add-Ons. "start" puts ours first on the list of drivers and switches the other external
# ones (Sony's playstation_vr2) off; they stay registered. Before anything is changed, everything needed to undo it is
# written to F. SteamVR writes its settings when it closes, so "start" and "end" only work while it's closed.
# Exit codes: 0 fine, 1 nothing found, 2 it couldn't be done (3: "end" has to wait, SteamVR still runs).

#Requires -Version 5.1
param (
    [Parameter(Mandatory = $true, Position = 0)] [ValidateSet('path', 'find-steamvr', 'dir', 'start', 'end', 'check', 'guard')] [string] $Command,
    [Parameter(Position = 1)] [ValidateSet('', 'config', 'log')] [string] $Which = '',
    [string] $Plugin = '', [string] $SteamVR = '', [string] $State = '', [string] $RefreshHz = '', [string] $Session = '', [int] $Id = 0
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
    $s[$Key] = $Value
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
    if (Test-Path -LiteralPath $State) { if ((Stop-Session) -ne 0) { throw "the last session's changes couldn't be taken back (see above)" } }
    $pathBytes = $null; $setBytes = $null
    $paths = Read-Json $vrpath; $pathBytes = [IO.File]::ReadAllBytes($vrpath)
    $setFile = Get-SettingsFile $paths
    if (-not $setFile -or -not (Test-Path -LiteralPath $setFile)) { throw "SteamVR's settings aren't there ($setFile): run SteamVR once from Steam first" }
    $set = Read-Json $setFile; $setBytes = [IO.File]::ReadAllBytes($setFile)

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
        $changes += Set-Setting $set "driver_$n" 'enable' $false
        # It doesn't run in this session: a block SteamVR puts on it after a crash (safe mode) isn't its doing.
        $w = New-Object2; $sec = $set["driver_$n"]
        $w['section'] = "driver_$n"; $w['key'] = 'blocked_by_safe_mode'; $w['had'] = $sec.ContainsKey('blocked_by_safe_mode'); $w['before'] = $(if ($w['had']) { $sec['blocked_by_safe_mode'] }); $w['ours'] = $null; $w['always'] = $true
        $changes += $w
        $said += "  switched off for this session: $n ($d)"
    }
    # Ours on, and unblocked: SteamVR blocks a driver after a crash and then leaves it out without a word. As on Linux
    # that isn't taken back.
    $own = "driver_$ours"
    if (-not $set.ContainsKey($own) -or $set[$own] -isnot [Collections.IDictionary]) { $set[$own] = New-Object2 }
    if ($set[$own].ContainsKey('blocked_by_safe_mode') -and $set[$own]['blocked_by_safe_mode'] -eq $true) { $said += "  unblocked $own (was blocked by a previous SteamVR safe mode event)" }
    $set[$own]['blocked_by_safe_mode'] = $false; $set[$own]['enable'] = $true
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
    $newPath = $DkUtf8.GetBytes((ConvertTo-JsonText $paths)); $newSet = $DkUtf8.GetBytes((ConvertTo-JsonText $set))

    # Written before the change: whatever happens next, it can be taken back.
    $was = New-Object2
    $was['session'] = $Session; $was['plugin'] = $Plugin; $was['drivers'] = $drivers; $was['runtime'] = $runtime; $was['our_runtime'] = $newRuntime
    $was['paths_file'] = $vrpath; $was['paths_ours'] = Get-Hash $newPath; $was['paths_before'] = [Convert]::ToBase64String($pathBytes)
    $was['settings_file'] = $setFile; $was['settings_ours'] = Get-Hash $newSet; $was['settings_before'] = [Convert]::ToBase64String($setBytes)
    $was['settings'] = $changes
    Write-FileText $State (ConvertTo-JsonText $was)
    Write-FileBytes $vrpath $newPath
    Write-FileBytes $setFile $newSet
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

# 0: all is back (or there was nothing), 2: something isn't (kept for the next try), 3: SteamVR still runs.
function Stop-Session {
    if (-not (Test-Path -LiteralPath $State)) { return 0 }
    try { $was = Read-Json $State } catch {
        Remove-Item -LiteralPath $State -Force
        Say "  the last session's record couldn't be read ($_): SteamVR's drivers are left as they are. Check Settings > Startup/Shutdown > Manage Add-Ons in SteamVR"
        return 0
    }
    if (Test-Running $DkSteamVR) { Say '  [!!] SteamVR is running: its drivers and settings are put back once it is closed'; return 3 }
    $result = 0
    $file = $was['paths_file']
    try {
        $data = Read-Json $file
        if ((Get-Hash ([IO.File]::ReadAllBytes($file))) -eq $was['paths_ours']) { Write-FileBytes $file ([Convert]::FromBase64String($was['paths_before'])) }
        else {
            $before = @($was['drivers']); $now = @(Get-Strings $data 'external_drivers')
            $back = [Collections.ArrayList] @($now | Where-Object { -not (Test-SamePath $_ $was['plugin']) })
            for ($i = 0; $i -lt $before.Count; $i++) {
                # Registered before our start as well: in its old place, unless it was taken off the list since.
                if ((Test-SamePath $before[$i] $was['plugin']) -and @($now | Where-Object { Test-SamePath $_ $was['plugin'] }).Count) { $back.Insert([Math]::Min($i, $back.Count), $before[$i]) }
            }
            $data['external_drivers'] = $back.ToArray()
            if (Test-Same @(Get-Strings $data 'runtime') @($was['our_runtime'])) { $data['runtime'] = @($was['runtime']) }
            Write-FileText $file (ConvertTo-JsonText $data)
        }
        Say "Restored SteamVR's driver list ($file)."
    } catch { Say "  [!!] SteamVR's driver list not restored: $($_.Exception.GetBaseException().Message)"; $result = 2 }
    $file = $was['settings_file']
    try {
        $data = Read-Json $file
        if ((Get-Hash ([IO.File]::ReadAllBytes($file))) -eq $was['settings_ours']) {
            Write-FileBytes $file ([Convert]::FromBase64String($was['settings_before']))
        } else {
            foreach ($c in $was['settings']) { Reset-Setting $data $c }
            Write-FileText $file (ConvertTo-JsonText $data)
        }
        $off = @($was['settings'] | Where-Object { $_['key'] -eq 'enable' } | ForEach-Object { $_['section'] -replace '^driver_' })
        Say "Restored SteamVR's settings ($file)$(if ($off.Count) { ": $($off -join ', ') as before" })."
    } catch { Say "  [!!] SteamVR's settings not restored: $($_.Exception.GetBaseException().Message)"; $result = 2 }
    if ($result -eq 0) { Remove-Item -LiteralPath $State -Force } else { Say "  kept for another try: $State (launch-steamvr.ps1 -Restore)" }
    return $result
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
        'start' { Import-DkNative; Start-Session; exit 0 }
        'end' { exit (Stop-Session) }
        'check' { exit (Test-Games) }
        'guard' {
            $p = Get-Process -Id $Id -ErrorAction SilentlyContinue
            if ($p) { $p.WaitForExit() }
            while ($true) {
                # Taken back by the launcher, or a new session's by now: nothing to do.
                if (-not (Test-Path -LiteralPath $State)) { exit 0 }
                try { if ((Read-Json $State)['session'] -ne $Session) { exit 0 } } catch { exit 2 }
                if (-not (Test-Running $DkSteamVR)) { Start-Sleep 2; if (-not (Test-Running $DkSteamVR)) { break } }
                Start-Sleep 2
            }
            exit (Stop-Session)
        }
    }
} catch {
    Say "  [!!] $($_.Exception.GetBaseException().Message)"
    exit 2
}
