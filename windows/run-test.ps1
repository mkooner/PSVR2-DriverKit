# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of run-test.sh: a controller tracking test. Runs monado-service with tracking debug logs, records
# everything to logs\<timestamp>.log, then prints a stage-by-stage summary.
#
#   run-test.ps1 [seconds]   (default 90)

#Requires -Version 5.1
param ([Parameter(Position = 0)] [int] $Seconds = 90)
$common = @("$PSScriptRoot\driverkit-common.ps1", "$PSScriptRoot\tools\driverkit-common.ps1") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $common) { Write-Host '  [!!] driverkit-common.ps1 is missing next to this script: install DriverKit again'; exit 1 }
. $common
$build = Get-DriverFolder
$service = Find-Service $build
New-Item -ItemType Directory -Force $DkLogs | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$log = "$DkLogs\$stamp.log"

Say '== Pre-flight'
if (-not $service) { Say "  [!!] monado-service.exe not found in $build (set MONADO_BUILD to the driver's folder)"; exit 1 }
$ok = $true
if (Test-Headset) { Say '  [ok] PS VR2 headset on USB (054c:0cde)' } else { Say '  [!!] PS VR2 headset not found on USB (054c:0cde): check the PC adapter, USB and power'; $ok = $false }
$sense = @(Get-SenseControllers)
foreach ($c in @(@('left', '0E45'), @('right', '0E46'))) {
    $have = $sense | Where-Object { $_.Id -eq $c[1] -and $_.Link }
    if ($have) { Say "  [ok] Sense $($c[0]) controller ($($have.Link))" } else { Say "  [!!] Sense $($c[0]) controller not found: pair over Bluetooth or plug in USB, and press PS"; $ok = $false }
}
if (Test-Running 'monado-service') { Say '  [!!] another monado-service is running, stop it first'; exit 1 }
$runs = Get-SteamVRText ' and may hold the headset' -Refuse; if ($runs) { Say "  [!!] $runs"; $ok = $false }
if (-not $ok) {
    Write-Host -NoNewline 'Some checks failed. Run anyway? [y/N] '
    $a = [Console]::In.ReadLine() # (nobody there: no)
    if ($a -ne 'y') { Say ''; exit 1 }
}
Say ''
Say "== Running monado-service for ${Seconds}s"
Say '   Put the headset on a stable surface or wear it, and hold BOTH controllers in front of'
Say '   the headset cameras about 30-60cm away. Move them slowly after ~10s.'
Say "   Log: $log"
Say ''

# The variables below are for this run only: the window it was started in gets its own back at the end of this file. (What is
# between isn't indented for it.)
$callers = [Environment]::GetEnvironmentVariables()
try {

foreach ($n in 'XRT_LOG', 'PSVR2_LOG', 'PSSENSE_LOG', 'CONSTELLATION_TRACKER_LOG', 'T_LED_SYNC_REFINEMENT_LOG') { Set-Var $n 'debug' }
$env:T_CONSTELLATION_SENSOR_FUSION_LOG = Get-Var 'FUSION_LOG' 'debug'
$env:PSVR2_POSE_FILTER = Get-Var 'POSE_FILTER' '1'
$env:PSVR2_RECORD_FILE = "$DkLogs\record-$stamp-filter$env:PSVR2_POSE_FILTER.csv"
$env:XRT_NO_STDIN = $null

Import-DkNative
[DkNative]::CatchCtrlC()
$p = $null
try {
    $p = Start-Quiet (Resolve-Path -LiteralPath $service).ProviderPath @() $log
    $end = [DateTime]::UtcNow.AddSeconds($Seconds)
    while (-not $p.HasExited -and [DateTime]::UtcNow -lt $end -and -not [DkNative]::Interrupted) { Start-Sleep -Milliseconds 200 }
} finally {
    if ($p -and -not (Stop-Quiet $p 'Key' 30)) { Say '  [??] monado-service didn''t end when asked and was ended by force: the headset and the controllers can stay on' }
    [DkNative]::ReleaseCtrlC()
}
Say "monado-service exited (code $($p.ExitCode))"
Say ''
& (Find-KitFile 'summarize.ps1') $log
exit $LASTEXITCODE

} finally { Reset-Variables $callers }
