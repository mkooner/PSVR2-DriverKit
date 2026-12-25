# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of install-recolor.sh: what the driver's recolor helper (experimental: colour for the camera picture in
# mixed reality games) needs, into %LOCALAPPDATA%\PSVR2-DriverKit\recolor (RECOLOR_DIR overrides it):
#
#   onnxruntime\  Microsoft's ONNX Runtime package for Windows
#   webgpu\       ONNX Runtime's WebGPU plugin: the model runs on the GPU
#   model\        the colouring model (DDColor-Tiny, Apache-2.0, the same file as on Linux)
#
# Every download is a pinned version, checked against its SHA-256. Already there and correct: skipped.
# THE HELPER ITSELF (psvr2-recolor) ISN'T AVAILABLE ON WINDOWS YET: nothing uses these files until it is.
#
#   install-recolor.ps1 [-Check]     -Check: only report what's missing (exit 1 if anything is)

#Requires -Version 5.1
param ([switch] $Check)
. "$PSScriptRoot\driverkit-common.ps1"
$dir = Get-Var 'RECOLOR_DIR' (Join-Path $DkConfig 'recolor')
$ortVersion = '1.32.0'
$ort = @{ Url = "https://github.com/microsoft/onnxruntime/releases/download/v$ortVersion/onnxruntime-win-x64-$ortVersion.zip"; Sha = 'aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127'; File = 'ort.zip' }
$webgpuVersion = '0.6.0'
$webgpu = @{ Url = 'https://files.pythonhosted.org/packages/0e/12/25312b2220bdf969a6cdc937e0faad9d6456cadbd602e88bced36f1011af/onnxruntime_ep_webgpu-0.6.0-py3-none-win_amd64.whl'; Sha = '00853e242f74f4b9072e1620bce9222547c2f988265eb674b5749680c8d62fb9'; File = 'webgpu.zip' }
$modelFile = 'ddcolor-tiny-256-b2.onnx'
$model = @{ Url = "https://github.com/mkooner/PSVR2-DriverKit/releases/download/v0.4/$modelFile"; Sha = 'e215326ec1c1c48853046fa96038369770ce43852474e455102399f4570eee4b'; File = $modelFile }
# windows\tests: other files under the same names, with their hashes.
if ($DkTest) { foreach ($p in $ort, $webgpu, $model) { $p.Url = "file:///$($DkTest.Replace('\', '/').Replace(' ', '%20'))/downloads/$($p.File)"; $p.Sha = Get-EnvFileValue "$DkTest\downloads\sha.txt" $p.File } }

function Test-Sha([string] $File, [string] $Sha) { return (Test-Path -LiteralPath $File -PathType Leaf) -and (Get-FileHash -LiteralPath $File -Algorithm SHA256).Hash -eq $Sha }
function Test-Text([string] $File, [string] $Text) { return (Test-Path -LiteralPath $File) -and [IO.File]::ReadAllText($File).Trim() -eq $Text }

if (-not [Environment]::Is64BitOperatingSystem) { Say 'ERROR: recolor''s packages are for 64-bit PCs only'; exit 1 }
$haveOrt = (Test-Path -LiteralPath "$dir\onnxruntime\include\onnxruntime_cxx_api.h") -and (Test-Path -LiteralPath "$dir\onnxruntime\lib\onnxruntime.dll") -and (Test-Text "$dir\onnxruntime\VERSION_NUMBER" $ortVersion)
$haveWebgpu = (Test-Path -LiteralPath "$dir\webgpu\onnxruntime_providers_webgpu.dll") -and (Test-Text "$dir\webgpu\VERSION" $webgpuVersion)
$haveModel = Test-Sha "$dir\model\$modelFile" $model.Sha
$missing = @(); if (-not $haveOrt) { $missing += "ONNX Runtime $ortVersion" }; if (-not $haveWebgpu) { $missing += "WebGPU plugin $webgpuVersion" }; if (-not $haveModel) { $missing += 'model' }
Say "== Recolor: $dir"
if (-not $missing.Count) { Say "  everything is installed (ONNX Runtime $ortVersion, WebGPU plugin $webgpuVersion, model)"; exit 0 }
Say "  missing: $($missing -join ' ')"
if ($Check) { exit 1 }

$tmp = Join-Path ([IO.Path]::GetTempPath()) "psvr2-recolor-$PID"
function Get-Package($Package) {
    Say "  downloading $(Split-Path -Leaf $Package.Url)"
    $f = Join-Path $tmp $Package.File
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    & "$env:SystemRoot\System32\curl.exe" -fsSL --retry 3 -o $f $Package.Url
    $code = $LASTEXITCODE; $ErrorActionPreference = $old
    if ($code -ne 0) { throw "$($Package.File) couldn't be downloaded (curl: $code)" }
    if (-not (Test-Sha $f $Package.Sha)) { throw "$($Package.File) doesn't match its SHA-256 (download damaged or changed): not installed" }
    return $f
}
function Expand-Package([string] $Zip, [string] $To) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($Zip, $To)
}
# The new folder in the old one's place.
function Set-Folder([string] $From, [string] $To) {
    if (Test-Path -LiteralPath $To) { Remove-Item -LiteralPath $To -Recurse -Force }
    New-Item -ItemType Directory -Force (Split-Path $To) | Out-Null
    Move-Item -LiteralPath $From -Destination $To
}
try {
    New-Item -ItemType Directory -Force $tmp, $dir | Out-Null
    if (-not $haveOrt) {
        Expand-Package (Get-Package $ort) "$tmp\ort"
        Set-Folder "$tmp\ort\onnxruntime-win-x64-$ortVersion" "$dir\onnxruntime"
        Say "  ONNX Runtime $ortVersion installed"
    }
    if (-not $haveWebgpu) {
        # A wheel is a zip: the plugin and the libraries it brings are needed, not its Python part.
        Expand-Package (Get-Package $webgpu) "$tmp\webgpu"
        New-Item -ItemType Directory -Force "$tmp\webgpu-dlls" | Out-Null
        Get-ChildItem -LiteralPath "$tmp\webgpu\onnxruntime_ep_webgpu" -Filter *.dll | Move-Item -Destination "$tmp\webgpu-dlls"
        if (-not (Test-Path -LiteralPath "$tmp\webgpu-dlls\onnxruntime_providers_webgpu.dll")) { throw 'the WebGPU package has no onnxruntime_providers_webgpu.dll' }
        [IO.File]::WriteAllText("$tmp\webgpu-dlls\VERSION", "$webgpuVersion`n")
        Set-Folder "$tmp\webgpu-dlls" "$dir\webgpu"
        Say "  WebGPU plugin $webgpuVersion installed"
    }
    if (-not $haveModel) {
        $f = Get-Package $model
        New-Item -ItemType Directory -Force "$dir\model" | Out-Null
        Move-Item -LiteralPath $f -Destination "$dir\model\$modelFile" -Force
        Say '  model installed'
    }
} catch { Say "ERROR: $($_.Exception.GetBaseException().Message)"; exit 1 }
finally { if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Recurse -Force } }
Say "  done: recolor's packages are in $dir"
Say "  (the program that uses them, psvr2-recolor, isn't available on Windows yet)"
exit 0
