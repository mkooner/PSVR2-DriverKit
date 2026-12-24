<#
Makes the package Windows users get: the driver, the DriverKit app, the models and scripts it needs, licences, and a list of
every file with its SHA-256. Nothing is uploaded.

  powershell -NoProfile -ExecutionPolicy Bypass -File windows\package.ps1 -Version 0.6 -InstallDir <install folder> `
      -VcpkgInstalled <build folder>\vcpkg_installed\x64-windows -OrtDir <onnxruntime-win-x64-1.32.0> -OutDir <new folder>

Makes in -OutDir:
  PSVR2-DriverKit-<version>-windows-x64\       the package (package.json in it: version, commit, files, hashes)
  PSVR2-DriverKit-<version>-windows-x64.zip    the same
  windows-release.json                         what the app's Check for Updates reads: version, zip, size, SHA-256

-InstallDir is what build-driver.ps1 -Install made. Stops rather than leave something out that has to be there: a DLL
without a known licence, a model, a runtime library. Doesn't overwrite or delete anything: the package folder must be new.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)] [string] $Version,
    [Parameter(Mandatory = $true)] [string] $InstallDir,
    [Parameter(Mandatory = $true)] [string] $VcpkgInstalled,
    [Parameter(Mandatory = $true)] [string] $OrtDir,
    [Parameter(Mandatory = $true)] [string] $OutDir,
    # A PSVR2-DriverKit.exe to take. Default: built here, with cargo.
    [string] $App = '',
    # cargo's target folder for that build.
    [string] $CargoTarget = '',
    [int] $Jobs = 0,
    # Of the build in -InstallDir. Default: this repository's HEAD.
    [string] $Commit = '',
    [string] $Date = ''
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$tar = Join-Path $env:SystemRoot 'System32\tar.exe'
$utf8 = New-Object System.Text.UTF8Encoding($false)

if ($Version -notmatch '^\d+(\.\d+){1,2}(-[0-9A-Za-z.]+)?$') { throw "-Version takes a version such as 0.6 or 1.0-rc1, not '$Version'." }
$InstallDir = (Resolve-Path -LiteralPath $InstallDir).ProviderPath
$VcpkgInstalled = (Resolve-Path -LiteralPath $VcpkgInstalled).ProviderPath
$OrtDir = (Resolve-Path -LiteralPath $OrtDir).ProviderPath
foreach ($need in 'bin\monado-service.exe', 'bin\openxr_monado.dll', 'bin\onnxruntime.dll', 'openxr_monado.json') {
    if (-not (Test-Path -LiteralPath (Join-Path $InstallDir $need))) { throw "$need isn't in ${InstallDir}: is it from build-driver.ps1 -Install?" }
}
$OutDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
$name = "PSVR2-DriverKit-$Version-windows-x64"
$pkg = Join-Path $OutDir $name
$zip = "$pkg.zip"
foreach ($p in $pkg, $zip) { if (Test-Path -LiteralPath $p) { throw "$p is there already: pick another -OutDir, or remove it yourself." } }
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
if (Test-Path -LiteralPath (Join-Path $pkg 'steamvr-monado-psvr2\bin\win64')) {
    foreach ($n in $crtNames) { Copy-To (Join-Path $crt.FullName $n) "steamvr-monado-psvr2\bin\win64\$n" }
}
$crtVersion = $crt.Parent.Parent.Name

# ---- the app ----
if ($App -eq '') {
    Write-Host '== DriverKit app'
    if ($CargoTarget -eq '') { $CargoTarget = Join-Path $repo 'launcher-gui\target' }
    $cargo = @('build', '--release', '--locked', '--manifest-path', (Join-Path $repo 'launcher-gui\Cargo.toml'), '--target-dir', $CargoTarget)
    if ($Jobs -gt 0) { $cargo += @('-j', $Jobs) }
    # With the C++ libraries inside: it has to start on a PC without them, to say what's missing.
    $before = $env:RUSTFLAGS; $env:RUSTFLAGS = '-C target-feature=+crt-static'
    $ErrorActionPreference = 'Continue' # cargo writes its progress to stderr
    & cargo @cargo
    $rc = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'; $env:RUSTFLAGS = $before
    if ($rc -ne 0) { throw "cargo failed ($rc)." }
    $App = Join-Path $CargoTarget 'release\PSVR2-DriverKit.exe'
}
Copy-To (Resolve-Path -LiteralPath $App).ProviderPath 'PSVR2-DriverKit.exe'

# ---- models: only those whose licence lets us pass them on, with their notices. Not Mercury's two (none stated). ----
foreach ($m in 'mediapipe', 'umetrack') {
    $files = @(Get-ChildItem -LiteralPath (Join-Path $repo "models\$m") -File)
    if (-not ($files | Where-Object { $_.Name -eq 'NOTICE' })) { throw "models\$m has no NOTICE." }
    foreach ($f in $files) { Copy-To $f.FullName "models\$m\$($f.Name)" }
}

# ---- the kit (windows\driverkit-app.md, section 1) ----
$kit = [ordered]@{
    'launch-steamvr.ps1' = 'windows\launch-steamvr.ps1'; 'launch-openxr.ps1' = 'windows\launch-openxr.ps1'
    'run-test.ps1' = 'windows\run-test.ps1'; 'summarize.ps1' = 'windows\summarize.ps1'
    'tools\stop-steamvr.ps1' = 'windows\stop-steamvr.ps1'
    'tools\openvr_paths.py' = 'tools\openvr_paths.py'; 'tools\cpusample.py' = 'tools\cpusample.py'; 'tools\gesture_prompts.py' = 'tools\gesture_prompts.py'
    'analysis\steamvr_frame_shift.py' = 'analysis\steamvr_frame_shift.py'; 'analysis\steamvr_probe.py' = 'analysis\steamvr_probe.py'
    'analysis\steamvr_timeline.py' = 'analysis\steamvr_timeline.py'
    'README.md' = 'README.md'; 'ROOM.md' = 'ROOM.md'
}
$missing = @()
foreach ($k in $kit.Keys) {
    $from = Join-Path $repo $kit[$k]
    if (Test-Path -LiteralPath $from) { Copy-To $from "kit\$k" } else { $missing += $k }
}
$vrlaunch = Join-Path $InstallDir 'kit\tools\vrlaunch.exe'
if (Test-Path -LiteralPath $vrlaunch) { Copy-To $vrlaunch 'kit\tools\vrlaunch.exe' } else { $missing += 'tools\vrlaunch.exe' }

# ---- licences ----
Write-Host '== Licences'
$notices = New-Object System.Collections.ArrayList
function Add-Notice([string] $What, [string] $Ver, [string] $Licence, [string] $Files) { [void]$notices.Add([pscustomobject]@{ What = $What; Version = $Ver; Licence = $Licence; Files = $Files }) }
Copy-To (Join-Path $repo 'LICENSE') 'licenses\PSVR2-DriverKit.txt'
Add-Notice 'PSVR2-DriverKit' $Version 'BSL-1.0' 'licenses\PSVR2-DriverKit.txt'
Get-ChildItem -LiteralPath (Join-Path $repo 'monado\LICENSES') -File | ForEach-Object { Copy-To $_.FullName "licenses\monado\$($_.Name)" }
Add-Notice 'Monado, with the libraries in its src/external' '' 'BSL-1.0, and those in the folder for its parts' 'licenses\monado\'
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
$cargoHome = if ($env:CARGO_HOME) { $env:CARGO_HOME } else { Join-Path $env:USERPROFILE '.cargo' }
$crates = @(foreach ($l in ($tree | ForEach-Object { $_ -replace ' \(\*\)$', '' -replace ' \(proc-macro\)', '' } | Sort-Object -Unique)) {
        if ($l -match '^(\S+) v(\S+)\|(.*)$' -and $Matches[1] -ne 'psvr2-driverkit') { [pscustomobject]@{ Name = $Matches[1]; Version = $Matches[2]; Licence = $Matches[3] } }
    })
if ($crates.Count -lt 20) { throw "cargo tree gave only $($crates.Count) crates." }
$text = New-Object System.Text.StringBuilder
foreach ($c in $crates) {
    if ($c.Licence -eq '') { throw "The crate $($c.Name) $($c.Version) names no licence." }
    [void]$text.AppendLine("==== $($c.Name) $($c.Version): $($c.Licence)")
    $src = @(Get-ChildItem -Path (Join-Path $cargoHome "registry\src\*\$($c.Name)-$($c.Version)") -Directory -ErrorAction SilentlyContinue)[0]
    if ($src) {
        foreach ($l in Get-ChildItem -LiteralPath $src.FullName -File | Where-Object { $_.Name -match '^(LICEN[CS]E|COPYING|NOTICE|UNLICENSE|COPYRIGHT)' }) {
            [void]$text.AppendLine("---- $($l.Name)"); [void]$text.AppendLine([IO.File]::ReadAllText($l.FullName).Trim())
        }
    }
    [void]$text.AppendLine()
}
Write-Text 'licenses\rust-crates.txt' $text.ToString()
Add-Notice "$($crates.Count) Rust crates in PSVR2-DriverKit.exe" '' ((@($crates | ForEach-Object { $_.Licence } | Sort-Object -Unique) -join '; ')) 'licenses\rust-crates.txt'

$lines = @("PSVR2-DriverKit $Version for Windows: what is in it, and under which licence.", '',
    'libusb is under the LGPL 2.1 or later: it is a DLL of its own (bin\libusb-1.0.dll), which you may replace with your own build.',
    'Its source: https://github.com/libusb/libusb/releases',
    'Hand tracking also uses two models by Mercury, which are not in this package: the app downloads them when hand tracking is first used.', '')
$lines += $notices | ForEach-Object { "$($_.What) $($_.Version)".Trim(); "    Licence: $($_.Licence)"; "    Text:    $($_.Files)" }
Write-Text 'licenses\NOTICES.txt' (($lines -join "`r`n") + "`r`n")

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
if (-not (Test-Path -LiteralPath (Join-Path $pkg 'steamvr-monado-psvr2'))) { Write-Host '   without the SteamVR driver: it is not in the install folder' }
if ($missing.Count) { Write-Host "   not in the kit yet: $($missing -join ', ')" }
Write-Host '   not signed: Windows will warn when it is started (windows\driverkit-app.md)'
