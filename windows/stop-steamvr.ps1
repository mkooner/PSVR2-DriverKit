# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of tools/stop-steamvr.sh: ends SteamVR, always. Closing its window (vrmonitor) closes it properly, so that
# comes first. Where that window isn't there or doesn't get it done in time, what is left is ended by force: Windows has no
# gentler way for programs without a window.
#
#   stop-steamvr.ps1            $env:STOP_WAIT = 20; $env:TERM_WAIT = 5: seconds for each step
#
# Exit code: 0 SteamVR is closed, 1 it couldn't be. Only this user's programs are ended.

#Requires -Version 5.1
param ()
$common = "$PSScriptRoot\driverkit-common.ps1"
. $common
$stopWait = [double] (Get-Var 'STOP_WAIT' '20'); $termWait = [double] (Get-Var 'TERM_WAIT' '5')
$all = 'vrmonitor', 'vrserver', 'vrcompositor', 'vrdashboard', 'vrwebhelper'

Import-DkNative
if (Test-Running 'vrmonitor') {
    if ([DkNative]::CloseWindows([int[]] @(Get-Running 'vrmonitor' | ForEach-Object { $_.Id })) -eq 0) { Say "  [??] SteamVR's window isn't shown, so it can't be closed properly: ending SteamVR" }
    elseif (Wait-Gone $stopWait $DkSteamVR) { exit 0 }
    else { Say "  [??] SteamVR didn't close within $stopWait s: ending it" }
} elseif (Test-Running 'vrserver') { Say "  [??] SteamVR's window (vrmonitor) isn't running, so nothing can close SteamVR properly: ending it" }
else { exit 0 }

$asked = [DkNative]::CloseWindows([int[]] @(Get-Running $all | ForEach-Object { $_.Id }))
if ($asked -gt 0 -and (Wait-Gone $termWait $all)) { exit 0 }
foreach ($p in @(Get-Running $all)) { try { $p.Kill() } catch { Write-Verbose "$_" } }
if (-not (Wait-Gone 5 $all)) { Say "  [!!] SteamVR's programs can't be ended: $(@(Get-Running $all | ForEach-Object { "$($_.Id) $($_.Name)" }) -join ', ')"; exit 1 }
Say '  SteamVR was ended by force'
exit 0
