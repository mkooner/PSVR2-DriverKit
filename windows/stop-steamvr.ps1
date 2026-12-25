# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of tools/stop-steamvr.sh: ends SteamVR. Closing its window (vrmonitor) closes it properly, so that comes
# first. Where that window isn't there or doesn't get it done in time, a SteamVR on our driver is ended by force: Windows has
# no gentler way for programs without a window. One that doesn't run our driver never is: Sony's may be writing its room map.
#
#   stop-steamvr.ps1            $env:STOP_WAIT = 20; $env:TERM_WAIT = 5: seconds for each step
#
# That is the SteamVR that runs, whoever started it. While launch-steamvr.ps1 is still having one started, or it restarts, that
# script is asked to close it once it is up (a lock beside its own, <record>.stop), and this one waits for that.
# launch-steamvr.ps1 itself gives -Id: only these programs (its own SteamVR's).
# Exit code: 0 SteamVR is closed, 1 it isn't (yet). Only this user's programs are ended.

#Requires -Version 5.1
param ([int[]] $Id = @())
$common = "$PSScriptRoot\driverkit-common.ps1"
. $common
$stopWait = Get-Seconds 'STOP_WAIT' 20; $termWait = Get-Seconds 'TERM_WAIT' 5
function Get-Mine([string[]] $Names) { Get-Running $Names | Where-Object { -not $Id.Count -or $_.Id -in $Id } }
function Test-Mine([string[]] $Names) { return @(Get-Mine $Names).Count -gt 0 }
function Wait-MineGone([double] $Seconds, [string[]] $Names) {
    $end = [DateTime]::UtcNow.AddSeconds($Seconds)
    while (Test-Mine $Names) { if ([DateTime]::UtcNow -ge $end) { return $false }; Start-Sleep -Milliseconds 200 }
    return $true
}
function Close-Mine([string[]] $Names) { return [DkNative]::CloseWindows([int[]] @(Get-Mine $Names | ForEach-Object { $_.Id })) }

# Does it run our driver? Its log says which it loaded. Before that, or without a log: one that started after DriverKit wrote its
# record got DriverKit's setup.
function Test-OurDriver {
    if ($Id.Count) { return $true }
    $lines = @(Get-ServerLog (& (Find-KitFile 'openvr_paths.ps1') dir log))
    if (@($lines -match 'Loaded server driver monado_psvr2 ').Count) { return $true }
    if (@($lines -match 'Loaded server driver playstation_vr2 ').Count) { return $false }
    $record = @("$state", "$state.copy" | Where-Object { Test-Path -LiteralPath $_ })
    if (-not $record.Count) { return $false }
    $since = (Get-Item -LiteralPath $record[0]).LastWriteTime
    return -not @(Get-Mine 'vrserver' | Where-Object { $t = try { $_.StartTime } catch { $null }; -not $t -or $t -lt $since }).Count
}

Import-DkNative
$state = "$DkVrPath.psvr2-driverkit-session"
if (-not $Id.Count -and (Test-Held "$state.running") -and ((Test-Running 'restarthelper') -or -not (Test-Running 'vrmonitor'))) {
    Say '  DriverKit is still having SteamVR started, or SteamVR restarts: it is closed as soon as it is up'
    try { $ask = Enter-Lock "$state.stop" 1 } catch { Say "  [!!] $($_.Exception.GetBaseException().Message)"; exit 1 } # ($null: another one asks already)
    try {
        # Steam may take 3 minutes. Once SteamVR is up: its window comes within 20 s, then the steps below.
        $end = [DateTime]::UtcNow.AddSeconds(300); $up = $null
        while ((Test-Held "$state.running") -and [DateTime]::UtcNow -lt $end) {
            if (-not (Test-Running 'vrserver')) { $up = $null }
            elseif (-not $up) { $up = [DateTime]::UtcNow }
            elseif (([DateTime]::UtcNow - $up).TotalSeconds -gt 45 + $stopWait + $termWait) { break }
            Start-Sleep -Milliseconds 500
        }
    } finally { if ($ask) { $ask.Dispose() } }
    if ([DateTime]::UtcNow -ge $end) { Say '  [!!] DriverKit''s SteamVR start hasn''t ended within 5 minutes'; if (-not (Test-Mine $DkSteamVRAny)) { exit 1 } }
}
if (-not (Test-Mine $DkSteamVRAny)) { exit 0 }
$force = Test-OurDriver; $next = if ($force) { ': ending it' } else { '' }
Say "  closing SteamVR: $(@(Get-Mine $DkSteamVRAll | ForEach-Object { "$($_.ProcessName) ($($_.Id))" }) -join ', ')"
if (Test-Mine 'vrmonitor') {
    # (Just started, it has no window for a moment.)
    for ($i = 0; ($asked = Close-Mine 'vrmonitor') -eq 0 -and $i -lt 12 -and (Test-Mine 'vrmonitor'); $i++) { Start-Sleep -Milliseconds 250 }
    if ($asked -eq 0) { Say "  [??] SteamVR's window isn't shown, so it can't be closed properly$next" }
    elseif (Wait-MineGone $stopWait $DkSteamVRAny) { exit 0 }
    else { Say "  [??] SteamVR didn't close within $stopWait s$next" }
} else { $asked = 0; Say "  [??] SteamVR's window (vrmonitor) isn't running, so nothing can close SteamVR properly$next" }

if (-not $force) {
    if ($asked -eq 0 -and (Close-Mine $DkSteamVRAll) -gt 0) { $asked = 1; if (Wait-MineGone $stopWait $DkSteamVRAny) { exit 0 } }
    $what = if ($asked) { 'SteamVR is still closing' } else { 'SteamVR still runs, and couldn''t be asked to close' }
    Say "  [!!] ${what}: $(@(Get-Mine $DkSteamVRAny | ForEach-Object { "$($_.ProcessName) ($($_.Id))" }) -join ', '). It doesn't run DriverKit's driver, so it isn't ended by force: Sony's may be saving its room map"
    exit 1
}

$asked = Close-Mine $DkSteamVRAll
if ($asked -gt 0 -and (Wait-MineGone $termWait $DkSteamVRAll)) { exit 0 }
foreach ($p in @(Get-Mine $DkSteamVRAll)) { try { $p.Kill() } catch { Write-Verbose "$_" } }
if (-not (Wait-MineGone 5 $DkSteamVRAll)) { Say "  [!!] SteamVR's programs can't be ended: $(@(Get-Mine $DkSteamVRAll | ForEach-Object { "$($_.Id) $($_.Name)" }) -join ', ')"; exit 1 }
Say '  SteamVR was ended by force'
exit 0
