# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of launch-steamvr.sh: SteamVR on our PS VR2 driver (driver_monado_psvr2) for one session.
#
#   launch-steamvr.ps1            launch, wait until SteamVR exits, put its configuration back, summarize the logs
#   launch-steamvr.ps1 -Restore   only put SteamVR's configuration back (if a previous run was killed)
#
# What it does:
#   1. Registers our plugin with SteamVR and switches the other external drivers (Sony's PlayStation VR2 App) off for the
#      session, as only one program can use the headset (openvr_paths.ps1). What it changed is taken back afterwards, also
#      when this script is killed: a second, hidden PowerShell waits for that (logs\restore-*.log). After a power cut or a
#      log-off the next start does it, or -Restore. Copies of both files as they were: logs\*.backup-<time>, with one of the
#      room setup, which no script puts back.
#   2. Starts SteamVR through Steam; with recordings or debug logs directly, so they get this script's settings.
#   3. When SteamVR has ended, however that happened (its own window, stop-steamvr.ps1, Ctrl+C here), takes the
#      registration back and copies and summarizes the logs. Ctrl+C only closes the SteamVR of this start: one that the
#      player started since, or may have, is left open, and the setup goes back when that closes. If SteamVR can't be
#      ended, a second Ctrl+C leaves this script; the hidden PowerShell then does the rest.
#
# Settings are environment variables, the same as on Linux: windows\app-scripts.md lists each and what it does here.
# Exit code: 0 fine, 1 something went wrong (the last line, "[!!]", says what), 3 only for -Restore: SteamVR still runs, or
# another start of this script does. The driver runs inside SteamVR's vrserver, so don't run monado-service at the same time.

#Requires -Version 5.1
param ([switch] $Restore)
$common = @("$PSScriptRoot\driverkit-common.ps1", "$PSScriptRoot\tools\driverkit-common.ps1") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $common) { Write-Host '  [!!] driverkit-common.ps1 is missing next to this script: install DriverKit again'; exit 1 }
. $common
function Fail([string] $Why) { Say "  [!!] $Why"; exit 1 }

$openvr = Find-KitFile 'openvr_paths.ps1'; $stopper = Find-KitFile 'stop-steamvr.ps1'
foreach ($f in @('openvr_paths.ps1', $openvr), @('stop-steamvr.ps1', $stopper), @('send-console.ps1', (Find-KitFile 'send-console.ps1')), @('summarize.ps1', (Find-KitFile 'summarize.ps1'))) {
    if (-not $f[1]) { Fail "$($f[0]) is missing next to this script: install DriverKit again" }
}
$vrpath = & $openvr path
$state = "$vrpath.psvr2-driverkit-session"
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$t0 = Get-Date
$log = Join-Path $DkLogs "steamvr-$stamp.log"

# In an open PowerShell window that goes on after this script, its variables are the window's and a lock stays held: both are
# given back in the "finally" at the end of this file, on every way out. (What is between isn't indented for it.)
$callers = [Environment]::GetEnvironmentVariables()
$lock = $null
# Frees the lock, then says that this script did so itself: a stop-steamvr.ps1 may wait for it.
function Exit-Start {
    if (-not $script:lock) { return }
    $script:lock.Dispose(); $script:lock = $null
    try { $e = [Threading.EventWaitHandle]::OpenExisting((Get-EndedName $state)); $null = $e.Set(); $e.Dispose() } catch { Write-Verbose "$_" } # (nobody waits)
}
try {

# One DriverKit start at a time, from here until SteamVR's setup is back: two would undo each other's changes.
if (Test-Path -LiteralPath (Split-Path $vrpath)) {
    try { $lock = Enter-Lock "$state.running" 3 } catch { Say "  [!!] $($_.Exception.GetBaseException().Message.TrimEnd('.')). Nothing was changed: DriverKit needs write access to that folder"; exit $(if ($Restore) { 2 } else { 1 }) }
    if (-not $lock) { Say "  [!!] DriverKit's SteamVR start is already running, or putting SteamVR's setup back: wait until it has ended"; exit $(if ($Restore) { 3 } else { 1 }) }
}
if ($Restore) { & $openvr end -State $state; exit $LASTEXITCODE }

# When SteamVR is closed, disconnect the Sense controllers over Bluetooth so they don't stay on, as Sony's driver does when
# the host drops them. CONTROLLERS_OFF=0 leaves them connected.
function Disconnect-Controllers {
    if ((Get-Var 'CONTROLLERS_OFF' '1') -ne '1' -or (Test-Running 'vrserver' -AnySession)) { return }
    $null = Get-SonyDevices -Again
    foreach ($c in @(Get-SenseControllers | Where-Object { $_.Link -eq 'Bluetooth' -and $_.Address })) {
        if ($DkTest) { Say "  (test) would disconnect the $($c.Side) Sense controller ($($c.Address))"; continue }
        $e = [DkNative]::Disconnect($c.Address)
        if ($e -eq 0) { Say "Disconnected the $($c.Side) Sense controller ($($c.Address))." }
        elseif ($e -ne 1167) { Say "Couldn't disconnect the $($c.Side) Sense controller ($($c.Address)): Windows error $e." } # 1167: not connected any more
    }
}

#
# Before anything is started or changed.
#
Say '== Pre-flight'
Import-DkNative
$build = Get-DriverFolder
$plugin = Join-Path $build 'steamvr-monado-psvr2'
$driver = 'driver_monado_psvr2'
$dll = Join-Path $plugin "bin\win64\$driver.dll"
$steamvr = & $openvr find-steamvr
$steamRoot = if ($env:STEAM_ROOT) { $env:STEAM_ROOT } elseif ($DkTest) { "$DkTest\Steam" } else {
    $v = (Get-ItemProperty 'HKCU:\SOFTWARE\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if ($v) { [IO.Path]::GetFullPath($v) } else { Join-Path ${env:ProgramFiles(x86)} 'Steam' }
}
$steamExe = Join-Path $steamRoot 'steam.exe'
$steamLogs = & $openvr dir log; if (-not $steamLogs) { $steamLogs = Join-Path $steamRoot 'logs' }

if (-not (Test-Path -LiteralPath "$plugin\driver.vrdrivermanifest")) { Fail "no SteamVR driver in ${plugin}: this DriverKit doesn't have it (yet), or it isn't installed (Driver tab)" }
if (-not (Test-Path -LiteralPath $dll)) { Fail "$driver.dll is missing in ${plugin}: repair the install (Driver tab)" }
$plugin = (Resolve-Path -LiteralPath $plugin).ProviderPath; $dll = (Resolve-Path -LiteralPath $dll).ProviderPath
if (-not $steamvr) { Fail "SteamVR not found: install it in Steam, or set STEAMVR_DIR$(if ($env:STEAMVR_DIR) { " (it is $env:STEAMVR_DIR now)" })" }
if (-not (Test-Path -LiteralPath $vrpath)) { Fail "no OpenVR config at ${vrpath}: run SteamVR once normally first" }
$runs = Get-SteamVRText -Refuse; if ($runs) { Fail $runs }
if (Test-Running 'monado-service') { Fail 'monado-service is running; the SteamVR driver runs Monado itself, stop it first' }
if (Test-Running 'PlayStationVR2App') { Say '  [??] Sony''s PlayStation VR2 App is open: if the headset can''t be opened, close it' }

# Opens the driver in a process of its own, as SteamVR would: a driver (or a library of its) that crashes there would crash
# SteamVR, which then blocks drivers (safe mode).
$cmd = ". '$($common -replace '''', '''''')'; Import-DkNative; [Environment]::Exit([DkNative]::Load('$($dll -replace '''', '''''')'))"
$t = [DkNative]::Start($DkPowerShell, (Join-Arguments @($DkPowerShell, '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-EncodedCommand', [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($cmd)))), (Split-Path $dll), $null, $null)
$code = if ($t.WaitForExit(60000)) { $t.ExitCode } else { $t.Kill(); -1 }
if ($code -eq 0) { Say '  [ok] the driver loads' }
elseif ($code -eq 126) { Fail "a library that $driver.dll needs isn't there: repair the install (Driver tab)" }
elseif ($code -eq 1114) { Fail "the driver fails while it's loaded (Windows error 1114), so SteamVR would have no headset: repair the install (Driver tab)" }
elseif ($code -lt 0) { Fail "the driver crashes when it's loaded ($('0x{0:X8}' -f $code)) and would crash SteamVR, so SteamVR wasn't started: repair the install (Driver tab)" }
else { Say "  [??] the driver couldn't be loaded in a test (Windows error ${code}: $((New-Object ComponentModel.Win32Exception $code).Message))" }
Say "  [ok] driver: $plugin"
Say "  [ok] SteamVR: $steamvr"
if ((Test-Path -LiteralPath $state) -or (Test-Path -LiteralPath "$state.copy")) {
    Say '  [!!] a previous run was killed before it took its changes back; doing that first'
    & $openvr end -State $state
    if ($LASTEXITCODE -ne 0) {
        # (A record that was set aside: that has said it already.)
        if ((Test-Path -LiteralPath $state) -or (Test-Path -LiteralPath "$state.copy")) { $runs = Get-SteamVRText -Refuse; Say "  $(if ($runs) { "$runs, then try again." } else { 'Try again first, with SteamVR closed.' })"; Show-ByHand (Split-Path $vrpath) }
        Fail "the last session's changes to SteamVR's setup couldn't be taken back (see above)"
    }
}
& $openvr check -SteamVR $steamvr
if ($LASTEXITCODE -ne 0) { Fail "SteamVR's registration can't be used (see above)" }
if (Test-Headset) { Say '  [ok] PS VR2 headset on USB' } else { Say '  [??] PS VR2 headset not seen on USB (054c:0cde)' }
if (Test-Running 'steam') { Say '  [ok] Steam is running' } else { Say '  [--] Steam isn''t running: it is started in the background with SteamVR' }
$sense = @(Get-SenseControllers)
if (-not (Test-BluetoothAdapter) -and -not ($sense | Where-Object Link)) { Say '  [??] no Bluetooth adapter: plug one in or turn it on, the Sense controllers need it (hand tracking works without)' }
elseif (-not $sense.Count) { Say '  [??] no PS VR2 Sense controller paired over Bluetooth: pair each once (hold Create + PS until the light flashes, then pair it in the Bluetooth settings)' }
foreach ($c in $sense) {
    if ($c.Link) { Say "  [ok] $($c.Side) Sense controller connected over $($c.Link)" } else { Say "  [??] $($c.Side) Sense controller paired but not connected: press its PS button" }
}

#
# Settings into the driver's variables. As launch-steamvr.sh, which explains each.
#
function Test-On([string] $Name, [string] $Default = '0') { return (Get-Var $Name $Default) -eq '1' }
# Whether a setting is on, decided as the driver does: the environment (DriverKit's switch), else its settings file.
function Test-Setting([string] $Variable, [string] $Key) {
    $v = [Environment]::GetEnvironmentVariable($Variable)
    if ($v) { return $(if ($Key -eq 'THEATER_GAMEPAD') { $v -ne '0' } else { $v -match '^[1yYtT]' }) }
    return (Get-EnvFileValue (Join-Path $DkConfig 'settings.conf') $Key) -eq '1'
}
New-Item -ItemType Directory -Force $DkLogs | Out-Null
$level = Get-Var 'LOG_LEVEL' 'info'
if (Test-On 'RECORD_HANDS') {
    $s = Get-Var 'RECORD_HANDS_SECONDS' '150'; $n = 0.0
    if (-not [double]::TryParse($s, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref] $n) -or -not ($n -ge 1 -and $n -le [int]::MaxValue)) { Fail "RECORD_HANDS_SECONDS=$s isn't a number of seconds: nothing started" }
    $s = [int] $n; $need = [Math]::Floor($s / 10) + 5
    $free = try { [Math]::Floor((New-Object IO.DriveInfo ([IO.Path]::GetPathRoot($DkLogs))).AvailableFreeSpace / 1GB) } catch { 0 }
    if ($free -lt $need) { Fail "RECORD_HANDS=1 needs $need GB in $DkLogs for $s s, there are ${free}: nothing started (RECORD_HANDS_SECONDS=60 needs 11)" }
}
Say ''
Say '== Settings'
# Settings the Windows driver can't do yet: said, not silently ignored. (What the user decided to leave out on Windows,
# ASYNC, LINUX_FIXES, WAYVR and Steam's Linux container, isn't taken here at all: windows\app-scripts.md.)
$notYet = 'not available on Windows yet'
if (Test-Setting 'OVRN_THEATER_GAMEPAD' 'THEATER_GAMEPAD') { Say "  [--] Sense controllers as a gamepad for flat games (OVRN_THEATER_GAMEPAD): $notYet" }
if (Test-Setting 'OVRN_DIRECT_MODE' 'DIRECT_MODE') { Say "  [--] Direct mode (OVRN_DIRECT_MODE): $notYet, SteamVR's compositor drives the display" }
if (Test-Setting 'RECOLOR_CAMERA' 'RECOLOR') { Say "  [--] Recolor camera (RECOLOR_CAMERA): $notYet, the picture stays black and white" }
if (Test-On 'BASALT') { Say "  [--] Basalt referee (BASALT): $notYet, the driver runs without it" }

$refresh = Get-Var 'REFRESH' '90'
if ($refresh -notin '90', '120') { Say "  [!!] REFRESH=$refresh not supported (90 or 120), using 90"; $env:PSVR2_REFRESH_HZ = '89.91' }
elseif (-not $env:PSVR2_REFRESH_HZ) { $env:PSVR2_REFRESH_HZ = if ($refresh -eq '120') { '119.88' } else { '89.91' } }
$hz = 0.0
if (-not [double]::TryParse($env:PSVR2_REFRESH_HZ, [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref] $hz)) { $env:PSVR2_REFRESH_HZ = '89.91' }
Say "  refresh: $env:PSVR2_REFRESH_HZ Hz (REFRESH=90|120)"
if ($env:PLAY_AREA) { $env:OVRD_PLAY_AREA_SIZE = $env:PLAY_AREA; Say "  PLAY_AREA=$env:PLAY_AREA m" }
if ($env:SCALE) { $env:XRT_COMPOSITOR_SCALE_PERCENTAGE = $env:SCALE; Say "  SCALE=$env:SCALE%: per-eye render size" }
if ($env:SONY_PROPS) { $env:OVRN_SONY_PROPS = $env:SONY_PROPS; Say "  SONY_PROPS=${env:SONY_PROPS}: Sony's display properties reported" }
if (Test-On 'ROOM_SETUP') { $env:OVRD_PLAY_AREA_SIZE = '0'; Say '  ROOM_SETUP=1: Room Setup opens once SteamVR is up' }
if (Test-On 'ROOM_FORGET') {
    $f = Join-Path $DkLocal 'monado\ovrd_room.json'
    if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f }
    Say '  ROOM_FORGET=1: deleted the saved room anchor'
}
if ($env:COLOR_CORRECTION) { $env:PSVR2_COLOR_CORRECTION = $env:COLOR_CORRECTION; Say "  COLOR_CORRECTION=${env:COLOR_CORRECTION}: colour correction at $env:COLOR_CORRECTION%" }
if (Test-On 'RECORD_SLAM') { $env:PSVR2_RECORD_SLAM_RAW = "$DkLogs\slamraw-$stamp.pv2c"; Say "  RECORD_SLAM=1: raw SLAM records to $env:PSVR2_RECORD_SLAM_RAW" }
if (Test-On 'RECORD_RELOC') {
    $env:PSVR2_RECORD_RELOC = "$DkLogs\reloc-$stamp.pv2c"; $env:OVRN_PLAYSPACE_TRACE = '1'
    Say "  RECORD_RELOC=1: RelocPre transfers to $env:PSVR2_RECORD_RELOC, head poses in the driver's log"
}
# Also with a file named record-room in the logs: an ordinary start from the app then records it.
if (Test-Path -LiteralPath "$DkLogs\record-room") { $env:RECORD_ROOM = '1' }
if (Test-On 'RECORD_ROOM') {
    $env:PSVR2_RECORD_ROOM = "$DkLogs\room-$stamp.pv2r"
    Say "  RECORD_ROOM=1: one minute of the room pictures, tracking state and motion sensors to $env:PSVR2_RECORD_ROOM (about 130 MB)"
}
if (Test-On 'HAND_TRACKING') { $env:PSVR2_HAND_TRACKING = '1'; Say '  HAND_TRACKING=1: bottom camera hand tracking on (Sense controllers off to use hands)' }
if ((Get-Var 'MEDIAPIPE_HANDS' '1') -eq '0') { $env:MERCURY_MEDIAPIPE = '0'; $env:MERCURY_MEDIAPIPE_GESTURES = '0'; Say '  MEDIAPIPE_HANDS=0: Mercury''s own finger model and joint gestures' }
if (Test-On 'GESTURE_DEBUG') { $env:OVRN_GESTURE_DEBUG = '1' }
if (Test-On 'RECORD_CAMERA') {
    $env:PSVR2_RECORD_CAMERA = Get-Var 'PSVR2_RECORD_CAMERA' "$DkLogs\camera-$stamp.pv2c"; $env:PSVR2_RECORD_CAMERA_HZ = Get-Var 'RECORD_CAMERA_HZ' '30'
    Say "  RECORD_CAMERA=1: camera transfers to $env:PSVR2_RECORD_CAMERA at up to $env:PSVR2_RECORD_CAMERA_HZ/s"
}
if (Test-On 'RECORD_HANDS') {
    $env:PSVR2_RECORD_CAMERA = "$DkLogs\hands-$stamp.pv2c"; $env:PSVR2_RECORD_CAMERA_HZ = '0'; $env:PSVR2_RECORD_CAMERA_SECONDS = "$s"
    $env:PSVR2_RECORD_HT_FRAMES = "$DkLogs\hands-$stamp.frames.csv"
    Say "  RECORD_HANDS=1: all four cameras for $s s from when the headset is on and hands are tracked (or until the drive can't keep up), to $env:PSVR2_RECORD_CAMERA"
}
if (Test-On 'RECORD_IMAGES') { $env:PSVR2_RECORD_IMAGES = "$DkLogs\images-$stamp"; New-Item -ItemType Directory -Force $env:PSVR2_RECORD_IMAGES | Out-Null; Say "  RECORD_IMAGES=1: camera images to $env:PSVR2_RECORD_IMAGES" }
foreach ($n in 'XRT_LOG', 'PSVR2_LOG', 'PSSENSE_LOG', 'CONSTELLATION_TRACKER_LOG', 'T_LED_SYNC_REFINEMENT_LOG') { Set-Var $n $level }
$env:T_CONSTELLATION_SENSOR_FUSION_LOG = Get-Var 'FUSION_LOG' $level
Say "  log level: $level (LOG_LEVEL=debug for the full debug logs)"
if (Test-On 'RECORD_DATASET') { $env:CONSTELLATION_TRACKER_DATA_RECORDER_OUTPUT = "$DkLogs\dataset-$stamp"; Say "  RECORD_DATASET=1: the tracker's dataset to $env:CONSTELLATION_TRACKER_DATA_RECORDER_OUTPUT" }
$env:PSVR2_POSE_FILTER = Get-Var 'POSE_FILTER' '1'
$record = "$DkLogs\record-$stamp-filter$env:PSVR2_POSE_FILTER.csv"
$env:PSVR2_RECORD_FILE = $null; $env:PSSENSE_RECORD_FILE = $null
if (Test-On 'TRACKING') { $env:PSVR2_RECORD_FILE = $record; $env:PSSENSE_RECORD_FILE = "$DkLogs\sense-$stamp" }
else {
    if (Test-On 'RECORD_DATASET') { $env:PSSENSE_RECORD_FILE = "$DkLogs\sense-$stamp" }
    Say '  TRACKING=0: all recordings and frame logs off'
    if (Test-On 'POSELOG') { $env:PSVR2_RECORD_FILE = $record; Say "  POSELOG=1: headset recording to $record" }
}
if ((Get-Var 'SMOOTH_CORRECTION' '1') -eq '0') { $env:PSVR2_SMOOTH_CORRECTION_MS = '0'; Say '  SMOOTH_CORRECTION=0: earlier correction blend (velocity without the correction''s motion)' }
$framesCsv = "$DkLogs\steamvr-frames-$stamp.csv"; $posesCsv = "$DkLogs\steamvr-vrposes-$stamp.csv"
$wantFrames = (Test-On 'TRACKING') -or (Test-On 'JITTER_CHECK')

# Sony's controller models and icons, from an installed PlayStation VR2 App: a link in our plugin (they're Sony's files:
# linked, not copied). A junction, which needs no administrator.
$sony = $null
foreach ($f in @(@($steamvr, $steamRoot) | ForEach-Object { if ($_ -eq $steamvr) { Split-Path $_ } else { Join-Path $_ 'steamapps\common' } })) {
    $r = Join-Path $f 'PlayStation VR2 App\SteamVR_Plug-In\resources'
    if (Test-Path -LiteralPath $r) { $sony = $r; break }
}
function Add-Link([string] $Link, [string] $Target) {
    $i = Get-Item -LiteralPath $Link -Force -ErrorAction SilentlyContinue
    if ($i) {
        if (-not ($i.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return } # a copy of its own: kept
        if (Test-SamePath @($i.Target)[0] $Target) { return }
        [IO.Directory]::Delete($Link) # only the link
    }
    New-Item -ItemType Directory -Force (Split-Path $Link) | Out-Null
    New-Item -ItemType Junction -Path $Link -Target $Target | Out-Null
}
$sides = 'playstation_vr2_sense_left', 'playstation_vr2_sense_right'
try {
    if ($sony -and (Test-Path -LiteralPath "$sony\rendermodels\$($sides[0])") -and (Test-Path -LiteralPath "$sony\rendermodels\$($sides[1])")) {
        foreach ($n in $sides) { Add-Link "$plugin\resources\rendermodels\$n" "$sony\rendermodels\$n" }
        $env:OVRD_PSSENSE_RENDER_MODELS = '1'
        Say '  linked PS VR2 Sense render models from the PlayStation VR2 App'
    }
    if ($sony -and (Test-Path -LiteralPath "$sony\icons\playstation_vr2_sense_left.svg")) {
        Add-Link "$plugin\resources\icons\playstation_vr2" "$sony\icons"
        $env:OVRD_PSVR2_SONY_ICONS = '1'
        Say '  linked PS VR2 icons from the PlayStation VR2 App'
    }
} catch { Say "  [??] Sony's models and icons not linked ($($_.Exception.Message)): SteamVR shows generic ones" }

# Recordings and debug logs are for this session only: with any of them SteamVR is started directly, with this
# environment. Otherwise through Steam, where the driver finds its settings in driver-settings.env.
$direct = @(foreach ($v in 'RECORD_SLAM', 'RECORD_RELOC', 'RECORD_ROOM', 'RECORD_CAMERA', 'RECORD_HANDS', 'RECORD_IMAGES', 'RECORD_DATASET', 'TRACKING', 'POSELOG', 'JITTER_CHECK', 'GESTURE_DEBUG', 'ROOM_SETUP', 'STEAMVR_DIRECT') { if (Test-On $v) { "$v=1" } })
if ($level -ne 'info') { $direct += "LOG_LEVEL=$level" }
if ($env:FUSION_LOG) { $direct += "FUSION_LOG=$env:FUSION_LOG" }
# The driver writes its log into this folder itself, however SteamVR is started: Windows gives us none of its output.
$env:PSVR2_DRIVER_LOG_DIR = $DkLogs

function Write-KeptSettings {
    $file = Join-Path $DkConfig 'driver-settings.env'
    $lines = @("# Written by DriverKit's SteamVR start (launch-steamvr.ps1) $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'); the SteamVR driver",
        '# reads it at every start, from Steam too. Recordings and debug logs are never in it.')
    $names = [string[]] @([Environment]::GetEnvironmentVariables().Keys); [Array]::Sort($names, [StringComparer]::Ordinal)
    foreach ($n in $names) {
        $v = [Environment]::GetEnvironmentVariable($n)
        if ($n -cnotmatch '^(PSVR2_|PSSENSE_|OVRN_|OVRD_|XRT_|OXR_|T_CONSTELLATION_|T_LED_|CONSTELLATION_|MERCURY_|VIT_|RECOLOR_)[A-Z0-9_]*$') { continue }
        if ($n -cmatch 'RECORD|^PSVR2_TEST_|^OVRN_(PLAYSPACE_TRACE|GESTURE_DEBUG|BACKEND)$') { continue }
        if ($n -cmatch '_LOG$' -and $v -cne 'info') { continue }
        if ($n -cmatch '^(OVRN_CAMERA_MODE|OVRN_CAMERA|OVRN_DIRECT_MODE|OVRN_THEATER_FULL_RATE|OVRN_THEATER_GAMEPAD|PSVR2_HAND_TRACKING|PSVR2_HAND_RATE|PSVR2_HAND_CAMERAS|OVRN_LEGACY_CONTROLLER|OVRN_CAMERA_HALF|OVRN_STEAMVR_INTERNAL|RECOLOR_CAMERA|T_CONSTELLATION_HEAD_CALIB_RECALIBRATE|T_CONSTELLATION_JOINT|T_CONSTELLATION_FOUR_LIGHT_RELOCK|T_CONSTELLATION_FIT_BY_ANGLE|T_CONSTELLATION_FAR_FEW_LIGHT|T_LED_SYNC_STAY_LIT|PSSENSE_HIDDEN_HAND|PSVR2_DRIVER_LOG_DIR)$') { continue }
        $lines += "$n=$v"
    }
    Write-FileText $file ((($lines + "PSVR2_DRIVER_LOG_DIR=$DkLogs") -join "`n") + "`n")
    Say "  driver settings kept in $file (used by starts from Steam too)"
}
if (-not (Test-On 'ROOM_SETUP')) { try { Write-KeptSettings } catch { Say "  [??] couldn't write DriverKit's kept driver settings ($($_.Exception.Message)); a start from Steam uses settings.conf only" } }

# Starts a program that outlives this script, without this script's variables: a Steam started here would hand them on to
# every game.
function Start-Clean([string] $Exe, [string[]] $Arguments) {
    $kept = @{}
    foreach ($n in @([Environment]::GetEnvironmentVariables().Keys)) {
        if ($n -cmatch '^(PSVR2_|PSSENSE_|OVRN_|OVRD_|XRT_|OXR_|T_CONSTELLATION_|T_LED_|CONSTELLATION_|MERCURY_|VIT_|RECOLOR_|XR_|VR_|MONADO_)' -and $n -cnotmatch '^(PSVR2_TEST_|VR_PATHREG_OVERRIDE$)') {
            $kept[$n] = [Environment]::GetEnvironmentVariable($n); Set-Var $n $null
        }
    }
    try { Start-Process -FilePath $Exe -ArgumentList (Join-Arguments $Arguments) -WorkingDirectory (Split-Path $Exe) } finally { foreach ($n in $kept.Keys) { Set-Var $n $kept[$n] } }
}

# Which SteamVR is this start's: the programs' ids (with their start times: Windows uses ids again). Everything of SteamVR that
# comes until vrserver is up is, and every program that comes while one of them runs. Once they are gone, only what one of them
# has started, which Windows knows: SteamVR's restarthelper starts the new SteamVR itself. Any other may be the player's own, and
# that is never closed from here.
$script:ours = @{}; $script:keys = @{} # (the same by id)
$script:pending = $false # is one of ours still to come: from a restarthelper, or a vrstartup?
$script:starting = $false; $script:cameUp = $false; $script:closed = $null; $script:watched = [DateTime]::MinValue
function Get-Key($Process) { return "$($Process.Id) $(try { $Process.StartTime.Ticks } catch { '' })" }
function Get-Ours([string[]] $Names) { Get-Running $Names | Where-Object { $script:ours[(Get-Key $_)] } }
function Test-Child($Process) {
    $id = [DkNative]::Parent($Process.Id); $key = $script:keys[$id]
    if (-not $key) { return $false }
    $now = Get-Process -Id $id -ErrorAction SilentlyContinue
    return -not $now -or (Get-Key $now) -eq $key # (that id can be another program's by now)
}
function Watch-SteamVR {
    $script:watched = [DateTime]::UtcNow
    $now = @(Get-Running $DkSteamVRAll)
    $core = @($now | Where-Object { $_.ProcessName -in $DkSteamVRAny })
    if (-not $core.Count) { return }
    $names = @($core | ForEach-Object { $_.ProcessName })
    if (-not $script:starting -and -not @($core | Where-Object { $script:ours[(Get-Key $_)] }).Count -and -not @($core | Where-Object { Test-Child $_ }).Count) {
        # The player's own. If one of these has got the id that a program of ours had, that id no longer says "ours": not for what
        # it has started either, once it has ended.
        foreach ($p in $now) { if ($script:keys[$p.Id] -and $script:keys[$p.Id] -ne (Get-Key $p)) { $script:keys.Remove($p.Id) } }
        $script:pending = $false; return
    }
    foreach ($p in $now) { $key = Get-Key $p; $script:ours[$key] = $true; $script:keys[$p.Id] = $key }
    if ('vrserver' -in $names) { $script:cameUp = $true }
    $script:pending = 'restarthelper' -in $names -or ('vrstartup' -in $names -and 'vrserver' -notin $names)
}
function Show-Open {
    if ($script:openSaid) { return }
    $script:openSaid = $true
    Say '  The SteamVR that runs now isn''t the one started here, or can''t be told from one that you started yourself: it is left open.'
    Say '  Close it in its own window, or with DriverKit''s Stop button (stop-steamvr.ps1). Until then Sony''s driver stays off.'
}
# Has the session ended? Not while SteamVR restarts, and not while one that the player started since uses its setup.
function Test-Over {
    Watch-SteamVR
    if ($script:stopping) {
        # (One of ours that is there now came after the others were stopped, from a restart.)
        if (-not $script:stuck -and @(Get-Ours $DkSteamVRAny).Count) { Stop-Ours }
        if ($script:stuck -and [DkNative]::Interrupted) { return $true }
        if (-not @(Get-Ours $DkSteamVRAny).Count) {
            # (Looked at again: ours can have come just now.)
            if (Test-Running $DkSteamVRAny) { Watch-SteamVR; if (@(Get-Ours $DkSteamVRAny).Count) { return $false }; if (Test-Running $DkSteamVRAny) { Show-Open; return $true } }
            if (-not $script:pending) { return $true }
        }
    }
    if (Test-Running $DkSteamVRAny) { $script:closed = $null; return $false }
    if (-not $script:closed) { $script:closed = [DateTime]::UtcNow; Say "  SteamVR closed; it may be restarting, so this waits $DkQuiet s" }
    return ([DateTime]::UtcNow - $script:closed).TotalSeconds -ge $DkQuiet
}
# Its window closes SteamVR properly, and comes some seconds after its other programs: for one that has just started, that is
# waited for.
function Wait-Window {
    while ($true) {
        Watch-SteamVR
        if (@(Get-Ours 'vrmonitor').Count) { return }
        if (-not @(Get-Ours 'vrstartup', 'vrserver' | Where-Object { try { ((Get-Date) - $_.StartTime).TotalSeconds -lt 20 } catch { $false } }).Count) { return }
        Start-Sleep -Milliseconds 500
    }
}
function Stop-Ours {
    # (Twice: what it starts while it closes is its own too.)
    foreach ($try in 1, 2) {
        Wait-Window
        $ids = @(if (@(Get-Ours $DkSteamVRAny).Count) { Get-Ours $DkSteamVRAll | ForEach-Object { $_.Id } })
        if (-not $ids.Count) { break } # (without ids it would close any SteamVR)
        $restarts = @(Get-Ours 'restarthelper'); foreach ($h in $restarts) { try { $null = $h.Handle } catch { Write-Verbose "$_" } } # (keeps the exit code)
        & $stopper -Id $ids
        if ($LASTEXITCODE -eq 0) {
            # One that was ended by force (Windows' code for that is -1) starts no SteamVR any more: what comes now isn't ours.
            foreach ($h in $restarts) { $killed = try { $h.HasExited -and $h.ExitCode -eq -1 } catch { $false }; if ($killed) { $script:pending = $false } }
            continue
        }
        Watch-SteamVR
        if (@(Get-Ours $DkSteamVRAny).Count) {
            # From here on only a new Ctrl+C counts, not one pressed while it was tried, nor stop-steamvr.ps1.
            $script:stuck = $true; $script:asked = $true; [DkNative]::Interrupted = $false
            Say '  [!!] SteamVR can''t be ended from here (see above). Give it a moment, or close it yourself; if it hangs for good, restart the PC.'
            Say '       This waits until it has closed, and then puts its setup back.'
            Say '       Or press Ctrl+C again to leave: the setup is then put back in the background once SteamVR has closed.'
            return
        }
    }
    Watch-SteamVR
    if (-not @(Get-Ours $DkSteamVRAny).Count -and (Test-Running $DkSteamVRAny)) { Watch-SteamVR; if (-not @(Get-Ours $DkSteamVRAny).Count) { Show-Open } }
}

# Waits, a little at a time so Ctrl+C is seen: the first one stops SteamVR, and the waits then end by themselves. While SteamVR
# is still being started there is nothing to stop yet, and Steam would start it all the same: then it is only noted.
$script:stopping = $false; $script:noted = $false; $script:stuck = $false; $script:asked = $false; $script:openSaid = $false
# Ctrl+C, or stop-steamvr.ps1 (the app's Stop button), which leaves a SteamVR that is only just coming to this script.
function Test-Stop {
    if (-not $script:asked -and (Test-Held "$state.stop")) { $script:asked = $true; [DkNative]::Interrupted = $true }
    return [DkNative]::Interrupted
}
$script:watch = $null; $script:sonySaid = $false
# Did SteamVR do what the registration asks: our driver in, Sony's out? Its log says, once it is up. Looked at while waiting.
function Test-Loaded {
    $w = $script:watch
    if (-not $w -or [DateTime]::UtcNow -lt $w.Next) { return }
    $w.Next = [DateTime]::UtcNow.AddSeconds(2)
    if ([DateTime]::UtcNow -gt $w.End) { $script:watch = $null; return }
    $lines = @(Get-ServerLog $steamLogs)
    if (-not $script:sonySaid -and @($lines -match 'Loaded server driver playstation_vr2 ').Count) { $script:sonySaid = $true; Say '  [!!] SteamVR loaded Sony''s driver although it is switched off: it and ours can''t both use the headset' }
    if (@($lines -match 'Loaded server driver monado_psvr2 ').Count) { Say '  [ok] SteamVR loaded our driver'; $script:watch = $null; return }
    foreach ($l in @($lines -match '(Not loading|Unable to load) driver monado_psvr2 ')) { Say "  [!!] SteamVR: $($l -replace '^.*? - ')"; $script:watch = $null }
}
function Wait-A([double] $Seconds) {
    $end = [DateTime]::UtcNow.AddSeconds($Seconds)
    do {
        if ((Test-Stop) -and $script:starting) {
            if (-not $script:noted) { $script:noted = $true; Say ''; Say "Interrupted. SteamVR is still being started: it is stopped as soon as it is up (waiting up to $wait s in all)" }
        } elseif ([DkNative]::Interrupted -and -not $script:stopping) {
            $script:stopping = $true; Watch-SteamVR
            # (Between restarthelper and the new SteamVR nothing may run that could be stopped: Test-Over looks after what comes.)
            if ($script:pending -and -not @(Get-Ours $DkSteamVRAny).Count) { Say ''; Say "Interrupted. SteamVR may be restarting: this waits up to $DkQuiet s for it" }
            else { Say ''; Say 'Interrupted, stopping SteamVR...'; Stop-Ours }
        }
        # (More often in a restart: who started a program can only be told while the one that did is known.)
        if ($script:pending -or ([DateTime]::UtcNow - $script:watched).TotalSeconds -ge 1) { Watch-SteamVR }
        Test-Loaded
        $left = ($end - [DateTime]::UtcNow).TotalMilliseconds
        if ($left -gt 0) { Start-Sleep -Milliseconds ([int] [Math]::Min(250, $left)) }
    } while ([DateTime]::UtcNow -lt $end -and -not $script:stopping)
}
function Wait-Compositor([int] $Seconds) {
    for ($i = 0; $i -lt $Seconds -and -not (Test-Running 'vrcompositor') -and -not $script:stopping; $i++) { Wait-A 1 }
    return Test-Running 'vrcompositor'
}

#
# The session.
#
$helpers = @() # @{ Process; Name; How } to end with SteamVR
$vrToolMissing = @()
function Start-VrTool([string] $Name, [string[]] $Arguments, [string] $Err) {
    $exe = Find-KitFile "$Name.exe"
    if (-not $exe) { $script:vrToolMissing += $Name; return }
    # The tools find SteamVR's openvr_api.dll by it.
    $env:STEAMVR_DIR = $steamvr
    $script:helpers += @{ Process = (Start-Quiet $exe $Arguments $null $Err $DkKit); Name = $Name }
}
function Start-Later([string] $Name, [string] $Script, [string[]] $Arguments, [string] $Err) { $script:helpers += @{ Process = (Start-QuietScript $Script $Arguments $null $Err); Name = $Name } }

Say ''
Say '== Registering our driver (the other headset drivers are off for this session)'
[DkNative]::CatchCtrlC()
$session = "$PID-$stamp"
$gameLog = "$DkLogs\steamvr-$stamp-game.txt"; $game = $null
$problem = ''; $restored = 0 # said as the last line, with exit code 1
try {
    & $openvr start -Plugin $plugin -SteamVR $steamvr -State $state -RefreshHz $env:PSVR2_REFRESH_HZ -Session $session -Stamp $stamp
    if ($LASTEXITCODE -ne 0) { $problem = "SteamVR's setup couldn't be changed (see above), so SteamVR wasn't started" }
    elseif (Test-Stop) { Say ''; Say 'Interrupted: SteamVR wasn''t started.' }
    else {
        # If this script is killed (its window closed, Task Manager), this puts SteamVR's configuration back once SteamVR ends.
        Start-Process -FilePath $DkPowerShell -WindowStyle Hidden -ArgumentList (Join-Arguments @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $openvr, 'guard', '-State', $state, '-Session', $session))

        Say ''
        Say '== Starting SteamVR (close SteamVR or press Ctrl+C here when done)'
        Say '   Hold both Sense controllers in front of the headset after it shows up.'
        $wait = 60; $script:starting = $true
        $url = 'steam://rungameid/250820'
        if (-not $direct.Count -and (Test-Path -LiteralPath $steamExe)) {
            if (Test-Running 'steam') { Start-Clean $steamExe @($url); Say '  SteamVR started through Steam (as SteamVR''s own button does)' }
            else { Start-Clean $steamExe @('-silent', $url); $wait = 180; Say '  SteamVR started through Steam (up to 3 minutes while Steam starts)' }
        } else {
            if ($direct.Count) { Say "  SteamVR started directly (not through Steam) for this session's recordings/debug logs: $($direct -join ' ')" }
            else { Say "  [??] Steam not found at ${steamExe}: SteamVR started directly" }
            Start-Process -FilePath "$steamvr\bin\win64\vrstartup.exe" -WorkingDirectory "$steamvr\bin\win64"
        }
        if ($DkTest) { $wait = 15 }
        for ($i = 0; $i -lt $wait -and -not (Test-Running 'vrserver'); $i++) { Wait-A 1 }
        Watch-SteamVR; $script:starting = $false
        if (-not (Test-Running 'vrserver')) {
            if ($script:noted) { $script:stopping = $true; Stop-Ours } # (vrstartup may still be there, with an error)
            $problem = "SteamVR didn't start within $wait s: start it once from Steam to see why (its own log: $steamLogs\vrstartup.txt)"
        } elseif ($script:noted) {
            while (-not (Test-Over)) { Wait-A 1 } # (this stops it)
            Say $(if (Test-Running $DkSteamVRAny) { '  SteamVR still runs.' } else { '  SteamVR exited.' })
        } else {
            Say "  vrserver running (pid $(@(Get-Running 'vrserver')[0].Id))"
            $script:watch = @{ Next = [DateTime]::UtcNow.AddSeconds(3); End = [DateTime]::UtcNow.AddSeconds(120) }
            # 3D hands in SteamVR's dashboard, whenever hand tracking or the gamepad for flat games is on. It waits for the
            # driver's hands and ends with SteamVR. Settings: hand-view.conf in DriverKit's config.
            $view = Get-Var 'HAND_VIEW' $(if ((Test-Setting 'PSVR2_HAND_TRACKING' 'HAND_TRACKING') -or (Test-Setting 'OVRN_THEATER_GAMEPAD' 'THEATER_GAMEPAD')) { '1' } else { '0' })
            $profile_ = if ($view -eq '1') { 'veil' } elseif ($view -cin 'veil', 'shadow', 'glass', 'skin', 'natural', 'clay', 'shell', 'ink') { $view } else { '' }
            if (-not $profile_ -and $view -ne '0') { Say "  [??] HAND_VIEW=${view}: not 1, veil, shadow, glass, skin, natural, clay, shell or ink; no 3D hands" }
            if ($profile_) {
                $exe = Find-In $build 'bin\psvr2-hand-view.exe', 'src\xrt\targets\steamvr_hand_view\psvr2-hand-view.exe'
                if ($exe) {
                    $helpers += @{ Process = (Start-Quiet $exe @('--profile', $profile_) "$DkLogs\hand-view-$stamp.log"); Name = 'psvr2-hand-view' }
                    Say "  3D hands, profile $profile_ (log: $DkLogs\hand-view-$stamp.log)"
                } else { Say "  [??] no 3D hands: psvr2-hand-view.exe isn't in $build" }
            }
            if ($wantFrames) { Say "  tracking: frame timing to $framesCsv"; Start-VrTool 'vrframetiming' @('36000', $framesCsv, $posesCsv) "$DkLogs\steamvr-frames-$stamp-summary.txt" }
            if (Test-On 'POSELOG') {
                # It only connects to a running SteamVR, and ends with 1 while there is none.
                Say "  POSELOG=1: SteamVR's head pose per refresh to $DkLogs\vrposelog-$stamp.csv"
                for ($i = 0; $i -lt 120 -and -not $script:stopping -and (Test-Running 'vrserver'); $i++) {
                    Start-VrTool 'vrposelog' @('36000', "$DkLogs\vrposelog-$stamp.csv") "$DkLogs\vrposelog-$stamp.txt"
                    if ('vrposelog' -in $vrToolMissing) { break }
                    Wait-A 0.75
                    if (-not $helpers[-1].Process.HasExited -or $helpers[-1].Process.ExitCode -ne 1) { break }
                }
            }
            $laterAt = [DateTime]::UtcNow
            $later = [Collections.ArrayList] @()
            if (Test-On 'GESTURE_PROMPTS') { $null = $later.Add(@(20, 'prompts')); Say "  GESTURE_PROMPTS=1: spoken prompts start 20 s after SteamVR; labels to $DkLogs\gesture-labels-$stamp.csv" }
            if (Test-On 'HANDLOG') { $null = $later.Add(@(10, 'vrhandlog')); Say "  HANDLOG=1: headset and hand poses per refresh to $DkLogs\vrhandlog-$stamp.csv" }
            if (Test-On 'JITTER_CHECK') {
                Start-VrTool 'vrposeprobe' @('36000', "$DkLogs\steamvr-probe-$stamp.csv") $null
                $cpu = Find-KitFile 'cpusample.ps1'
                if ($cpu) { Start-Later 'cpusample' $cpu @("$DkLogs\steamvr-cpu-$stamp.csv", (Get-Var 'GAME_PROCESS' 'wwhd'), 'vrserver', 'vrcompositor') "$DkLogs\steamvr-cpu-$stamp-summary.txt" } else { $vrToolMissing += 'cpusample.ps1' }
            }
            if ($env:GAME) {
                $null = Wait-Compositor 60; Wait-A 5
                if (-not $script:stopping) {
                    $frame = Find-KitFile 'run-with-frame-log.ps1'
                    if (((Test-On 'TRACKING') -or (Test-On 'FRAME_LOG')) -and $frame) {
                        Say "  starting $env:GAME with the frame-timing layer (log: $gameLog)"
                        $game = Start-QuietScript $frame @($env:GAME, '-LogDir', $DkLogs) $gameLog
                    } else {
                        if ((Test-On 'TRACKING') -or (Test-On 'FRAME_LOG')) { $vrToolMissing += 'run-with-frame-log.ps1' }
                        Say "  starting $env:GAME (log: $gameLog)"
                        $game = Start-Quiet $env:GAME @() $gameLog
                    }
                }
            }
            if (Test-On 'ROOM_SETUP') {
                $tool = Find-KitFile 'vrlaunch.exe'
                if (-not $tool) { Say '  ROOM_SETUP=1: vrlaunch.exe isn''t in this kit; open Room Setup from SteamVR' }
                elseif (Wait-Compositor 60) {
                    $from = try { (New-Object DkLog "$steamLogs\vrserver.txt").Lines.Count } catch { 0 }
                    Wait-A 5
                    if (-not $script:stopping -and (Test-Running 'vrserver')) {
                        Say '  ROOM_SETUP=1: opening Room Setup'
                        $env:STEAMVR_DIR = $steamvr
                        $p = Start-Quiet $tool @('openvr.tool.steamvr_room_setup') "$DkLogs\vrlaunch-$stamp.txt" "$DkLogs\vrlaunch-$stamp.txt" $DkKit
                        for ($i = 0; $i -lt 60 -and -not $p.HasExited; $i++) { Wait-A 0.5 }
                        foreach ($l in (New-Object DkLog "$DkLogs\vrlaunch-$stamp.txt").Lines) { if ($l -notmatch 'breakpad') { Say "  $l" } }
                        $all = try { (New-Object DkLog "$steamLogs\vrserver.txt").Lines } catch { @() }
                        if (-not @($all | Select-Object -Skip $(if ($all.Count -ge $from) { $from } else { 0 }) | Where-Object { $_ -match '\(the saved room\)' }).Count) {
                            Say '  ROOM_SETUP=1: the room isn''t anchored yet: before accepting, put the left controller on its'
                            Say '               floor mark, crouch next to it and hold Create until the short buzz'
                        }
                    }
                }
            }
            if ($vrToolMissing.Count) { Say "  [??] not in this kit, so not recorded: $(@($vrToolMissing | Select-Object -Unique) -join ', ')" }
            # Until all of it is gone, not only vrserver: vrmonitor can start that again (safe mode), restarthelper all of it (the
            # Restart button), and SteamVR writes its settings last.
            while (-not (Test-Over)) {
                if ($script:closed -or $script:stopping) { Wait-A 1; continue }
                foreach ($l in @($later)) {
                    if (([DateTime]::UtcNow - $laterAt).TotalSeconds -lt $l[0]) { continue }
                    $later.Remove($l)
                    if ($l[1] -eq 'vrhandlog') { Start-VrTool 'vrhandlog' @('36000', "$DkLogs\vrhandlog-$stamp.csv") "$DkLogs\vrhandlog-$stamp.txt"; if ('vrhandlog' -in $vrToolMissing) { Say '  [??] vrhandlog.exe isn''t in this kit: no hand poses' } }
                    else {
                        $py = Find-Python; $s = Find-KitFile 'gesture_prompts_windows.py'
                        if ($py -and $s) { $helpers += @{ Process = (Start-Quiet $py @('-I', $s, "$DkLogs\gesture-labels-$stamp.csv") "$DkLogs\gesture-prompts-$stamp.txt" "$DkLogs\gesture-prompts-$stamp.txt" $DkKit); Name = 'gesture prompts' } }
                        else { Say "  [??] no spoken prompts: $(if ($s) { 'they need Python (python.org)' } else { 'gesture_prompts_windows.py isn''t in this kit' })" }
                    }
                }
                Wait-A 1
            }
            Say $(if (Test-Running $DkSteamVRAny) { '  SteamVR still runs.' } else { '  SteamVR exited.' })
            if ($game) {
                $null = $game.WaitForExit(30000)
                Say ''; Say '== The game''s OpenXR frame timing on SteamVR'
                $on = $false
                foreach ($l in (New-Object DkLog $gameLog).Lines) { if ($l -match '^\d+ frames over') { $on = $true }; if ($on) { Say $l } }
            }
        }
    }
} catch {
    $problem = $_.Exception.GetBaseException().Message
    Say "  [!!] $problem"
    Watch-SteamVR; $script:starting = $false
    if ($script:cameUp) { while (-not (Test-Over)) { Wait-A 1 } } # the session goes on, and its setup is put back at its end
} finally {
    # SteamVR's setup first: whatever goes wrong with the rest, that is back.
    Say ''
    & $openvr end -State $state -Session $session
    $restored = $LASTEXITCODE
    Exit-Start
    foreach ($h in $helpers) { if (-not (Stop-Quiet $h.Process 'CtrlC' 10)) { Say "  $($h.Name) was ended by force" } }
    if ($script:cameUp -and $restored -ne 3) { Disconnect-Controllers }
    [DkNative]::ReleaseCtrlC()
}
if ($problem -match "^SteamVR's setup") { Fail $problem }

#
# Afterwards.
#
Say ''
Say '== Collecting logs'
foreach ($f in 'vrserver.txt', 'vrstartup.txt', 'vrmonitor.txt', 'vrcompositor.txt') {
    if (Test-Path -LiteralPath "$steamLogs\$f") { Copy-OpenFile "$steamLogs\$f" "$DkLogs\steamvr-$stamp-$f" }
}
# Each program's own SteamVR log of this session (a game that doesn't reach SteamVR says why there).
foreach ($f in @(Get-ChildItem -LiteralPath $steamLogs -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '^(vr|xr)client_.*\.txt$' -and $_.Name -notmatch 'webhelper' -and $_.LastWriteTime -gt $t0 -and $_.Length -lt 20MB })) {
    Copy-OpenFile $f.FullName "$DkLogs\steamvr-$stamp-$($f.Name)"
}
Say '  what games got this session:'
& $openvr check -SteamVR $steamvr
# The driver's own log file of this session (driver-<time>.log) becomes the session's log.
$own = Get-ChildItem -LiteralPath $DkLogs -Filter 'driver-*.log' -File | Where-Object { $_.LastWriteTime -gt $t0 -and $_.Length } | Sort-Object LastWriteTime | Select-Object -Last 1
if ($own) { Move-Item -LiteralPath $own.FullName -Destination $log -Force; Say "  driver log of this session: $log" } else { [IO.File]::WriteAllText($log, '') }
$combined = "$DkLogs\steamvr-$stamp-combined.log"
Copy-OpenFile $log $combined
if (Test-Path -LiteralPath "$DkLogs\steamvr-$stamp-vrserver.txt") { Copy-OpenFile "$DkLogs\steamvr-$stamp-vrserver.txt" $combined -Append }
Say "  logs in $DkLogs\steamvr-$stamp-*"
# The same in one file, to send along with a report.
$pack = @(Get-ChildItem -LiteralPath $DkLogs -File | Where-Object { $_.Name -like "steamvr-$stamp*.txt" -or $_.Name -eq "steamvr-$stamp.log" -or ($_.Name -like 'launcher-steamvr-*.log' -and $_.LastWriteTime -gt $t0.AddSeconds(-60)) } | ForEach-Object { $_.Name })
$tar = Join-Path $env:SystemRoot 'System32\tar.exe'
$old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
& $tar -czf "$DkLogs\report-$stamp.tar.gz" -C $DkLogs $pack 2>$null
$tarCode = $LASTEXITCODE; $ErrorActionPreference = $old
if ($tarCode -eq 0) { Say "  all in one file: $DkLogs\report-$stamp.tar.gz" } else { Say "  [??] the logs couldn't be put in one file (tar: $tarCode)" }
Say ''
& (Find-KitFile 'summarize.ps1') $combined

if ((Test-On 'JITTER_CHECK') -and (Test-Path -LiteralPath $posesCsv) -and (Test-Path -LiteralPath $framesCsv)) {
    Say ''
    Say '== Jitter check (tracking vs frame timing vs prediction)'
    foreach ($f in @('', "steamvr-frames-$stamp-summary.txt"), @('CPU per thread:', "steamvr-cpu-$stamp-summary.txt")) {
        if ($f[0]) { Say ''; Say $f[0] }
        if (Test-Path -LiteralPath "$DkLogs\$($f[1])") { [IO.File]::ReadAllLines("$DkLogs\$($f[1])") | ForEach-Object { Say $_ } }
    }
    $jitter = @(Invoke-Analysis 'analysis\steamvr_timeline.py' @($posesCsv, $framesCsv))
    $jitter += '', '== Frames drawn one refresh early or late (the pose each frame was drawn with)'
    $jitter += Invoke-Analysis 'analysis\steamvr_frame_shift.py' @($posesCsv, $framesCsv)
    $probe = "$DkLogs\steamvr-probe-$stamp.csv"
    if ((Test-Path -LiteralPath $probe) -and (Get-Item -LiteralPath $probe).Length) {
        $jitter += '', "== SteamVR's own pose prediction (vrserver, no app involved)"
        $jitter += Invoke-Analysis 'analysis\steamvr_probe.py' @($posesCsv, $probe)
    }
    $jitter | ForEach-Object { Say $_ }
    Write-FileText "$DkLogs\steamvr-jitter-$stamp.txt" (($jitter -join "`n") + "`n")
}
if ($restored -eq 3) { $problem = "$problem$(if ($problem) { '. ' })SteamVR is still open: its setup is put back when it closes" }
elseif ($restored -ne 0) { $problem = "$problem$(if ($problem) { '. ' })SteamVR's setup isn't back yet (see above): run launch-steamvr.ps1 -Restore" }
if ($problem) { Fail $problem }
exit 0

} finally {
    Exit-Start
    Reset-Variables $callers
}
