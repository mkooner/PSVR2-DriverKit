# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Windows version of summarize.sh: summarizes a PS VR2 tracking test log stage by stage. The same patterns and the same
# output (windows\tests compares the two): keep them in step. Only the count of bluetoothd's errors is missing: that is
# Linux's Bluetooth service, and Windows keeps no such log.
#
#   summarize.ps1 logs\<file>.log

#Requires -Version 5.1
param ([Parameter(Position = 0)] [string] $Path = '')
$common = @("$PSScriptRoot\driverkit-common.ps1", "$PSScriptRoot\tools\driverkit-common.ps1") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $common) { '  [!!] driverkit-common.ps1 is missing next to this script: install DriverKit again'; exit 1 }
. $common
if (-not $Path) { 'usage: summarize.ps1 <log>'; exit 1 }
if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { "ERROR: no such log: $Path"; exit 1 }
Import-DkNative
$log = New-Object DkLog (Resolve-Path -LiteralPath $Path).ProviderPath
$inv = [Globalization.CultureInfo]::InvariantCulture

function Cut([string] $Text, [int] $Length) { if ($Text.Length -gt $Length) { $Text.Substring(0, $Length) } else { $Text } }
function F([string] $Format) { [string]::Format($inv, $Format, [object[]] $args) }
# Lines with a pattern, one replacement made in each (sed), cut; the last ones.
function Get-Last([string] $Pattern, [int] $Count, [string] $From, [string] $To, [int] $Length) {
    @($log.Grep($Pattern)) | Select-Object -Last $Count | ForEach-Object { Cut (([regex] $From).Replace($_, $To, 1)) $Length }
}
# The part of each line that matches (grep -o).
function Get-Match([string] $Pattern) { foreach ($l in $log.Grep($Pattern)) { ([regex]::Match($l, $Pattern)).Value } }
# sort | uniq -c, by text or by count (sort -rn: the same count in reverse order of the text).
function Get-Counted($Lines, [switch] $ByCount) {
    $n = New-Object 'Collections.Generic.SortedDictionary[string,int]' ([StringComparer]::Ordinal)
    foreach ($l in $Lines) { if ($n.ContainsKey($l)) { $n[$l]++ } else { $n[$l] = 1 } }
    $i = 0
    $all = @(foreach ($k in $n.Keys) { [pscustomobject] @{ Text = $k; N = $n[$k]; At = $i++ } })
    if ($ByCount) { $all = @($all | Sort-Object N, At -Descending) }
    foreach ($a in $all) { '{0,7} {1}' -f $a.N, $a.Text }
}
function Stage([string] $Name, [string] $Pattern, [string] $Hint) {
    $n = $log.Count($Pattern)
    if ($n -gt 0) { '  [ok] {0,-38} ({1} lines)' -f $Name, $n } else { '  [--] {0,-38}  -> {1}' -f $Name, $Hint }
}
function Show-Counts([string] $Format, [string[]] $Patterns) { foreach ($p in $Patterns) { $Format -f $p, $log.Count($p) } }

$build = @(Get-Match 'ovrn: driver build [^ ]+')[0] -creplace 'ovrn: '
$old = 'driver older than'
if ($log.Count('ovrn: ') -eq 0) {
    $old = 'our driver never ran; otherwise: driver older than'
    '== OUR DRIVER NEVER RAN: every stage below is missing because of that'
    @(Get-Match 'Not loading driver monado_psvr2 because .*') | Select-Object -First 1 | ForEach-Object { "  SteamVR: $_" }
    @($log.Grep('(?i)flexiblas.*(abort|failed)|symbol lookup error|Unable to load driver monado_psvr2|undefined symbol')) | Select-Object -First 3 | ForEach-Object { '  ' + (Cut $_ 240) }
    if ($log.Count('Using safe mode') -gt 0) { '  SteamVR crashed while starting and restarted in safe mode, with our driver blocked' }
}
"== $(if ($build) { $build } else { "driver build not logged ($old the build line)" })"
''
"== Stages ($Path)"
Stage '1 Headset opened (Monado)' 'PS VR2 HMD|psvr2_hmd|\[PSVR2\]|d/psvr2' 'headset not probed: USB/WinUSB driver, or another program holds it'
Stage '1b Head tracking (SLAM) arriving' 'Re-centered SLAM space on the first pose' 'no head pose from the headset: see USB streams below'
Stage '2 Calibration block parsed' 'psvr2_parse_gen_calibration_block\] Camera [0-9] (aligned|mount)|Camera [0-9] calibration: resolution|using the saved copy' 'no calibration block from the headset: see USB streams below'
Stage '3 LED tracker created' 'Creating the LED tracker|creating the LED tracker|added to the running LED tracker|camera [0-9] pose position' 'tracker not created: no calibration block, or no controllers connected'
Stage '4 LD (LED) data arriving' 'Headset LED detector now|LD stats:' 'no LED detector data from the headset: see USB streams below'
Stage '5 LEDs seen by cameras' 'Count calibration done|LEDs per camera \[[^0]|LEDs per camera \[[0-9]+ [1-9]|LEDs per camera \[[0-9]+ [0-9]+ [1-9]|LEDs per camera \[[0-9]+ [0-9]+ [0-9]+ [1-9]' 'cameras see no LEDs: controllers not in view, or LEDs not lit (LED sync)'
Stage '6 Controllers seen by LED sync' 'Device has been seen|Tracker report device [0-9]+: searches [0-9]+ found [1-9]|Tracker report device .*accepted [1-9]' 'LEDs never identified: LED sync / timing'
Stage '7 LED sync phase changes' 'Transitioning from search phase' 'LED sync stuck in its first phase'
Stage '8 LED timing found' 'Accepting gray code|Count calibration done' 'LED timing never found (count calibration / gray code)'
Stage '9 LED timing held' 'Entering STABLE|Transitioning from search phase 9 -> 10' 'LED timing never held (STABLE / count hold)'
Stage '10 Controller poses solved' 'Found pose for device|succeeded with|Tracker report device .*accepted [1-9]' 'no 6DoF poses solved: camera placement / LED model'

$dev = New-Object 'Collections.Generic.SortedDictionary[string,double[]]' ([StringComparer]::Ordinal)
foreach ($l in $log.Grep('Tracker report device [0-9]+:')) {
    $d = $l -creplace '^.*Tracker report device ' -creplace ':.*$'
    $a = 0.0; $m = [regex]::Match($l, '(?:^|\s)([0-9.]+)\S*\s*$'); if ($m.Success) { $a = [double]::Parse($m.Groups[1].Value, $inv) }
    if (-not $dev.ContainsKey($d)) { $dev[$d] = [double[]] (0, 0, 0) }
    $dev[$d][0]++; $dev[$d][1] += $a; if ($a -gt 0) { $dev[$d][2]++ }
}
foreach ($d in $dev.Keys) { $v = $dev[$d]; F '  device {0}: {1:0} poses/s accepted on average, poses in {2} of {3} reports ({4:0}%, 5 s each)' $d ([Math]::Round($v[1] / (5 * $v[0]))) $v[2] $v[0] ([Math]::Round(100 * $v[2] / $v[0])) }

''
"== Startup timeline (ms after the driver's Init; u_startup_mark lines, the last Init in the log)"
$at = @(); $t0 = $null
foreach ($l in $log.Grep('startup: ')) {
    $m = [regex]::Match(($l -creplace '^.*startup: '), '^(.*) \(mono ([0-9.]+) ms\)$')
    if (-not $m.Success) { continue }
    $mono = [double]::Parse($m.Groups[2].Value, $inv)
    if ($m.Groups[1].Value -cmatch '^driver: Init begins') { $at = @(); $t0 = $mono }
    if ($null -ne $t0) { $at += F '  {0,8:0}  {1}' ([Math]::Round($mono - $t0)) $m.Groups[1].Value }
}
if ($at.Count) { $at } else { '  (no startup lines: a build from before 2026-11-22)' }
''
"== Headset tracking resets (the headset's own tracking restarting; 'worn' / 'moving' since 2026-11-22)"
$n = 0; $last = 0.0; $late = 0; $worn = 0; $notworn = 0; $moving = 0; $still = 0
foreach ($l in $log.Grep('SLAM reset \(')) {
    $n++
    $m = [regex]::Match(($l -creplace '^.* m jump, ' -creplace ' s in.*$'), '^\s*([-+]?[0-9.]+)'); $t = if ($m.Success) { [double]::Parse($m.Groups[1].Value, $inv) } else { 0 }
    if ($t -gt $last) { $last = $t }; if ($t -gt 10) { $late++ }
    if ($l -cmatch 'headset worn') { $worn++ } elseif ($l -cmatch 'headset not worn') { $notworn++ }
    if ($l -cmatch ', moving \(') { $moving++ } elseif ($l -cmatch ', still \(') { $still++ }
}
if ($n -eq 0) { '  none' } else {
    F '  {0} resets, the last {1:0.0} s after the first head pose, {2} of them later than 10 s' $n $last $late
    if ($worn + $notworn -gt 0) { "  headset worn at $worn, not worn at $notworn; moving at $moving, still at $still" }
}
''
'== Headset presence (wear sensor, head tracking drops, SteamVR standby; one line per 30 s with any)'
if ($log.Count('ovrn: headset presence|ovrn: headset wear sensor at the start') -gt 0) {
    @(Get-Match 'ovrn: headset wear sensor at the start: .*') | Select-Object -Last 1 | ForEach-Object { $_ -creplace '^ovrn: ', '  ' }
    @(Get-Match 'ovrn: headset presence in the last 30 s.*') | ForEach-Object { $_ -creplace '^ovrn: headset presence ', '  ' } | Select-Object -Last 20
    @(Get-Match 'ovrn: headset presence this session.*') | Select-Object -Last 1 | ForEach-Object { $_ -creplace '^ovrn: headset presence ', '  ' }
} else { "  not in this log ($old 2026-11-23)" }
''
'== Clock check (ts host-now should be a few ms negative)'
Get-Counted @($log.Grep('LD stats:') | ForEach-Object { foreach ($m in [regex]::Matches($_, 'ts host-now [+-][0-9.]*ms')) { $m.Value } }) -ByCount | Select-Object -First 5

''
'== Room calibration (universe, captures, room dropped)'
@($log.Grep('Room: |SLAM reset')) | ForEach-Object { Cut ($_ -creplace '^.*(Room: |SLAM reset)', '  $1') 220 } | Select-Object -Last 12
''
'== Head pose (SLAM rate, how far gyro drifts from SLAM, filter on/off)'
Get-Last 'Pose stats:' 4 '^.*Pose stats: ' '' 200

''
'== Controllers (thread health, LED sync progress)'
$l = [string[]] @($log.Grep('Device scan: ') | Select-Object -Unique); [Array]::Sort($l, [StringComparer]::Ordinal)
$l | ForEach-Object { Cut ($_ -creplace '^.*Device scan: ', '  scan: ') 240 }
Show-Counts '  {0,-40} {1}' @('Skipping .* Bluetooth simple report', 'Failed to send output report', 'Output reports recovered', 'Output reports failed .* stopping', 'trying offset', 'Device has been seen', 'Accepting gray code', 'Gray code jump of .* sent', 'Gray code jump applied', 'Entering STABLE', 'Found pose for device', 'holding position', 'releasing held position', 'using the optical pose', 'agrees with the optical fix again', 'Rejecting pose for device.*up direction', 'Rejecting pose for device.*rotated', 'taking the new one as the reference', 'skipping confirmation', 'LED clock map latched')

''
'== Controller Bluetooth sends (last per controller)'
Get-Last 'Send stats' 2 '^.*Send stats: ' '  ' 200

''
'== LED timing jitter (exposure timestamps; re-anchor moves should be small)'
Get-Last 'Exposure timestamp jitter' 2 '^.*Exposure timestamp jitter: ' '  ' 160
$moves = @(Get-Match 'Clock model drifted -?[0-9]*ns' | ForEach-Object { [Math]::Abs([double]::Parse(([regex]::Match($_, '-?[0-9]+')).Value, $inv)) })
if ($moves.Count) { $m = $moves | Measure-Object -Average -Maximum; F '  re-anchor moves: {0}, mean {1:0}us, max {2:0}us (was mean 174us, max 1463us)' $moves.Count ([Math]::Round($m.Average / 1000)) ([Math]::Round($m.Maximum / 1000)) }
Get-Counted @($log.Grep('Transitioning from search phase (4 -> 5|5 -> 6|. -> 6)') | ForEach-Object { $_ -creplace '^.*Transitioning', '  reached:' })
''
'== Count calibration (LED sync by blob counts)'
Show-Counts '  {0,-42} {1}' @('Count calibration starting', 'Count calibration restarting', 'searching again near the window', 'Count calibration done', 'accepting the window without confirmation', 'time limit reached', 'LEDs visible when always on', 'not visible even always on', 'Count hold probe', 'moved (later|earlier)', 'not in view', 'Transitioning from search phase 10 -> 9')
Get-Last 'Count calibration (done|restarting)' 4 '^.*Count calibration' '  ' 200
'  LED drift (the hold following the clock; high drift = faster than normal controllers, 60 ppm+):'
Show-Counts '    {0,-46} {1}' @('following the Bluetooth clock', 'Bluetooth clock move (overshot|lost the LEDs)', 'Count hold lost the LEDs', 'high LED drift', 'the LEDs drift .*trimming it')
Get-Last '\[(left|right)\] Count hold: (high LED drift|the LEDs drift)' 4 '^.*\[(left|right)\] Count hold: ' '    $1: ' 150
Get-Last 'Count drift from' 3 '^.*Count drift from ' '  drift: ' 150
Get-Last 'Count hold probe' 2 '^.*Count hold probe: ' '  hold: ' 160
Get-Last 'LED clock map' 2 '^.*LED clock map: ' '  clock map: ' 140
Get-Last 'Count calibration state' 3 '^.*Count calibration ' '  last step: ' 140
Get-Last 'LED command round trip' 2 '^.*LED command round trip: ' '  LED command round trip: ' 120
Get-Last 'IMU clock: ' 2 '^.*IMU clock: ' '  IMU clock: ' 170
Get-Last '\] Clock: ' 2 '^.*Clock: ' '  controller clock: ' 160

''
'== LED sync BG phase (last summaries)'
Get-Last 'BG stats' 4 '^.*BG stats' '  BG' 200

''
'== What SteamVR got per controller (FINAL)'
foreach ($h in 0, 1) {
    $n = 0; $far = 0; $valid = 0; $sum = 0.0
    foreach ($l in $log.Grep(" FINAL [0-9]+ $h ")) {
        $w = $l.Trim() -split '\s+'; $i = [Array]::LastIndexOf($w, 'pos'); $p = @(0.0, 0.0, 0.0)
        if ($i -ge 0) { foreach ($k in 0..2) { $v = 0.0; $null = [double]::TryParse("$($w[$i + 1 + $k])", [Globalization.NumberStyles]::Float, $inv, [ref] $v); $p[$k] = $v } }
        $d = [Math]::Sqrt($p[0] * $p[0] + $p[1] * $p[1] + $p[2] * $p[2]); $n++; $sum += $d; if ($d -gt 3) { $far++ }
        if ((($l -creplace '^.*flags ') -split '\s+')[0] -ne '0') { $valid++ }
    }
    if ($n) { F '  hand {0}: {1} samples, {2} with flags, mean distance from origin {3:0.00} m, >3 m: {4}' $h $n $valid ($sum / $n) $far }
}

''
'== Undecoded headset data (VD entries, possibly play area)'
Get-Counted @($log.Grep('Unknown VD entry type') | ForEach-Object { $_ -creplace '^.*Unknown VD entry type', '  type' }) | Select-Object -First 8

''
'== Last LD stats lines'
@($log.Grep('LD stats:')) | Select-Object -Last 3 | ForEach-Object { Cut $_ 220 }

''
'== Camera poses'
@($log.Grep('camera [0-9] pose position')) | Select-Object -Last 4 | ForEach-Object { Cut $_ 200 }

''
'== Controller compatibility (what legacy games are shown; inputs created; inputs that never changed)'
if ($log.Count('controller compatibility:|controller inputs (after|at shutdown)|not created by SteamVR') -gt 0) {
    $l = [string[]] @($log.Grep('controller compatibility:|controller inputs (after 2 minutes|at shutdown):|not created by SteamVR|legacy controller mode') | ForEach-Object { $_ -creplace '^.*ovrn: ', '  ' } | Select-Object -Unique)
    [Array]::Sort($l, [StringComparer]::Ordinal); $l | ForEach-Object { Cut $_ 240 }
} else { "  not logged ($old the compatibility lines)" }

''
'== Controller tracker (every 5 s: blobs, searches, poses found, rejected, accepted per controller)'
if ($log.Count('Tracker report') -gt 0) {
    '  totals over the run:'
    $sum = New-Object 'Collections.Generic.SortedDictionary[string,long[]]' ([StringComparer]::Ordinal)
    foreach ($l in $log.Grep('Tracker report device')) {
        $m = [regex]::Match($l, 'Tracker report device ([0-9]+): searches ([0-9]+) found ([0-9]+), fast path ([0-9]+), refinement failed ([0-9]+), rejected by IMU up ([0-9]+) / gyro ([0-9]+), accepted ([0-9]+)')
        if (-not $m.Success) { continue }
        $d = $m.Groups[1].Value; if (-not $sum.ContainsKey($d)) { $sum[$d] = [long[]] @(0, 0, 0, 0, 0, 0, 0) }
        foreach ($i in 0..6) { $sum[$d][$i] += [long] $m.Groups[$i + 2].Value }
    }
    foreach ($d in $sum.Keys) { $v = $sum[$d]; "    device ${d}: searches $($v[0]) found $($v[1]), fast path $($v[2]), refinement failed $($v[3]), rejected up $($v[4]) / gyro $($v[5]), accepted $($v[6])" }
    '  last reports:'
    Get-Last 'Tracker report' 6 '^.*Tracker report' '    Tracker report' 200
} else { "  no tracker reports ($old the report, or the tracker never started)" }

''
'== USB streams (a stopped stream sends nothing more this session; commands that failed)'
if ($log.Count('USB stream stopped|Failed to send report|Failed to get report|cannot cancel') -gt 0) {
    Get-Counted @($log.Grep('USB stream stopped|Failed to send report|Failed to get report|cannot cancel|failed to cancel transfer') | ForEach-Object { $_ -creplace '^.*(USB stream stopped|Failed to send report|Failed to get report|USB shutdown: cannot cancel)', '  $1' }) | ForEach-Object { Cut $_ 200 }
} else { '  none stopped, no failed commands' }
$n = $log.Count('failed to cancel transfer')
if ($n -gt 0) { "  $n x 'failed to cancel transfer' (older driver: streams that had already stopped, reason not logged)" }
Get-Counted @($log.Grep('had already stopped') | ForEach-Object { $_ -creplace '^.*USB shutdown: ', '  at shutdown: ' }) | ForEach-Object { Cut $_ 160 }

''
'== Errors/warnings (top 15 distinct)'
Get-Counted @($log.Grep('\b(ERROR|WARN|error|warning)\b|\(E\)|\(W\)') | ForEach-Object { $_ -creplace '[0-9]+(\.[0-9]+)?', 'N' }) -ByCount | Select-Object -First 15 | ForEach-Object { Cut $_ 220 }

''
"Send me this summary plus the log file: $Path"
exit 0
