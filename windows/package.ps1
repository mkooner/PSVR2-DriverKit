<#
Makes the package Windows users get: the driver, the DriverKit app, the models and scripts it needs, licences, and a list of
every file with its SHA-256. Nothing is uploaded.

  powershell -NoProfile -ExecutionPolicy Bypass -File windows\package.ps1 -Version 0.6 -InstallDir <install folder> `
      -VcpkgInstalled <build folder>\vcpkg_installed\x64-windows -OrtDir <onnxruntime-win-x64-1.32.0> -OutDir <new folder>

Makes in -OutDir:
  PSVR2-DriverKit-<version>-windows-x64\       the package (package.json in it: version, commit, files, hashes)
  PSVR2-DriverKit-<version>-windows-x64.zip    the same
  windows-release.json                         what the app's Check for Updates reads: version, zip, size, SHA-256

-InstallDir is what build-driver.ps1 -SteamVRPlugin -Install made. Without the SteamVR plugin, the scripts, the app or a model it
makes no package, and names all that is missing before it begins; -Check only looks at that. It also stops at a DLL without a
known licence, a library without its licence's text, a runtime library that isn't there, and when a file still has the
builder's user name or folders in it. Doesn't overwrite or delete anything: the package folder must be new.

The app's icon and version are linked in here, not by a build script: Linux builds the same crate, and so doesn't change. An
app built with plain cargo has neither.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)] [string] $Version,
    [Parameter(Mandatory = $true)] [string] $InstallDir,
    [Parameter(Mandatory = $true)] [string] $VcpkgInstalled,
    [Parameter(Mandatory = $true)] [string] $OrtDir,
    [Parameter(Mandatory = $true)] [string] $OutDir,
    # A PSVR2-DriverKit.exe this script made before, for the same version. Default: built here, with cargo.
    [string] $App = '',
    # The folder with the app's scripts (launch-steamvr.ps1, ...). Default: this script's.
    [string] $ScriptsDir = '',
    # cargo's target folder for that build.
    [string] $CargoTarget = '',
    [int] $Jobs = 0,
    # Of the build in -InstallDir. Default: this repository's HEAD.
    [string] $Commit = '',
    [string] $Date = '',
    # Only says whether all is there that a package needs: makes nothing.
    [switch] $Check
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$tar = Join-Path $env:SystemRoot 'System32\tar.exe'
$utf8 = New-Object System.Text.UTF8Encoding($false)
$author = 'Mehrab Kooner' # in every copyright line; whoever builds it, no other name goes in
$cargoHome = if ($env:CARGO_HOME) { $env:CARGO_HOME } else { Join-Path $env:USERPROFILE '.cargo' }

if ($Version -notmatch '^\d+(\.\d+){1,2}(-[0-9A-Za-z.]+)?$') { throw "-Version takes a version such as 0.6 or 1.0-rc1, not '$Version'." }
$InstallDir = (Resolve-Path -LiteralPath $InstallDir).ProviderPath
$VcpkgInstalled = (Resolve-Path -LiteralPath $VcpkgInstalled).ProviderPath
$OrtDir = (Resolve-Path -LiteralPath $OrtDir).ProviderPath
# (Not in param(): with -File, PowerShell 5.1 has no $PSScriptRoot there yet.)
if ($ScriptsDir -eq '') { $ScriptsDir = $PSScriptRoot }
$ScriptsDir = (Resolve-Path -LiteralPath $ScriptsDir).ProviderPath
$OutDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
$name = "PSVR2-DriverKit-$Version-windows-x64"
$pkg = Join-Path $OutDir $name
$zip = "$pkg.zip"
foreach ($p in $pkg, $zip) { if (Test-Path -LiteralPath $p) { throw "$p is there already: pick another -OutDir, or remove it yourself." } }

# ---- what has to be in the app's folder, and where it comes from: all that the app, its scripts and the driver look for there ----
# (What the app looks for: launcher-gui/src/win/package.rs, whose test no_package_without_all_its_parts compares it with this. The
# kit: windows\app-scripts.md.)
$needed = [ordered]@{}
foreach ($f in 'openxr_monado.json', 'bin\monado-service.exe', 'bin\openxr_monado.dll', 'bin\onnxruntime.dll', 'bin\psvr2-hand-view.exe', 'bin\psvr2-eye-calibration.exe',
    'steamvr-monado-psvr2\driver.vrdrivermanifest', 'steamvr-monado-psvr2\resources\driver.vrresources', 'steamvr-monado-psvr2\bin\win64\driver_monado_psvr2.dll', 'steamvr-monado-psvr2\bin\win64\onnxruntime.dll') {
    $needed[$f] = Join-Path $InstallDir $f
}
foreach ($f in 'NOTICE', 'canned_gesture_classifier.onnx', 'gesture_embedder.onnx', 'hand_landmarks_detector.onnx') { $needed["models\mediapipe\$f"] = Join-Path $repo "models\mediapipe\$f" }
foreach ($f in 'NOTICE', 'LICENSE', 'backbone.onnx', 'fusion_multiv.onnx', 'fusion_singlev.onnx', 'regressor_k.onnx', 'regressor_u.onnx', 'skeleton_encoder.onnx', 'skinning_reference.onnx', 'temporal_step.onnx') {
    $needed["models\umetrack\$f"] = Join-Path $repo "models\umetrack\$f"
}
foreach ($f in 'launch-steamvr.ps1', 'launch-openxr.ps1', 'run-test.ps1', 'summarize.ps1') { $needed["kit\$f"] = Join-Path $ScriptsDir $f }
foreach ($f in 'driverkit-common.ps1', 'send-console.ps1', 'openvr_paths.ps1', 'stop-steamvr.ps1', 'cpusample.ps1', 'gesture_prompts_windows.py') { $needed["kit\tools\$f"] = Join-Path $ScriptsDir $f }
$needed['kit\tools\gesture_prompts.py'] = Join-Path $repo 'tools\gesture_prompts.py'
foreach ($f in 'steamvr_timeline.py', 'steamvr_frame_shift.py', 'steamvr_probe.py') { $needed["kit\analysis\$f"] = Join-Path $repo "analysis\$f" }
foreach ($f in 'README.md', 'ROOM.md') { $needed["kit\$f"] = Join-Path $repo $f }
if ($App -ne '') { $needed['PSVR2-DriverKit.exe'] = $App } # else it's built here
# Looked for as well, but nothing builds these for Windows yet: the app and the scripts do without, and say so. They go in once
# the install folder has them.
$notYet = [ordered]@{ 'bin\monado-ctl.exe' = Join-Path $InstallDir 'bin\monado-ctl.exe' }
foreach ($f in 'vrlaunch', 'vrframetiming', 'vrposelog', 'vrposeprobe', 'vrhandlog') { $notYet["kit\tools\$f.exe"] = Join-Path $InstallDir "kit\tools\$f.exe" }

$missing = @($needed.Keys | Where-Object { -not (Test-Path -LiteralPath $needed[$_] -PathType Leaf) })
$later = @($notYet.Keys | Where-Object { -not (Test-Path -LiteralPath $notYet[$_] -PathType Leaf) })
if ($missing.Count) {
    foreach ($k in $missing) { Write-Host "   missing: $k (from $($needed[$k]))" }
    throw "No package was made: $($missing.Count) of its $($needed.Count) parts aren't there, named above. The driver's are from build-driver.ps1 -SteamVRPlugin -Install."
}
if ($Check) {
    Write-Host "== All $($needed.Count) parts are there$(if ($App -eq '') { '; the app would be built' })"
    if ($later.Count) { Write-Host "   not built for Windows yet: $($later -join ', ')" }
    return
}
if ($Commit -eq '') {
    $Commit = (& git -C $repo rev-parse HEAD); if ($LASTEXITCODE -ne 0) { throw 'git failed: pass -Commit and -Date.' }
    $Date = (& git -C $repo log -1 --format=%cI $Commit)
}

function Copy-To([string] $From, [string] $To) {
    $d = Join-Path $pkg $To
    New-Item -ItemType Directory -Force -Path (Split-Path $d) | Out-Null
    Copy-Item -LiteralPath $From -Destination $d
}
function Write-Text([string] $To, [string] $Text) {
    $d = Join-Path $pkg $To
    New-Item -ItemType Directory -Force -Path (Split-Path $d) | Out-Null
    [IO.File]::WriteAllText($d, $Text, $utf8)
}
New-Item -ItemType Directory -Force -Path $pkg | Out-Null

# ---- the driver ----
Write-Host "== Driver from $InstallDir"
foreach ($f in Get-ChildItem -LiteralPath $InstallDir -Recurse -File) {
    $rel = $f.FullName.Substring($InstallDir.Length + 1)
    if ($rel -match '^(bin|steamvr-monado-psvr2)\\' -or $rel -eq 'openxr_monado.json') { Copy-To $f.FullName $rel }
}

# Microsoft's C++ libraries, beside the programs: allowed by its licence for what is in this folder, and nobody has to
# install them. The ones our programs are linked with (launcher-gui/src/win/checks.rs has the same list).
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$crt = Get-ChildItem -Path (Join-Path $vs 'VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT') -Directory | Sort-Object { [version]($_.Parent.Parent.Name) } | Select-Object -Last 1
if (-not $crt) { throw "Visual C++'s libraries (VC\Redist) weren't found in $vs." }
$crtNames = 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'concrt140.dll'
foreach ($n in $crtNames) { Copy-To (Join-Path $crt.FullName $n) "bin\$n" }
foreach ($n in $crtNames) { Copy-To (Join-Path $crt.FullName $n) "steamvr-monado-psvr2\bin\win64\$n" }
$crtVersion = $crt.Parent.Parent.Name

# ---- the app ----
if ($App -eq '') {
    Write-Host '== DriverKit app'
    if ($CargoTarget -eq '') { $CargoTarget = Join-Path $repo 'launcher-gui\target' }
    # Its icon and what Explorer shows under Details.
    $kits = (Get-ItemProperty 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots').KitsRoot10
    $rc = Get-ChildItem -Path (Join-Path $kits 'bin\10.*\x64\rc.exe') | Sort-Object { [version]$_.Directory.Parent.Name } | Select-Object -Last 1
    if (-not $rc) { throw "The Windows SDK's rc.exe wasn't found in $kits." }
    $CargoTarget = (New-Item -ItemType Directory -Force -Path $CargoTarget).FullName
    $rcFile = Join-Path $CargoTarget 'psvr2-driverkit.rc'; $res = Join-Path $CargoTarget 'psvr2-driverkit.res'
    $numbers = (@(($Version -replace '-.*', '').Split('.')) + 0, 0, 0)[0..3] -join ','
    $values = [ordered]@{ CompanyName = $author; FileDescription = 'PSVR2-DriverKit'; FileVersion = $Version; InternalName = 'PSVR2-DriverKit'
        LegalCopyright = "Copyright 2026, $author. Boost Software License 1.0"; OriginalFilename = 'PSVR2-DriverKit.exe'; ProductName = 'PSVR2-DriverKit'; ProductVersion = $Version }
    $strings = ($values.Keys | ForEach-Object { "    VALUE `"$_`", `"$($values[$_])`"" }) -join "`r`n"
    [IO.File]::WriteAllText($rcFile, @"
#pragma code_page(65001)
1 ICON "$((Join-Path $PSScriptRoot 'psvr2-driverkit.ico').Replace('\', '\\'))"
1 VERSIONINFO
FILEVERSION $numbers
PRODUCTVERSION $numbers
FILEOS 0x40004
FILETYPE 1
BEGIN
  BLOCK "StringFileInfo" BEGIN BLOCK "040904b0" BEGIN
$strings
  END END
  BLOCK "VarFileInfo" BEGIN VALUE "Translation", 0x409, 1200 END
END
"@, $utf8)
    & $rc.FullName /nologo /fo $res $rcFile
    if ($LASTEXITCODE -ne 0) { throw "rc.exe failed ($LASTEXITCODE)." }
    $cargo = @('rustc', '--release', '--locked', '--bin', 'PSVR2-DriverKit', '--manifest-path', (Join-Path $repo 'launcher-gui\Cargo.toml'), '--target-dir', $CargoTarget)
    if ($Jobs -gt 0) { $cargo += @('-j', $Jobs) }
    $cargo += @('--', '-C', "link-arg=$res")
    # With the C++ libraries inside: it has to start on a PC without them, to say what's missing. Without the builder's folders
    # (the last one that fits counts).
    $flags = '-C', 'target-feature=+crt-static', '-C', 'link-arg=/PDBALTPATH:%_PDB%', "--remap-path-prefix=$env:USERPROFILE=~", "--remap-path-prefix=$cargoHome=cargo", "--remap-path-prefix=$repo=PSVR2-DriverKit", "--remap-path-prefix=$CargoTarget=target"
    $before = $env:CARGO_ENCODED_RUSTFLAGS; $env:CARGO_ENCODED_RUSTFLAGS = $flags -join [char]0x1f
    $ErrorActionPreference = 'Continue' # cargo writes its progress to stderr
    & cargo @cargo
    $code = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'; $env:CARGO_ENCODED_RUSTFLAGS = $before
    if ($code -ne 0) { throw "cargo failed ($code)." }
    $App = Join-Path $CargoTarget 'release\PSVR2-DriverKit.exe'
}
$has = (Get-Item -LiteralPath $App).VersionInfo.ProductVersion
if ($has -ne $Version) { throw "$App says it is version '$has', not ${Version}: only this script puts icon and version in." }
Copy-To (Resolve-Path -LiteralPath $App).ProviderPath 'PSVR2-DriverKit.exe'

# ---- models: only those whose licence lets us pass them on, with their notices. Not Mercury's two (none stated). ----
foreach ($m in 'mediapipe', 'umetrack') {
    $files = @(Get-ChildItem -LiteralPath (Join-Path $repo "models\$m") -File)
    if (-not ($files | Where-Object { $_.Name -eq 'NOTICE' })) { throw "models\$m has no NOTICE." }
    foreach ($f in $files) { Copy-To $f.FullName "models\$m\$($f.Name)" }
}

# ---- the kit (windows\driverkit-app.md, section 1; windows\app-scripts.md) ----
foreach ($k in $needed.Keys) { if ($k -like 'kit\*') { Copy-To $needed[$k] $k } }
foreach ($k in $notYet.Keys) { if ($k -like 'kit\*' -and $later -notcontains $k) { Copy-To $notYet[$k] $k } }

# ---- licences ----
Write-Host '== Licences'
$notices = New-Object System.Collections.ArrayList
function Add-Notice([string] $What, [string] $Ver, [string] $Licence, [string] $Files) { [void]$notices.Add([pscustomobject]@{ What = $What; Version = $Ver; Licence = $Licence; Files = $Files }) }
Copy-To (Join-Path $repo 'LICENSE') 'licenses\PSVR2-DriverKit.txt'
Add-Notice 'PSVR2-DriverKit' $Version 'BSL-1.0' 'licenses\PSVR2-DriverKit.txt'
# Texts that are the same for everybody; MIT's has a line to fill in, so that one goes with each holder's below.
$texts = @{}
Get-ChildItem -LiteralPath (Join-Path $repo 'monado\LICENSES') -File -Filter *.txt | ForEach-Object { $texts[$_.BaseName] = [IO.File]::ReadAllText($_.FullName).Trim() }
foreach ($l in $texts.Keys) { if ($l -ne 'MIT') { Write-Text "licenses\monado\$l.txt" ($texts[$l] + "`n") } }
$mit = $texts['MIT'].Substring($texts['MIT'].IndexOf('Permission is hereby granted'))
Add-Notice 'Monado' '' 'BSL-1.0' 'licenses\monado\BSL-1.0.txt'

# What Monado has of others: their licence files, else the notices in the sources themselves.
function Get-Header([string] $File) {
    $lines = @(Get-Content -LiteralPath $File -Encoding UTF8 -TotalCount 40)
    $who = @($lines | Where-Object { $_ -match '(?i)copyright' -and $_ -notmatch '(?i)copyright (notice|holder|owner)|SPDX-License' } | ForEach-Object { ($_ -replace '^[\s/*#!;-]+', '' -replace '^\W*@?(SPDX-FileCopyrightText:|brief)\s*', '').Trim() })
    $id = ''; foreach ($l in $lines) { if ($l -match 'SPDX-License-Identifier:\s*([A-Za-z0-9 .()+-]+)') { $id = $Matches[1].Trim(); break } }
    if ($id -eq '' -and ($lines -join ' ') -match 'Licensed under the Apache License, Version 2.0') { $id = 'Apache-2.0' }
    [pscustomobject]@{ Who = $who; Licence = $id }
}
$other = New-Object System.Text.StringBuilder
function Add-Other([string] $Title, [string[]] $Who, [string] $Licence) {
    foreach ($l in [regex]::Matches($Licence, '[A-Za-z][A-Za-z0-9.-]*[0-9A-Za-z]') | ForEach-Object { $_.Value } | Where-Object { $_ -notin 'AND', 'OR', 'WITH' }) {
        if (-not $texts.ContainsKey($l)) { throw "No text for the licence $l of $Title in monado\LICENSES." }
    }
    [void]$other.AppendLine("==== ${Title}: $Licence")
    foreach ($w in $Who) { [void]$other.AppendLine($w) }
    if ($Licence -match '\bMIT\b') { [void]$other.AppendLine(); [void]$other.AppendLine($mit) }
    [void]$other.AppendLine()
}
$external = Join-Path $repo 'monado\src\external'
# Not in what we ship: tests, Android, a web page. metrics: Monado's own (its README says from where), and names no licence.
foreach ($d in Get-ChildItem -LiteralPath $external -Directory | Where-Object { $_.Name -notin 'Catch2', 'android-jni-wrap', 'jnipp', 'mermaid', 'metrics' }) {
    $found = $false
    $all = @(Get-ChildItem -LiteralPath $d.FullName -Recurse -File)
    if (-not ($all | Where-Object { $_.Extension -match '^\.(c|h|cpp|hpp)$' })) { continue } # only build files, Monado's
    foreach ($f in $all | Where-Object { $_.Name -match '^(LICEN[CS]E|COPYING|NOTICE)' }) {
        [void]$other.AppendLine("==== $($f.FullName.Substring($external.Length + 1).Replace('\', '/'))"); [void]$other.AppendLine([IO.File]::ReadAllText($f.FullName).Trim()); [void]$other.AppendLine(); $found = $true
    }
    foreach ($f in $all | Where-Object { $_.Extension -eq '.license' }) {
        $h = Get-Header $f.FullName
        if ($h.Licence -eq '' -or $h.Who.Count -eq 0) { throw "$($f.FullName) names no holder or licence." }
        Add-Other "$($d.Name)/$($f.BaseName)" $h.Who $h.Licence; $found = $true
    }
    # The sources' own notices, one entry for each licence.
    $heads = @($all | Where-Object { $_.Extension -match '^\.(c|h|cpp|hpp|proto)$' } | ForEach-Object { Get-Header $_.FullName } | Where-Object { $_.Licence -ne '' })
    foreach ($g in $heads | Group-Object Licence) {
        $who = @($g.Group | ForEach-Object { $_.Who } | Where-Object { $_ } | Sort-Object -Unique)
        if ($who.Count) { Add-Other $d.Name $who $g.Name; $found = $true }
    }
    if (-not $found) {
        foreach ($f in $all) {
            # The notice at its end, not the line at the top that points there.
            $m = [regex]::Match([IO.File]::ReadAllText($f.FullName), '(?ms)^/\* LICENSE:.*?(?=\*/)')
            if ($m.Success) { [void]$other.AppendLine("==== $($d.Name)/$($f.Name)"); [void]$other.AppendLine($m.Value.Substring(2).Trim()); [void]$other.AppendLine(); $found = $true }
        }
    }
    if (-not $found) { throw "monado\src\external\$($d.Name) has no licence text or notice." }
}
# Parts of Monado's own sources that are under another licence than BSL-1.0.
$xrt = Join-Path $repo 'monado\src\xrt'
foreach ($f in Get-ChildItem -LiteralPath $xrt -Recurse -File | Where-Object { $_.Extension -match '^\.(c|h|cpp|hpp|comp|vert|frag|glsl|license)$' -and $_.FullName -notmatch '\\targets\\(android_common|openxr_android)\\' }) {
    $h = Get-Header $f.FullName
    if ($h.Licence -ne '' -and $h.Licence -notmatch '\bBSL-1\.0\b') { Add-Other $f.FullName.Substring($xrt.Length + 1).Replace('\', '/') $h.Who $h.Licence }
}
Write-Text 'licenses\monado\third-party.txt' ("Parts of Monado by others. Licences named without their text: see the files beside this one.`r`n`r`n" + $other.ToString())
Add-Notice "Monado's parts by others (src/external, and some of its own files)" '' 'named with each' 'licenses\monado\third-party.txt'
# The app's pictures of the headset and the controllers. (Its icon is our own.)
$pictures = @(Get-ChildItem -LiteralPath (Join-Path $repo 'launcher-gui\assets') -File -Filter *.png)
$credits = foreach ($f in $pictures) {
    if (-not (Test-Path -LiteralPath "$($f.FullName).license")) { throw "$($f.Name) has no licence file." }
    "==== $($f.Name)`r`n" + [IO.File]::ReadAllText("$($f.FullName).license").Trim() + "`r`n"
}
Write-Text 'licenses\pictures.txt' ($credits -join "`r`n")
Add-Notice "The app's pictures of the headset and the controllers" '' 'CC-BY-SA-4.0, CC-BY-4.0' 'licenses\pictures.txt'
foreach ($n in 'LICENSE', 'ThirdPartyNotices.txt') { Copy-To (Join-Path $OrtDir $n) "licenses\onnxruntime\$n" }
Add-Notice 'ONNX Runtime (Microsoft)' ((Get-Content -LiteralPath (Join-Path $OrtDir 'VERSION_NUMBER') -Raw).Trim()) 'MIT' 'licenses\onnxruntime\'
Add-Notice 'Microsoft Visual C++ runtime' $crtVersion 'Microsoft Software License Terms, Visual Studio 2022: Distributable Code' 'https://visualstudio.microsoft.com/license-terms/'
Add-Notice 'MediaPipe hand models (Google)' '' 'Apache-2.0' 'models\mediapipe\NOTICE'
Add-Notice 'UmeTrack hand models (Meta)' '' 'CC-BY-NC-4.0: not for commercial use' 'models\umetrack\NOTICE, LICENSE'

# vcpkg's: which port each DLL is from; a new DLL has to be added here, with its licence looked at.
$ports = [ordered]@{
    '^SDL2' = 'sdl2'; '^abseil' = 'abseil'; '^ceres' = 'ceres'; '^cjson' = 'cjson'; '^gflags' = 'gflags'; '^glog' = 'glog'; '^hidapi' = 'hidapi'
    '^(jpeg62|turbojpeg)' = 'libjpeg-turbo'; '^liblzma' = 'liblzma'; '^libpng' = 'libpng'; '^libprotobuf' = 'protobuf'; '^(libwebp|libsharpyuv)' = 'libwebp'
    '^libusb' = 'libusb'; '^metis' = 'metis'; '^opencv_' = 'opencv4'; '^pthreadVCE' = 'pthreads'; '^tiff' = 'tiff'; '^vulkan-1' = 'vulkan-loader'; '^z\.dll' = 'zlib'
}
$ours = '^(openxr_monado|driver_monado_psvr2|onnxruntime|onnxruntime_providers_shared|openvr_api)\.dll$'
foreach ($d in Get-ChildItem -LiteralPath $pkg -Recurse -File -Filter *.dll) {
    if ($d.Name -match $ours -or $crtNames -contains $d.Name) { continue }
    if (-not ($ports.Keys | Where-Object { $d.Name -match $_ })) { throw "No licence known for $($d.Name): add its vcpkg port to `$ports in package.ps1." }
}
# All ports, as some are only linked into others' DLLs. Not the ones that only build.
foreach ($p in Get-ChildItem -LiteralPath (Join-Path $VcpkgInstalled 'share') -Directory) {
    $c = Join-Path $p.FullName 'copyright'; $spdx = Join-Path $p.FullName 'vcpkg.spdx.json'
    if ($p.Name -match '^(vcpkg-|pkgconf$|vulkan$)' -or -not (Test-Path -LiteralPath $c)) { continue }
    $licence = 'see the file'; $ver = ''
    if (Test-Path -LiteralPath $spdx) {
        $info = @((Get-Content -LiteralPath $spdx -Raw | ConvertFrom-Json).packages | Where-Object { $_.name -eq $p.Name })[0]
        if ($info) { $ver = $info.versionInfo; if ($info.licenseConcluded -and $info.licenseConcluded -notmatch '^(NOASSERTION|LicenseRef-vcpkg-null)$') { $licence = $info.licenseConcluded } }
    }
    Copy-To $c "licenses\vcpkg\$($p.Name).txt"
    Add-Notice $p.Name $ver $licence "licenses\vcpkg\$($p.Name).txt"
}
foreach ($port in $ports.Values) { if (-not (Test-Path -LiteralPath (Join-Path $pkg "licenses\vcpkg\$port.txt"))) { throw "vcpkg's $port has no copyright file in $VcpkgInstalled." } }

# The app's crates.
$tree = & cargo tree --locked --manifest-path (Join-Path $repo 'launcher-gui\Cargo.toml') --target x86_64-pc-windows-msvc -e normal --prefix none --format '{p}|{l}'
if ($LASTEXITCODE -ne 0) { throw 'cargo tree failed.' }
$crates = @(foreach ($l in ($tree | ForEach-Object { $_ -replace ' \(\*\)$', '' -replace ' \(proc-macro\)', '' } | Sort-Object -Unique)) {
        if ($l -match '^(\S+) v(\S+)\|(.*)$' -and $Matches[1] -ne 'psvr2-driverkit') { [pscustomobject]@{ Name = $Matches[1]; Version = $Matches[2]; Licence = $Matches[3] } }
    })
if ($crates.Count -lt 20) { throw "cargo tree gave only $($crates.Count) crates." }
$text = New-Object System.Text.StringBuilder
$shared = @() # licences whose text goes once at the end, for crates that come without
foreach ($c in $crates) {
    if ($c.Licence -eq '') { throw "The crate $($c.Name) $($c.Version) names no licence." }
    [void]$text.AppendLine("==== $($c.Name) $($c.Version): $($c.Licence)")
    $src = @(Get-ChildItem -Path (Join-Path $cargoHome "registry\src\*\$($c.Name)-$($c.Version)") -Directory -ErrorAction SilentlyContinue)[0]
    if (-not $src) { throw "The sources of $($c.Name) $($c.Version) aren't in ${cargoHome}: run cargo fetch." }
    # Also in folders: what is packed with it (fonts) has its own.
    $found = @(Get-ChildItem -LiteralPath $src.FullName -Recurse -File | Where-Object { $_.Name -match '^(LICEN[CS]E|COPYING|NOTICE|UNLICENSE|COPYRIGHT)' -or ($_.Extension -eq '.txt' -and $_.Directory.Name -eq 'fonts') })
    foreach ($l in $found) { [void]$text.AppendLine("---- $($l.FullName.Substring($src.FullName.Length + 1).Replace('\', '/'))"); [void]$text.AppendLine([IO.File]::ReadAllText($l.FullName).Trim()) }
    if (-not ($found | Where-Object { $_.Directory.FullName -eq $src.FullName })) {
        # No text for its code: who wrote it, and the text of a licence it offers that is the same for everybody.
        $take = @('Apache-2.0', 'BSL-1.0', 'CC0-1.0', 'Zlib' | Where-Object { $c.Licence -match "\b$([regex]::Escape($_))\b" })[0]
        if (-not $take) { throw "The crate $($c.Name) $($c.Version) has no licence text, and none is known for $($c.Licence)." }
        $toml = [IO.File]::ReadAllText((Join-Path $src.FullName 'Cargo.toml'))
        $by = [regex]::Match($toml, '(?ms)^authors\s*=\s*\[(.*?)\]').Groups[1].Value -replace '[\s"]+', ' '
        $where = [regex]::Match($toml, '(?m)^repository\s*=\s*"(.*?)"').Groups[1].Value
        [void]$text.AppendLine("By:$(if ($by.Trim()) { $by.TrimEnd(', ') } else { ' its authors' }), $where"); [void]$text.AppendLine("Used here under $take, whose text is at the end of this file.")
        $shared += $take
    }
    foreach ($font in @{ 'OFL-1.1' = 'OFL'; 'Ubuntu-font-1.0' = 'UFL' }.GetEnumerator()) {
        if ($c.Licence -match [regex]::Escape($font.Key) -and -not ($found | Where-Object { $_.Name -match $font.Value })) { throw "The crate $($c.Name) has no text of $($font.Key)." }
    }
    [void]$text.AppendLine()
}
foreach ($l in $shared | Sort-Object -Unique) { [void]$text.AppendLine("==== The text of $l"); [void]$text.AppendLine($texts[$l]); [void]$text.AppendLine() }
Write-Text 'licenses\rust-crates.txt' $text.ToString()
Add-Notice "$($crates.Count) Rust crates in PSVR2-DriverKit.exe" '' ((@($crates | ForEach-Object { $_.Licence } | Sort-Object -Unique) -join '; ')) 'licenses\rust-crates.txt'

$lines = @("PSVR2-DriverKit $Version for Windows: what is in it, and under which licence.", '',
    'libusb is under the LGPL 2.1 or later: it is a DLL of its own (bin\libusb-1.0.dll), which you may replace with your own build.',
    'Its source: https://github.com/libusb/libusb/releases',
    'Hand tracking also uses two models by Mercury, which are not in this package: the app downloads them when hand tracking is first used.', '')
$lines += $notices | ForEach-Object { "$($_.What) $($_.Version)".Trim(); "    Licence: $($_.Licence)"; "    Text:    $($_.Files)" }
Write-Text 'licenses\NOTICES.txt' (($lines -join "`r`n") + "`r`n")

# ---- nobody's folders: the libraries' build information and checks name the builder's ----
Write-Host "== The builder's folders"
function Get-Root([string] $Path) {
    $parts = @($Path.TrimEnd('\').Split('\') | Where-Object { $_ })
    if ($parts.Count -lt 2 -or $parts[0] -notmatch '^[A-Za-z]:$' -or $parts[1] -match '^(Windows|Program Files.*|ProgramData)$') { return }
    $parts[0..$(if ($parts[1] -eq 'Users') { [Math]::Min(2, $parts.Count - 1) } else { 1 })] -join '\'
}
$git = [string](& git -C $repo rev-parse --path-format=absolute --git-common-dir)
$roots = @($env:USERPROFILE, $repo, $git.Replace('/', '\'), $InstallDir, $VcpkgInstalled, $OrtDir, $OutDir, $CargoTarget, $cargoHome, $env:VCPKG_ROOT, 'C:\vcpkg') | Where-Object { $_ } | ForEach-Object { Get-Root $_ } | Sort-Object -Unique
# As text and as UTF-16, whichever way the slashes go, and doubled as in source text.
$one = $roots | ForEach-Object { ($_.Split('\') | ForEach-Object { [regex]::Escape($_) }) -join '[\\/]{1,2}' }
$two = $roots | ForEach-Object { ($_.Split('\') | ForEach-Object { ($_.ToCharArray() | ForEach-Object { [regex]::Escape([string]$_) + '\x00' }) -join '' }) -join '(?:[\\/]\x00){1,2}' }
$folders = New-Object regex((@($one) + @($two) -join '|'), 'IgnoreCase, CultureInvariant')
$after = $author -replace ('^' + [regex]::Escape($env:USERNAME)), ''; # The author's own name may stay; a program can have it in pieces of 8 letters.
$after = if ($after -eq $author) { "`n`n" } else { $after.Substring(0, 2) }
$wide = { param($s) ($s.ToCharArray() | ForEach-Object { [regex]::Escape([string]$_) + '\x00' }) -join '' }
$user = New-Object regex("(?<![A-Za-z])$([regex]::Escape($env:USERNAME))(?!$([regex]::Escape($after))|[a-z])|(?<![A-Za-z]\x00)$(& $wide $env:USERNAME)(?!$(& $wide $after)|[a-z]\x00)", 'IgnoreCase, CultureInvariant')
$latin = [Text.Encoding]::GetEncoding(28591)
$left = @()
foreach ($f in Get-ChildItem -LiteralPath $pkg -Recurse -File) {
    $data = $latin.GetString([IO.File]::ReadAllBytes($f.FullName))
    # In programs, written over in place: only text for messages. A signed one stays as its maker signed it.
    if ($f.Extension -match '^\.(exe|dll)$' -and $folders.IsMatch($data) -and (Get-AuthenticodeSignature -LiteralPath $f.FullName).Status -ne 'Valid') {
        $n = $folders.Matches($data).Count
        $data = $folders.Replace($data, { param($m) $m.Value -replace '[^\x00]', '*' })
        [IO.File]::WriteAllBytes($f.FullName, $latin.GetBytes($data))
        Write-Host "   $($f.Name): $n"
    }
    foreach ($m in @($folders.Match($data)) + @($user.Match($data))) {
        if ($m.Success) { $left += "$($f.FullName.Substring($pkg.Length + 1)): " + ($data.Substring([Math]::Max(0, $m.Index - 20), [Math]::Min(100, $data.Length - [Math]::Max(0, $m.Index - 20))) -replace '\x00', '' -replace '[^\x20-\x7e]', '.') }
    }
}
if ($left.Count) { throw "The builder's name or folders are still in:`r`n$($left -join "`r`n")" }

# ---- once more, in the package itself ----
$expected = @($needed.Keys) + 'PSVR2-DriverKit.exe' + @($crtNames | ForEach-Object { "bin\$_"; "steamvr-monado-psvr2\bin\win64\$_" })
$lost = @($expected | Select-Object -Unique | Where-Object { -not (Test-Path -LiteralPath (Join-Path $pkg $_) -PathType Leaf) })
if ($lost.Count) { throw "The package has no $($lost -join ', '), which has to be in it." }

# ---- the list of files ----
Write-Host '== Hashes'
$files = @(Get-ChildItem -LiteralPath $pkg -Recurse -File | Sort-Object FullName | ForEach-Object {
        [ordered]@{ path = $_.FullName.Substring($pkg.Length + 1).Replace('\', '/'); size = $_.Length; sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLower() } })
$manifest = [ordered]@{ format = 1; name = 'PSVR2-DriverKit'; version = $Version; commit = $Commit; date = $Date; files = $files }
Write-Text 'package.json' ($manifest | ConvertTo-Json -Depth 4)

Write-Host '== Zip'
& $tar -a -cf $zip -C $OutDir $name
if ($LASTEXITCODE -ne 0) { throw "tar failed ($LASTEXITCODE)." }
$release = [ordered]@{ version = $Version; file = "$name.zip"; size = (Get-Item -LiteralPath $zip).Length; sha256 = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLower() }
[IO.File]::WriteAllText((Join-Path $OutDir 'windows-release.json'), ($release | ConvertTo-Json), $utf8)

$size = ($files | ForEach-Object { $_.size } | Measure-Object -Sum).Sum
Write-Host ("== Done: {0} files, {1:N0} MB, zip {2:N0} MB: {3}" -f $files.Count, ($size / 1MB), ($release.size / 1MB), $zip)
if ($later.Count) { Write-Host "   not in it, as nothing builds them for Windows yet: $($later -join ', ')" }
Write-Host '   not signed: Windows will warn when it is started (windows\driverkit-app.md)'
