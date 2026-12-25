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
# script is asked to close it once it is up (a lock beside its own, <record>.stop), and this one waits for that. When it has
# ended by itself, nothing more is closed here: what runs then may be a SteamVR that the player has just started.
# launch-steamvr.ps1 itself gives -Id: only these programs (its own SteamVR's).
# Exit code: 0 SteamVR is closed, 1 it isn't (yet), or one was left open. Only this user's programs are ended.

#Requires -Version 5.1
param ([int[]] $Id = @())
$common = "$PSScriptRoot\driverkit-common.ps1"
. $common
$stopWait = Get-Seconds 'STOP_WAIT' 20; $termWait = Get-Seconds 'TERM_WAIT' 5
# The programs meant: those given, else the SteamVR that runs, with every program that comes while it does. One that is started
# after it has closed isn't.
$script:mine = @{}; foreach ($i in $Id) { $script:mine[$i] = $true }
function Get-Mine([string[]] $Names) {
    if (-not $Id.Count) {
        $now = @(Get-Running $DkSteamVRAll)
        if (-not $script:mine.Count -or @($now | Where-Object { $_.ProcessName -in $DkSteamVRAny -and $script:mine[$_.Id] }).Count) { foreach ($p in $now) { $script:mine[$p.Id] = $true } }
    }
    Get-Running $Names | Where-Object { $script:mine[$_.Id] }
}
function Test-Mine([string[]] $Names) { return @(Get-Mine $Names).Count -gt 0 }
function Wait-MineGone([double] $Seconds, [string[]] $Names) {
    $end = [DateTime]::UtcNow.AddSeconds($Seconds)
    while (Test-Mine $Names) { if ([DateTime]::UtcNow -ge $end) { return $false }; Start-Sleep -Milliseconds 200 }
    return $true
}
function Close-Mine([string[]] $Names) { return [DkNative]::CloseWindows([int[]] @(Get-Mine $Names | ForEach-Object { $_.Id })) }

# Which driver SteamVR's log says it loaded: 'sony' (also if ours is there too), 'ours', or '' (neither, yet).
function Get-Loaded {
    $lines = @(Get-ServerLog (& (Find-KitFile 'openvr_paths.ps1') dir log))
    if (@($lines -match 'Loaded server driver playstation_vr2 ').Count) { return 'sony' }
    if (@($lines -match 'Loaded server driver monado_psvr2 ').Count) { return 'ours' }
    return ''
}
# May it be ended by force? Never with Sony's driver in it, whoever started it. If the log names neither, it is looked at again for
# 5 s. If it stays unknown, SteamVR isn't forced: Sony's may be in it all the same. Only what is left of launch-steamvr.ps1's own
# (-Id) without a vrserver is: the drivers run in that.
$script:loaded = ''; $script:unknown = $false # (what the log said: once vrserver has ended, it can't be asked any more)
function Test-OurDriver {
    for ($i = 0; $script:loaded -ne 'sony' -and $i -lt 10; $i++) {
        $now = Get-Loaded; if ($now) { $script:loaded = $now }
        if ($script:loaded -or -not (Test-Mine 'vrserver')) { break }
        Start-Sleep -Milliseconds 500
    }
    if ($script:loaded) { return $script:loaded -eq 'ours' }
    $script:unknown = -not $Id.Count -or (Test-Mine 'vrserver')
    return -not $script:unknown
}

Import-DkNative
$state = "$DkVrPath.psvr2-driverkit-session"
# (Made before the look at the lock, so that the launcher can't end unnoticed in between. $null: Windows doesn't let us.)
$done = if (-not $Id.Count) { try { New-Object Threading.EventWaitHandle($false, [Threading.EventResetMode]::ManualReset, (Get-EndedName $state)) } catch { $null } }
$itself = $false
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
        # (It says so right after it has freed its lock. One that was killed doesn't.)
        if (-not (Test-Held "$state.running")) { $itself = $done -and $done.WaitOne(3000) }
    } finally { if ($ask) { $ask.Dispose() }; if ($done) { $done.Dispose() } }
    if ([DateTime]::UtcNow -ge $end) { Say '  [!!] DriverKit''s SteamVR start hasn''t ended within 5 minutes'; if (-not (Test-Mine $DkSteamVRAny)) { exit 1 } }
    if (-not (Test-Mine $DkSteamVRAny)) { exit 0 }
    # It didn't end, or was killed: go on only if SteamVR's log says that our driver runs in it, and not Sony's.
    if (-not $itself) { for ($i = 0; $i -lt 20 -and -not (Get-Loaded) -and (Test-Mine $DkSteamVRAny); $i++) { Start-Sleep -Milliseconds 500 } }
    if (-not (Test-Mine $DkSteamVRAny)) { exit 0 }
    if ($itself -or (Get-Loaded) -ne 'ours') {
        Say "  [!!] SteamVR still runs: $(@(Get-Mine $DkSteamVRAny | ForEach-Object { "$($_.ProcessName) ($($_.Id))" }) -join ', '). It may be one that you started yourself, so it is left open. To close it, stop it again"
        exit 1
    }
} elseif ($done) { $done.Dispose() }
if (-not (Test-Mine $DkSteamVRAny)) { exit 0 }
$script:loaded = Get-Loaded; $script:force = $false
# What comes next, for the messages. (Decided here, not before: Sony's driver is only loaded some seconds after SteamVR's start.)
function Get-Next { $script:force = Test-OurDriver; if ($script:force) { ': ending it' } }
Say "  closing SteamVR: $(@(Get-Mine $DkSteamVRAll | ForEach-Object { "$($_.ProcessName) ($($_.Id))" }) -join ', ')"
if (Test-Mine 'vrmonitor') {
    # (Just started, it has no window for a moment.)
    for ($i = 0; ($asked = Close-Mine 'vrmonitor') -eq 0 -and $i -lt 12 -and (Test-Mine 'vrmonitor'); $i++) { Start-Sleep -Milliseconds 250 }
    if ($asked -eq 0) { Say "  [??] SteamVR's window isn't shown, so it can't be closed properly$(Get-Next)" }
    elseif (Wait-MineGone $stopWait $DkSteamVRAny) { exit 0 }
    else { Say "  [??] SteamVR didn't close within $stopWait s$(Get-Next)" }
} else { $asked = 0; Say "  [??] SteamVR's window (vrmonitor) isn't running, so nothing can close SteamVR properly$(Get-Next)" }

function Exit-Open {
    $what = if ($asked) { 'SteamVR is still closing' } else { 'SteamVR still runs, and couldn''t be asked to close' }
    Say "  [!!] ${what}: $(@(Get-Mine $DkSteamVRAny | ForEach-Object { "$($_.ProcessName) ($($_.Id))" }) -join ', '). It isn't ended by force, as $(if ($script:unknown) { "SteamVR's log doesn't say which driver runs in it" } else { "it doesn't run DriverKit's driver alone" }): Sony's may be saving its room map$(if ($script:unknown) { '. Close it in its own window' })"
    exit 1
}
if (-not $force) {
    if ($asked -eq 0 -and (Close-Mine $DkSteamVRAll) -gt 0) { $asked = 1; if (Wait-MineGone $stopWait $DkSteamVRAny) { exit 0 } }
    Exit-Open
}

$asked = Close-Mine $DkSteamVRAll
if ($asked -gt 0 -and (Wait-MineGone $termWait $DkSteamVRAll)) { exit 0 }
if ((Get-Loaded) -eq 'sony') { Exit-Open } # (the last look)
foreach ($p in @(Get-Mine $DkSteamVRAll)) { try { $p.Kill() } catch { Write-Verbose "$_" } }
if (-not (Wait-MineGone 5 $DkSteamVRAll)) { Say "  [!!] SteamVR's programs can't be ended: $(@(Get-Mine $DkSteamVRAll | ForEach-Object { "$($_.Id) $($_.Name)" }) -join ', ')"; exit 1 }
Say '  SteamVR was ended by force'
exit 0
