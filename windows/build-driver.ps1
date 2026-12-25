# =============================================================================
#  build-driver.ps1 - builds the PSVR2-DriverKit driver on Windows
# =============================================================================
#
#  The Windows counterpart of build-driver.sh, for developers: users are
#  to get a ready-made package. Modeled on upstream's CI script
#  monado/.gitlab-ci/windows/monado_build.ps1.
#
#  What has run (2026-12-24, Windows 11, Build Tools 2022, PowerShell 5.1):
#    -VcpkgRoot C:\vcpkg -Install         yes, also when started with -File
#    the same with -SteamVRPlugin         yes, from a copy with one line changed
#                                         (it built the tests as well)
#    -PrefixPath                          not yet
#
#  What it does:
#    1. Enters a VS2022 x64 dev shell (auto-detected, or pass -VsInstallPath).
#    2. Fetches the ONNX Runtime 1.32.0 release zip and checks its SHA-256. The
#       build needs only the headers; the DLL is loaded at runtime.
#    3. Configures the Monado fork (monado/): PSVR2, PSSENSE and hand tracking
#       ON, SLAM OFF. The SteamVR plugin is OFF unless -SteamVRPlugin is given.
#       With it come the OpenVR tools the app and its scripts start (tools\vr*.cpp).
#       The builder's own folders are kept out of the programs.
#    4. Builds. -RunTests also builds and runs the tests, -Install installs and
#       puts ONNX Runtime next to monado-service.exe.
#    5. Puts the hand tracking models into
#       %LOCALAPPDATA%\monado\hand-tracking-models, where the driver looks for
#       them: Mercury's two (downloaded, SHA-256 checked) and the repository's
#       models/mediapipe and models/umetrack. -SkipModels leaves this out.
#
#  A failed step stops the script with an error. Only a model that can't be
#  downloaded gives just a warning: the driver works without it.
#
#  Good to know:
#    - Needs the Vulkan SDK, Ninja and CMake. Not CMake 4.5.0-rc1: a fault in it
#      slows ctest so much that two tests fail. 4.5.2 is fine.
#    - tests_joint_estimator is known to fail, on Linux too. With -RunTests the
#      script therefore ends at the tests, before -Install and the models.
#    - Start it from a normal PowerShell window. Windows can give a packaged app
#      a private copy of %LOCALAPPDATA%; the models would land in that copy.
#
#  Where the libraries come from - pick ONE (or both) of:
#    -VcpkgRoot C:\vcpkg        a full vcpkg clone. The feature psvr2-windows in
#                               monado/vcpkg.json brings Ceres and OpenCV, so
#                               nothing has to be installed first.
#    -PrefixPath <dir>          a folder with include/ and lib/ that has them
#                               already. They must be built with MSVC: libraries
#                               built with MinGW can't be linked here.
#  Without OpenCV the configure step fails, as hand tracking is switched on.
#
#  Examples:
#    .\build-driver.ps1 -VcpkgRoot C:\vcpkg -Install
#    .\build-driver.ps1 -VcpkgRoot C:\vcpkg -SteamVRPlugin -Install
#    .\build-driver.ps1 -VcpkgRoot C:\vcpkg -RunTests
# =============================================================================

#Requires -Version 5.1

[CmdletBinding()]
param (
    # Repo root (contains monado/, models/, windows/). Default: parent of this script.
    [string] $SourceDir = "",

    # Build tree. Default: <repo>\build-win
    [string] $BuildDir = "",

    # Install prefix. Default: <repo>\install-win
    [string] $InstallDir = "",

    # Full vcpkg clone (manifest mode) or exported vcpkg install tree.
    [string] $VcpkgRoot = "",

    # -VcpkgRoot points at an EXPORTED vcpkg install tree (no vcpkg tool/port
    # files): also pass -DVCPKG_MANIFEST_MODE=OFF (winbuild.html's guidance for
    # exported dependencies).
    [switch] $VcpkgExported,

    # build_tools-style prefix root (include/, lib/). Optional; see header.
    [string] $PrefixPath = "",

    # VS2022 install path. Default: auto-detect via vswhere.
    [string] $VsInstallPath = "",

    # Where the ORT zip is downloaded/extracted. Default: <repo>\build-win\ort
    [string] $OrtCacheDir = "",

    # Ninja job count for the build step. 0 = Ninja default (all cores).
    [int] $Jobs = 0,

    [switch] $SkipOrt,        # skip the ONNX Runtime fetch (headers already in -PrefixPath)
    [switch] $SkipModels,     # skip hand-tracking model deployment
    [switch] $RunTests,       # -DBUILD_TESTING=ON + run the test target after build
    [switch] $Install,        # run the install target after build
    [switch] $SteamVRPlugin   # also build the SteamVR plugin, the hand renderer and the eye
                              # calibration (windows\steamvr-plugin.md; install folder there)
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest is painfully slow with progress on
$env:PYTHONUTF8 = 1                        # Monado's CMake guards a non-WindowsApps Python (monado/CMakeLists.txt:87-93);
                                           # monado_build.ps1 sets the same.

# Not in param(): PowerShell 5.1 leaves $PSScriptRoot empty there when the script is started with -File.
if ($SourceDir -eq "")     { $SourceDir  = Split-Path -Parent $PSScriptRoot }
if ($BuildDir -eq "")      { $BuildDir   = Join-Path $SourceDir "build-win" }
if ($InstallDir -eq "")    { $InstallDir = Join-Path $SourceDir "install-win" }
if ($OrtCacheDir -eq "")   { $OrtCacheDir = Join-Path $BuildDir "ort" }

$MonadoSrc = Join-Path $SourceDir "monado"
if (-not (Test-Path (Join-Path $MonadoSrc "CMakeLists.txt"))) {
    throw "Monado source not found at $MonadoSrc — pass -SourceDir <repo root>."
}

# ----------------------------------------------------------------------------
# 1. VS2022 dev shell (pattern: monado_build.ps1:54-72 — vswhere detection is
#    the user-machine-friendly variant of CI's hardcoded C:\BuildTools).
# ----------------------------------------------------------------------------
function Enter-VsDevShellAuto {
    param([string] $Preferred = "")

    if ($Preferred -ne "") {
        $vsPath = $Preferred
    } else {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
        if (-not (Test-Path $vswhere)) {
            throw "vswhere.exe not found at $vswhere — pass -VsInstallPath <VS2022 install dir>."
        }
        # Latest VS2022 with the MSVC toolset.
        $vsPath = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -property installationPath
        if (-not $vsPath) {
            throw "No VS2022 with the MSVC x64 toolset found — install it (winbuild.html lists the requirements) or pass -VsInstallPath."
        }
    }

    Write-Host "== Entering VS dev shell: $vsPath"
    Import-Module (Join-Path $vsPath "Common7\Tools\Microsoft.VisualStudio.DevShell.dll")
    Enter-VsDevShell -VsInstallPath $vsPath -SkipAutomaticLocation `
        -DevCmdArguments '-arch=x64 -no_logo -host_arch=amd64'
}

# ----------------------------------------------------------------------------
# 2. ONNX Runtime — release zip, SHA-256 pinned (install-recolor.sh convention:
#    every download is version-pinned + hash-checked; install-recolor.sh:23-25
#    pins the Linux 1.32.0 tarball, build_tools/MANIFEST.md pins this Windows
#    zip at the same version).
#
#    Build-time need is HEADERS ONLY: FindONNXRuntime.cmake is headers-only and
#    aux_onnx LoadLibrary's onnxruntime.dll at runtime (monado/cmake/
#    FindONNXRuntime.cmake; onnx_wrapper.cpp's Windows branch). The zip's
#    lib/ tree (onnxruntime.dll + .lib) is kept for runtime placement —
#    see deploy-layout.md.
# ----------------------------------------------------------------------------
$ORT_VERSION = "1.32.0"
$ORT_URL = "https://github.com/microsoft/onnxruntime/releases/download/v$ORT_VERSION/onnxruntime-win-x64-$ORT_VERSION.zip"
$ORT_SHA256 = "aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127"  # build_tools/MANIFEST.md

function Get-OnnxRuntime {
    param([string] $CacheDir, [string] $Version)

    $zipPath = Join-Path $CacheDir "onnxruntime-win-x64-$Version.zip"
    # The zip ships a top-level onnxruntime-win-x64-<ver>/ folder (verified
    # against the copy in build_tools/src/, 2026-12-23): headers FLAT under
    # include/, binaries under lib/.
    $root = Join-Path $CacheDir "onnxruntime-win-x64-$Version"
    $headerProbe = Join-Path $root "include\onnxruntime_cxx_api.h"

    if (Test-Path $headerProbe) {
        Write-Host "== ONNX Runtime $Version already extracted at $root — skipping download"
        return $root
    }

    New-Item -ItemType Directory -Force -Path $CacheDir | Out-Null

    if (-not (Test-Path $zipPath)) {
        Write-Host "== Downloading ONNX Runtime $Version (Windows x64) ..."
        # TLS 1.2 explicitly for Windows PowerShell 5.1's default.
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -Uri $ORT_URL -OutFile $zipPath -UseBasicParsing
    } else {
        Write-Host "== Using cached $zipPath"
    }

    Write-Host "== Verifying SHA-256"
    $hash = (Get-FileHash -Algorithm SHA256 -Path $zipPath).Hash
    if ($hash -ne $ORT_SHA256) {
        Remove-Item $zipPath -Force   # a damaged/tampered download must not be reused
        throw "onnxruntime-win-x64-$Version.zip SHA-256 mismatch:`n  got      $hash`n  expected $ORT_SHA256`n(refusing to continue — re-run to re-download)."
    }

    Write-Host "== Extracting to $CacheDir"
    Expand-Archive -Path $zipPath -DestinationPath $CacheDir -Force

    if (-not (Test-Path $headerProbe)) {
        throw "Extraction produced an unexpected layout: $headerProbe missing (zip layout changed upstream? MANIFEST.md finding 9 documents the 1.32.0 layout)."
    }
    return $root
}

# ----------------------------------------------------------------------------
# 3. Hand-tracking models — port of build-driver.sh:442-473 (the HAND_TRACKING
#    block): Mercury's two models, SHA-256-pinned, two mirror URLs, checked by
#    hash so it doesn't matter which answers; NOT in this repository (neither
#    place states a license for them). Deployment target is the driver's
#    Windows model dir: %LOCALAPPDATA%\monado\hand-tracking-models
#    (u_file.c Windows branch; the Linux side uses $XDG_DATA_HOME equivalent).
# ----------------------------------------------------------------------------
$MODEL_BASE_URLS = @(
    "https://gitlab.freedesktop.org/monado/utilities/hand-tracking-models/-/raw/master",
    "https://github.com/moshimeow/mercury_steamvr_driver/raw/e3948ace94a9f2cbd949adf50ffcc082002337cc/src/steamvr_driver/mercury/resources/internal/hand-tracking-models"
)
# name + SHA-256, same pins as build-driver.sh:452-453
$MERCURY_MODELS = @(
    @{ Name = "grayscale_detection_160x160.onnx";
       Sha256 = "1f1a039a266e13dc186bb884430ebd9c8216bdda680ab08a533d4c671f27ed36" },
    @{ Name = "grayscale_keypoint_jan18.onnx";
       Sha256 = "40c0daa598cedb993b54fff17685231b7465d6db342656c401b01c2029efd1d5" }
)

function Install-HandTrackingModels {
    param([string] $RepoDir)

    $modelsDir = Join-Path $env:LOCALAPPDATA "monado\hand-tracking-models"
    New-Item -ItemType Directory -Force -Path $modelsDir | Out-Null
    Write-Host "== Hand-tracking model dir: $modelsDir"

    # --- Mercury's two models (download, hash-verified; non-fatal on failure —
    # --- the driver works without them, hand tracking just stays off; same
    # --- semantics as build-driver.sh's NOTE).
    foreach ($m in $MERCURY_MODELS) {
        $dest = Join-Path $modelsDir $m.Name
        if ((Test-Path $dest) -and
            ((Get-FileHash -Algorithm SHA256 -Path $dest).Hash -eq $m.Sha256)) {
            Write-Host "  $($m.Name): already present, hash matches — skipping"
            continue
        }
        $got = $false
        foreach ($base in $MODEL_BASE_URLS) {
            $url = "$base/$($m.Name)"
            $tmp = "$dest.part"
            Write-Host "  $($m.Name): trying $base"
            try {
                Invoke-WebRequest -Uri $url -OutFile $tmp -UseBasicParsing
                if ((Get-FileHash -Algorithm SHA256 -Path $tmp).Hash -eq $m.Sha256) {
                    Move-Item -Force $tmp $dest
                    Write-Host "  $($m.Name): downloaded and verified"
                    $got = $true
                    break
                }
                Remove-Item $tmp -Force -ErrorAction SilentlyContinue
                Write-Host "  $($m.Name): not from $base (hash mismatch)"
            } catch {
                Remove-Item $tmp -Force -ErrorAction SilentlyContinue
                Write-Host "  $($m.Name): download from $base failed: $($_.Exception.Message)"
            }
        }
        if (-not $got) {
            Write-Warning "Couldn't fetch hand tracking model $($m.Name): the driver works, but hand tracking stays off until it's there. Re-run when the network or those servers are back."
        }
    }

    # --- MediaPipe's hand models (in this repo, models/mediapipe; see its NOTICE).
    $mediapipe = Join-Path $RepoDir "models\mediapipe"
    if (Test-Path $mediapipe) {
        Copy-Item -Force (Join-Path $mediapipe "*.onnx") $modelsDir
        Write-Host "  MediaPipe hand models copied into $modelsDir"
    }

    # --- UmeTrack's (models/umetrack; CC BY-NC 4.0, see its NOTICE): with all of
    # --- them there the driver follows hands with UmeTrack, without any setting.
    $umetrack = Join-Path $RepoDir "models\umetrack"
    if (Test-Path $umetrack) {
        Copy-Item -Force (Join-Path $umetrack "*.onnx") $modelsDir
        Write-Host "  UmeTrack hand models copied into ${modelsDir}: hand tracking uses UmeTrack"
    } else {
        Write-Warning "models/umetrack not found under $RepoDir — hand tracking works without UmeTrack, less precisely."
    }
}

# =============================================================================
#  MAIN
# =============================================================================

Enter-VsDevShellAuto -Preferred $VsInstallPath

# --- ONNX Runtime (headers for configure; DLL placement is a deploy concern) ---
$ortRoot = $null
if (-not $SkipOrt) {
    $ortRoot = Get-OnnxRuntime -CacheDir $OrtCacheDir -Version $ORT_VERSION
}

# --- Configure ----------------------------------------------------------------
# Flag set = supplement §6.5 step 3 (the proven CI recipe + the fork's driver
# flags). Every flag's purpose:
$cmakeArgs = @(
    "-S", $MonadoSrc,
    "-B", $BuildDir,
    "-G", "Ninja",                                   # winbuild.html recommends Ninja (bundled with VS)
    "-DCMAKE_BUILD_TYPE=RelWithDebInfo",             # CI's config (monado_build.ps1)
    "-DCMAKE_INSTALL_PREFIX=$InstallDir",
    "-DCMAKE_COMPILE_WARNING_AS_ERROR=OFF",          # CI sets ON; the fork's driver has known MSVC friction (plan R3) — don't fail the build on warnings yet

    # --- dependencies: vcpkg toolchain and/or build_tools-style prefix ---
    # (either, both, or neither = plain system find_package)
    # vcpkg manifest mode: vcpkg.json drives dependency install (winbuild.html).
    "-DXRT_FEATURE_STEAMVR_PLUGIN=OFF",              # -SteamVRPlugin turns it on, below
    "-DXRT_FEATURE_SLAM=OFF",                        # tracking-first path (supplement §6.5 step 3 recipe)
    "-DXRT_BUILD_DRIVER_PSVR2=ON",                   # the headset driver (gate opened for Windows by T2's
                                                     # disjunction, monado/CMakeLists.txt:383,385)
    "-DXRT_BUILD_DRIVER_PSSENSE=ON",                 # the Sense controller driver (same gate, :385)
    # ---------------------------------------------------------------------
    # HAND TRACKING (Phase 7) — FLAG CONFIRMED against task-14-report.md
    # (2026-12-23; T14 provisioned OpenCV 5.1.0 and proved the gate chain in a
    # scratch configure: XRT_HAVE_OPENCV -> XRT_MODULE_MERCURY_HANDTRACKING
    # -> XRT_BUILD_DRIVER_HANDTRACKING all resolved ON; CMakeLists.txt:293,374).
    # On Windows, OpenCV discovery via vcpkg (or -PrefixPath) must succeed for
    # this flag to configure. NOTE: if OpenCV discovery FAILS, this explicit
    # =ON hard-fails the configure (OptionWithDeps.cmake:127-132: an explicitly
    # requested option whose deps are unmet is FATAL_ERROR, not a silent
    # degrade). -VcpkgRoot brings OpenCV (psvr2-windows feature, below); an
    # exported tree or a prefix has to contain it.
    # ---------------------------------------------------------------------
    "-DXRT_BUILD_DRIVER_HANDTRACKING=ON",            # confirmed vs task-14-report.md (T14)
    "-DXRT_FEATURE_SERVICE=ON",                      # out-of-process monado-service.exe (winbuild.html)
    "-DXRT_FEATURE_OPENXR=ON",                       # the OpenXR runtime DLL + manifest
    # HIGHGUI=OFF is a supported provisioning choice (supplement §6.2/§6.5):
    # source-verified 2026-12-23 — t_calibration.cpp's putText call comes from
    # imgproc (built in both configs); the highgui-gated sources are only the
    # t_debug_hsv_* trio (tracking/CMakeLists.txt:47-50), and t_calibration.cpp
    # :1346-1361 has an explicit #ifdef XRT_OPENCV_HIGHGUI OFF path with a
    # warning fallback. Set ON only if you want the HSV debug windows.
    "-DXRT_OPENCV_HIGHGUI=OFF",
    $(if ($RunTests) { "-DBUILD_TESTING=ON" } else { "-DBUILD_TESTING=OFF" })  # -RunTests runs the test target after build
)

if ($SteamVRPlugin) {
    $cmakeArgs = $cmakeArgs | Where-Object { $_ -notlike "*XRT_FEATURE_STEAMVR_PLUGIN=OFF*" }
    $cmakeArgs += "-DXRT_FEATURE_STEAMVR_PLUGIN=ON"
    Write-Host "== SteamVR plugin: ON (Phase 10)"
}

if ($VcpkgRoot -ne "") {
    $toolchain = Join-Path $VcpkgRoot "scripts\buildsystems\vcpkg.cmake"
    if (-not (Test-Path $toolchain)) {
        throw "vcpkg toolchain not found at $toolchain — pass -VcpkgRoot <vcpkg dir>."
    }
    $cmakeArgs += @(
        "-DCMAKE_TOOLCHAIN_FILE=$toolchain",
        # CI mechanism: app-local-deploy vcpkg runtime DLLs next to the exes
        # (supplement §6.2; monado_build.ps1 passes the same). Not onnxruntime.dll,
        # which nothing links to: the install step below copies that.
        "-DX_VCPKG_APPLOCAL_DEPS_INSTALL=ON"
    )
    if ($VcpkgExported) {
        # Exported vcpkg trees have no vcpkg tool/port files -> manifest mode
        # must be off (winbuild.html: "exported" dependencies section).
        $cmakeArgs += "-DVCPKG_MANIFEST_MODE=OFF"
    } else {
        # ceres and opencv, on top of the manifest's default features.
        $cmakeArgs += "-DVCPKG_MANIFEST_FEATURES=psvr2-windows"
    }
}

if ($PrefixPath -ne "") {
    if (-not (Test-Path $PrefixPath)) {
        throw "-PrefixPath points at a missing directory: $PrefixPath"
    }
    $cmakeArgs += "-DCMAKE_PREFIX_PATH=$PrefixPath"
}

if ($ortRoot -ne $null) {
    # FindONNXRuntime's WIN32 branch searches ONNXRuntime_ROOT_DIR with
    # include/... suffixes; the zip's flat include/ layout matches
    # (monado/cmake/FindONNXRuntime.cmake; MANIFEST.md finding 9). Finding the
    # lib/ tree also defines XRT_ONNXRUNTIME_LIBDIR — the runtime loader's
    # second-chance path (onnx_wrapper.cpp Windows branch).
    $cmakeArgs += "-DONNXRuntime_ROOT_DIR=$ortRoot"
}

# The builder's folders out of what is built: __FILE__ (log lines, asserts) starts at the source or build folder, and a
# program names its .pdb without a path. Read by CMake at the first configure of a build folder.
$trim = @("$MonadoSrc\", "$BuildDir\") | ForEach-Object { '/d1trimfile:"' + $_.Replace('/', '\') + '\"' }
$env:CFLAGS = (@($env:CFLAGS) + $trim) -join ' '
$env:CXXFLAGS = (@($env:CXXFLAGS) + $trim) -join ' '
$env:LDFLAGS = (@($env:LDFLAGS) + '/PDBALTPATH:%_PDB%') -join ' '

Write-Host "== Configure: $MonadoSrc -> $BuildDir"
& cmake @cmakeArgs
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed (exit $LASTEXITCODE)" }

# --- Build -------------------------------------------------------------------
Write-Host "== Build"
$buildArgs = @("--build", $BuildDir)
if ($Jobs -gt 0) { $buildArgs += @("--", "-j$Jobs") }
& cmake @buildArgs
if ($LASTEXITCODE -ne 0) { throw "cmake build failed (exit $LASTEXITCODE)" }

# --- The OpenVR tools ----------------------------------------------------------
# As in build-driver.sh, for the app and its scripts. They find SteamVR's openvr_api.dll themselves (tools\vr_windows.hpp).
# /MT: Microsoft's C++ libraries in them, as there are none beside them in kit\tools.
$vrTools = 'vrlaunch', 'vrframetiming', 'vrposelog', 'vrposeprobe', 'vrhandlog'
$vrToolsDir = Join-Path $BuildDir 'tools'
if ($SteamVRPlugin) {
    Write-Host "== OpenVR tools"
    New-Item -ItemType Directory -Force -Path $vrToolsDir | Out-Null
    $xrt = Join-Path $MonadoSrc 'src\xrt'
    $external = Join-Path $MonadoSrc 'src\external'
    $clArgs = @('/nologo', '/O2', '/MT', '/utf-8', '/DNOMINMAX', '/D_CRT_SECURE_NO_WARNINGS', '/DCJSON_HIDE_SYMBOLS') +
        @("$xrt\include", "$xrt\auxiliary", "$xrt\auxiliary\os\msvc_windows", "$xrt\state_trackers\steamvr_psvr2",
            "$external\openvr_includes", "$external\cjson" | ForEach-Object { "/I$_" })
    & cl @clArgs /c "$external\cjson\cjson\cJSON.c" "/Fo$vrToolsDir\cJSON.obj"
    if ($LASTEXITCODE -ne 0) { throw "cJSON.c, for the OpenVR tools: cl failed (exit $LASTEXITCODE)" }
    foreach ($t in $vrTools) {
        & cl @clArgs /std:c++17 /EHsc (Join-Path $SourceDir "tools\$t.cpp") "$vrToolsDir\cJSON.obj" "/Fo$vrToolsDir\$t.obj" "/Fe$vrToolsDir\$t.exe" winmm.lib
        if ($LASTEXITCODE -ne 0) { throw "tools\$t.cpp: cl failed (exit $LASTEXITCODE)" }
    }
}

# --- Test (optional) ----------------------------------------------------------
if ($RunTests) {
    Write-Host "== Tests"
    & cmake --build $BuildDir --target test
    if ($LASTEXITCODE -ne 0) { throw "test target failed (exit $LASTEXITCODE)" }
}

# --- Install (optional) -------------------------------------------------------
if ($Install) {
    Write-Host "== Install -> $InstallDir"
    & cmake --build $BuildDir --target install
    if ($LASTEXITCODE -ne 0) { throw "install target failed (exit $LASTEXITCODE)" }

    # Next to monado-service.exe (deploy-layout.md): Windows looks there first, and
    # otherwise loads the older onnxruntime.dll it has in System32 itself.
    if ($null -ne $ortRoot) {
        Copy-Item -Force (Join-Path $ortRoot "lib\onnxruntime.dll") (Join-Path $InstallDir "bin")
        Copy-Item -Force (Join-Path $ortRoot "lib\onnxruntime_providers_shared.dll") (Join-Path $InstallDir "bin")
        Write-Host "  ONNX Runtime $ORT_VERSION copied into $InstallDir\bin"
    } else {
        Write-Warning "-SkipOrt: put onnxruntime.dll $ORT_VERSION into $InstallDir\bin yourself, or hand tracking may load an older one from System32."
    }

    # The app changes the render size of a running monado-service with it.
    if (-not (Test-Path -LiteralPath (Join-Path $InstallDir 'bin\monado-ctl.exe'))) { throw "the install folder $InstallDir has no bin\monado-ctl.exe" }

    # The app shows the headset's display to Windows with it, on NVIDIA cards.
    if (-not (Test-Path -LiteralPath (Join-Path $InstallDir 'bin\headset-visibility.exe'))) { throw "the install folder $InstallDir has no bin\headset-visibility.exe" }

    if ($SteamVRPlugin) {
        $kitTools = Join-Path $InstallDir 'kit\tools'
        New-Item -ItemType Directory -Force -Path $kitTools | Out-Null
        foreach ($t in $vrTools) { Copy-Item -Force -LiteralPath "$vrToolsDir\$t.exe" -Destination $kitTools }

        # What launch-steamvr.ps1, the app and package.ps1 look for. The build puts ONNX Runtime beside the plugin itself.
        $need = 'bin\psvr2-hand-view.exe', 'bin\psvr2-eye-calibration.exe', 'steamvr-monado-psvr2\driver.vrdrivermanifest',
            'steamvr-monado-psvr2\resources\driver.vrresources', 'steamvr-monado-psvr2\bin\win64\driver_monado_psvr2.dll'
        $need += $vrTools | ForEach-Object { "kit\tools\$_.exe" }
        if ($null -ne $ortRoot) { $need += 'steamvr-monado-psvr2\bin\win64\onnxruntime.dll' }
        $missing = @($need | Where-Object { -not (Test-Path -LiteralPath (Join-Path $InstallDir $_)) })
        if ($missing.Count) { throw "the install folder $InstallDir has no $($missing -join ', ')" }
        Write-Host "  SteamVR plugin: $InstallDir\steamvr-monado-psvr2 (not registered with SteamVR: launch-steamvr.ps1 does that)"
    }
}

# --- Models (optional) --------------------------------------------------------
if (-not $SkipModels) {
    Install-HandTrackingModels -RepoDir $SourceDir
}

# --- Done ---------------------------------------------------------------------
Write-Host ""
Write-Host "== Build finished. Next steps:"
Write-Host "   - Runtime activation:  windows\setup-openxr.md  (XR_RUNTIME_JSON first)"
Write-Host "   - Deployment layout:   windows\deploy-layout.md (which DLLs go where)"
Write-Host "   - Headset binding:     windows\winusb-binding.md (before real hardware)"
Write-Host "   - Smoke test:          run monado-service.exe with no headset attached"
Write-Host "                          (plan §I Phase 3: 'service up, no devices')."
