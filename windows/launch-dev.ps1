# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of launch-dev.sh, for developers: SteamVR with a development build, for this session only.
#
#   launch-dev.ps1
#   launch-dev.ps1 -Record          also record the controller tracker's input with the controllers' and headset's sensors,
#                                   for offline replay (large)
#   launch-dev.ps1 -RecordCamera    also record the bottom camera pair (logs\camera-*.pv2c, ~30 MB/s: keep the run short)
#   $env:DEV_BUILD = 'C:\path\to\build'; launch-dev.ps1   another build folder (default: ..\trial\build)

#Requires -Version 5.1
param ([switch] $Record, [switch] $RecordCamera, [switch] $Restore)
$common = @("$PSScriptRoot\driverkit-common.ps1", "$PSScriptRoot\tools\driverkit-common.ps1") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
. $common
$dev = Get-Var 'DEV_BUILD' (Join-Path $DkKit '..\trial\build')
if (-not (Test-Path -LiteralPath "$dev\steamvr-monado-psvr2\bin\win64\driver_monado_psvr2.dll")) { Say "  [!!] No SteamVR driver in $dev (build it: ninja -C $dev)"; exit 1 }
Say "== Development build: $dev"
$set = @{ MONADO_BUILD = (Resolve-Path -LiteralPath $dev).ProviderPath }
if ($Record) { $set.RECORD_DATASET = '1'; $set.TRACKING = '1'; Say "== Recording the controller tracker's input for offline replay (logs\dataset-*, sense-*, record-*)" }
if ($RecordCamera) { $set.RECORD_CAMERA = '1'; Say '== Recording the bottom camera pair for offline hand tracking replay (logs\camera-*.pv2c, ~30 MB/s)' }
$old = @{}
foreach ($k in $set.Keys) { $old[$k] = [Environment]::GetEnvironmentVariable($k); Set-Var $k $set[$k] }
try { & (Find-KitFile 'launch-steamvr.ps1') -Restore:$Restore } finally { foreach ($k in $old.Keys) { Set-Var $k $old[$k] } }
exit $LASTEXITCODE
