# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of launch-openxr.sh: runs any OpenXR app directly on our Monado (no SteamVR).
#
#   launch-openxr.ps1 C:\path\to\app.exe [app arguments...]
#
# Checks that nothing else holds the headset, starts monado-service and waits until it listens, runs the app with
# XR_RUNTIME_JSON pointing at our runtime (the PC's own OpenXR runtime isn't changed; Windows' OpenXR loader ignores that
# variable in an administrator's window), and stops monado-service when the app exits or on Ctrl+C. Its log is in logs\.
# Settings are environment variables, the same as on Linux (windows\app-scripts.md). The exit code is the app's.

#Requires -Version 5.1
[CmdletBinding(PositionalBinding = $false)]
param ([Parameter(Position = 0)] [string] $App = '', [Parameter(ValueFromRemainingArguments = $true)] [string[]] $AppArguments = @())
$common = @("$PSScriptRoot\driverkit-common.ps1", "$PSScriptRoot\tools\driverkit-common.ps1") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $common) { Write-Host '  [!!] driverkit-common.ps1 is missing next to this script: install DriverKit again'; exit 1 }
. $common
function Fail([string] $Why) { Say "  [!!] $Why"; exit 1 }

if (-not $App) { Say 'usage: launch-openxr.ps1 C:\path\to\openxr-app.exe [arguments...]'; exit 1 }
if (-not (Test-Path -LiteralPath $App -PathType Leaf)) { Fail "App not found: $App" }
$App = (Resolve-Path -LiteralPath $App).ProviderPath
if ([IO.Path]::GetExtension($App) -ne '.exe') { Fail "Not a program: $App (give the .exe inside the app's folder)" }
$build = Get-DriverFolder
$service = Find-Service $build; $manifest = Find-Manifest $build
if (-not $service) { Fail "no monado-service.exe in ${build}: install the driver first (DriverKit: Driver tab)" }
if (-not $manifest) { Fail "no OpenXR runtime (openxr_monado.json) in ${build}: repair the install (DriverKit: Driver tab)" }
$service = (Resolve-Path -LiteralPath $service).ProviderPath; $manifest = (Resolve-Path -LiteralPath $manifest).ProviderPath
$runs = Get-SteamVRText ' and holds the headset' -Refuse; if ($runs) { Fail "$runs." }
if (Test-Running 'monado-service') { Fail 'A monado-service is already running: stop it first (DriverKit, or a key in its window).' }

Import-DkNative
New-Item -ItemType Directory -Force $DkLogs | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$log = "$DkLogs\monado-$stamp.log"

# The variables below are for this run only: the window it was started in gets its own back at the end of this file. (What is
# between isn't indented for it.)
$callers = [Environment]::GetEnvironmentVariables()
try {

$refresh = Get-Var 'REFRESH' '90'
if ($refresh -notin '90', '120') { Say "  [!!] REFRESH=$refresh not supported (90 or 120), using 90"; $env:PSVR2_REFRESH_HZ = '89.91' }
elseif (-not $env:PSVR2_REFRESH_HZ) { $env:PSVR2_REFRESH_HZ = if ($refresh -eq '120') { '119.88' } else { '89.91' } }
Say "  refresh: $env:PSVR2_REFRESH_HZ Hz (REFRESH=90|120)"
if ((Get-Var 'BASALT' '0') -eq '1') { Say '  [--] Basalt referee (BASALT): not available on Windows yet, the driver runs without it' }
if ((Get-Var 'RECOLOR_CAMERA' '0') -eq '1') { Say '  [--] Recolor camera (RECOLOR_CAMERA): not available on Windows yet, the picture stays black and white' }
if ((Get-Var 'SMOOTH_CORRECTION' '1') -eq '0') { $env:PSVR2_SMOOTH_CORRECTION_MS = '0'; Say '  SMOOTH_CORRECTION=0: earlier correction blend (velocity without the correction''s motion)' }
$env:PSVR2_RECORD_FILE = Get-Var 'PSVR2_RECORD_FILE' "$DkLogs\record-$stamp-openxr.csv"
foreach ($n in 'XRT_LOG', 'PSVR2_LOG', 'CONSTELLATION_TRACKER_LOG') { Set-Var $n (Get-Var $n 'info') }
if ((Get-Var 'TRACKING' '0') -eq '1') { $env:XRT_COMPOSITOR_FRAME_LOG = Get-Var 'XRT_COMPOSITOR_FRAME_LOG' "$DkLogs\compframes-$stamp-openxr.csv"; Say "  tracking: $env:XRT_COMPOSITOR_FRAME_LOG" }
$jitter = (Get-Var 'JITTER_CHECK' '0') -eq '1'
if ($jitter) { $env:U_PACING_APP_LOG = 'debug'; Say "  JITTER_CHECK=1: pacer log on, CPU per thread to $DkLogs\monado-cpu-$stamp.csv" }
$env:XRT_NO_STDIN = $null # with it the service wouldn't look for the key that ends it
$pipe = if ($DkTest) { "monado_comp_ipc-test-$(Split-Path -Leaf $DkTest)" } else { 'monado_comp_ipc' }

Say "Starting monado-service ($log)..."
[DkNative]::CatchCtrlC()
$status = 1; $cpu = $null; $s = $null
try {
    $s = Start-Quiet $service @() $log
    $end = [DateTime]::UtcNow.AddSeconds(20); $ready = $false
    while (-not $ready -and [DateTime]::UtcNow -lt $end -and -not [DkNative]::Interrupted) {
        if ($s.HasExited) {
            Say "monado-service exited during startup, last lines of ${log}:"
            Get-Content -LiteralPath $log -Tail 20 | ForEach-Object { Say $_ }
            exit 1
        }
        $ready = [DkNative]::HasPipe($pipe)
        if (-not $ready) { Start-Sleep -Milliseconds 200 }
    }
    if ([DkNative]::Interrupted) { $status = 130; exit 130 }
    if (-not $ready) { Say "monado-service didn't come up within 20 s, see $log"; exit 1 }
    Say "Monado is ready. Running $App $AppArguments"
    if ($jitter) {
        $f = Find-KitFile 'cpusample.ps1'
        if ($f) { $cpu = Start-QuietScript $f @("$DkLogs\monado-cpu-$stamp.csv", [IO.Path]::GetFileNameWithoutExtension($App), 'monado-service') $null "$DkLogs\monado-cpu-$stamp-summary.txt" }
    }
    # The app in this window, as from a shell. Ctrl+C reaches it too.
    $old = $env:XR_RUNTIME_JSON; $env:XR_RUNTIME_JSON = $manifest
    try {
        $start = @{ FilePath = $App; WorkingDirectory = $PWD.ProviderPath; NoNewWindow = $true; PassThru = $true }
        if ($AppArguments.Count) { $start.ArgumentList = Join-Arguments $AppArguments }
        $p = Start-Process @start
        $null = $p.Handle # (keeps the exit code)
    } finally { Set-Var 'XR_RUNTIME_JSON' $old }
    $asked = $null
    while (-not $p.WaitForExit(250)) {
        if ($s.HasExited) { Say '  [??] monado-service ended while the app runs' ; while (-not $p.WaitForExit(250) -and -not [DkNative]::Interrupted) { } }
        if (-not [DkNative]::Interrupted) { continue }
        if (-not $asked) { $asked = [DateTime]::UtcNow; Say ''; Say 'Interrupted, stopping...'; $null = [DkNative]::CloseWindows([int[]] @($p.Id)) }
        elseif (([DateTime]::UtcNow - $asked).TotalSeconds -gt 10) { $p.Kill() }
    }
    $status = if ([DkNative]::Interrupted) { 130 } else { $p.ExitCode }
    if ($cpu) {
        $null = Stop-Quiet $cpu; $cpu = $null
        Say 'CPU per thread:'; [IO.File]::ReadAllLines("$DkLogs\monado-cpu-$stamp-summary.txt") | ForEach-Object { Say $_ }
    }
    Say "App exited ($status)."
} catch { Say "  [!!] $($_.Exception.GetBaseException().Message)"; $status = 1 }
finally {
    if ($cpu) { $null = Stop-Quiet $cpu }
    if ($s -and -not $s.HasExited) {
        Say 'Stopping monado-service...'
        # It turns the controllers off at the end: 2 s normally, up to 8 s.
        if (-not (Stop-Quiet $s 'Key' 30)) { Say '  [??] it didn''t end when asked and was ended by force: the headset and the controllers can stay on (unplug the headset, hold PS on each controller)' }
    }
    Say "monado-service log: $log"
    [DkNative]::ReleaseCtrlC()
}
exit $status

} finally { Reset-Variables $callers }
