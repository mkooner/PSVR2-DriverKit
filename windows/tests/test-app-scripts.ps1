# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Tests the app's scripts end to end without SteamVR, Steam, a headset or a driver: the scripts run from a copy in a scratch
# folder (with spaces in its name) against stand-ins (stand-ins.cs) and made-up files, with LOCALAPPDATA redirected. This
# PC's own files are only compared before and after. Programs are only ended by the id this test, or a script in the
# scratch folder, started.
#
#   test-app-scripts.ps1 [-Only <part of a test's name>] [-Keep]

#Requires -Version 5.1
param ([string] $Only = '', [switch] $Keep)
$ErrorActionPreference = 'Stop'
$windows = Split-Path $PSScriptRoot; $repo = Split-Path $windows
$root = Join-Path ([IO.Path]::GetTempPath()) "dk scripts test $PID"
$realPath = "$env:LOCALAPPDATA\openvr\openvrpaths.vrpath"
$real = @($realPath) + @(try { @(([IO.File]::ReadAllText($realPath) | ConvertFrom-Json).config)[0] + '\steamvr.vrsettings' } catch { })
$realBefore = @($real | ForEach-Object { if (Test-Path -LiteralPath $_) { (Get-FileHash -LiteralPath $_).Hash } })
$names = 'LOCALAPPDATA', 'PSVR2_TEST_ROOT', 'STEAM_ROOT', 'STEAMVR_DIR', 'MONADO_BUILD', 'VR_PATHREG_OVERRIDE', 'XR_RUNTIME_JSON', 'STOP_WAIT', 'TERM_WAIT', 'RECOLOR_DIR', 'DEV_BUILD'
$saved = @{}; foreach ($n in $names) { $saved[$n] = [Environment]::GetEnvironmentVariable($n); [Environment]::SetEnvironmentVariable($n, $null) }
New-Item -ItemType Directory -Force $root | Out-Null
$root = (Get-Item -LiteralPath $root).FullName
$env:LOCALAPPDATA = "$root\Local"; $env:PSVR2_TEST_ROOT = $root; $env:STEAM_ROOT = "$root\Steam"
$script:failed = 0; $script:passed = 0; $script:started = @()
function Test-That([bool] $Ok, [string] $What) { if ($Ok) { $script:passed++; Write-Host "PASS: $What" } else { $script:failed++; Write-Host "FAIL: $What" -ForegroundColor Red } }

$steam = "$root\Steam"; $vr = "$steam\steamapps\common\SteamVR"; $build = "$root\DriverKit install"; $kit = "$build\kit"; $dev = "$root\dev repo"
$plugin = "$build\steamvr-monado-psvr2"; $sony = "$steam\steamapps\common\PlayStation VR2 App\SteamVR_Plug-In"
$vrpath = "$env:LOCALAPPDATA\openvr\openvrpaths.vrpath"; $settings = "$steam\config\steamvr.vrsettings"; $state = "$vrpath.psvr2-driverkit-session"; $logs = "$kit\logs"
function Put([string] $File, [string] $Text) { New-Item -ItemType Directory -Force (Split-Path $File) | Out-Null; [IO.File]::WriteAllText($File, $Text) }
function Text([string] $File) {
    if (-not $File -or -not (Test-Path -LiteralPath $File)) { return '' }
    $f = New-Object IO.FileStream($File, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)) # (a script may still write it)
    try { return (New-Object IO.StreamReader $f).ReadToEnd() } finally { $f.Dispose() }
}
function J([string] $Path) { $Path.Replace('\', '\\') }

# As SteamVR writes it: Sony's twice, in two spellings, and another driver of the player's.
$pathsText = "{`n`t`"config`" : `n`t[`n`t`t`"$(J "$steam\config")`"`n`t],`n`t`"external_drivers`" : `n`t[`n`t`t`"$(J $sony)`",`n`t`t`"$(J $sony.ToLower())`",`n`t`t`"$(J "$root\other driver")`"`n`t],`n`t`"jsonid`" : `"vrpathreg`",`n`t`"log`" : `n`t[`n`t`t`"$(J "$steam\logs")`"`n`t],`n`t`"runtime`" : `n`t[`n`t`t`"$(J $vr)`",`n`t`t`"E:\\gone\\SteamVR`"`n`t],`n`t`"version`" : 1`n}`n"
$settingsText = '{"steam.app.1":{"a":1,"A":2},"driver_other":{"enable":true,"port":5},"driver_prism":{"blocked_by_safe_mode":true,"enable":true},"steamvr":{"installID":"5107719519045746307","motionSmoothing":false,"supersampleManualOverride":true,"supersampleScale":0.80000000000000004},"system.x batman ' + [char] 0x2013 + ' y":{"list":[],"n":-1.5e-7}}'
function Reset-World {
    foreach ($f in 'quit', 'behave.txt', 'steam-calls.txt', 'stop-steam', 'session.vrpath', 'session.vrsettings', 'vrlaunch.txt', 'vrserver-env.txt', 'steam-env.txt', 'service-env.txt') { Remove-Item -LiteralPath "$root\$f" -ErrorAction SilentlyContinue }
    foreach ($d in $logs, "$env:LOCALAPPDATA\PSVR2-DriverKit") { if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force } }
    Get-ChildItem -LiteralPath (Split-Path $vrpath), (Split-Path $settings) -File -ErrorAction SilentlyContinue | ForEach-Object { $_.IsReadOnly = $false; Remove-Item -LiteralPath $_.FullName }
    Put $vrpath $pathsText; Put $settings $settingsText; Put "$steam\logs\vrserver.txt" ''
    Put "$root\devices.txt" ("1|PS VR2|USB\VID_054C&PID_0CDE\1`n1|Microsoft Bluetooth Enumerator|BTH\MS_BTHBRB\1`n" +
        "1|Bluetooth HID Device|BTHENUM\{00001124-0000-1000-8000-00805F9B34FB}_VID&0002054C_PID&0E45\9&1&0&AABBCCDDEEFF_C00000000`n1|HID|HID\{00001124-0000-1000-8000-00805F9B34FB}_VID&0002054C_PID&0E45\A&1`n" +
        "1|Bluetooth HID Device|BTHENUM\{00001124-0000-1000-8000-00805F9B34FB}_VID&0002054C_PID&0E46\9&1&0&112233445566_C00000000`n0|HID|HID\{00001124-0000-1000-8000-00805F9B34FB}_VID&0002054C_PID&0E46\A&1`n")
}
# Starts a script the way the app does: no window, nothing on its input, output in a file.
function Start-Script([string] $File, [string[]] $Arguments = @(), [hashtable] $With = @{}) {
    $old = @{}; foreach ($k in $With.Keys) { $old[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $With[$k]) }
    $script:out = "$root\out-$([Guid]::NewGuid().ToString('N')).txt"
    try { $p = Start-QuietScript $File $Arguments $script:out } finally { foreach ($k in $old.Keys) { [Environment]::SetEnvironmentVariable($k, $old[$k]) } }
    $script:started += $p
    return $p
}
function Invoke-Script([string] $File, [string[]] $Arguments = @(), [hashtable] $With = @{}, [int] $Seconds = 90) {
    $p = Start-Script $File $Arguments $With
    if (-not $p.WaitForExit($Seconds * 1000)) { $p.Kill(); $script:code = 'timeout' } else { $script:code = $p.ExitCode }
    return Text $script:out
}
function Wait-For([scriptblock] $What, [int] $Seconds = 40) { $end = (Get-Date).AddSeconds($Seconds); while ((Get-Date) -lt $end) { if (& $What) { return $true }; Start-Sleep -Milliseconds 200 }; return $false }
function Setting($Data, [string] $Section, [string] $Key) { if ($Data.ContainsKey($Section) -and $Data[$Section].ContainsKey($Key)) { $Data[$Section][$Key] } else { '(none)' } }
# After a session SteamVR has rewritten its settings: everything of the player's is as before, in value.
function Test-Back([string] $What) {
    Test-That ((Text $vrpath) -ceq $pathsText) "${What}: the driver list is byte for byte as before"
    $d = Read-Json $settings
    Test-That ((Setting $d 'driver_playstation_vr2' 'enable') -eq '(none)' -and (Setting $d 'driver_playstation_vr2' 'blocked_by_safe_mode') -eq '(none)' -and (Setting $d 'driver_other' 'enable') -eq $true -and (Setting $d 'driver_other' 'port') -eq 5) "${What}: Sony's and the other driver's switches are as before"
    Test-That ((Setting $d 'steamvr' 'preferredRefreshRate') -eq '(none)' -and [Math]::Abs((Setting $d 'steamvr' 'supersampleScale') - 0.8) -lt 0.001 -and (Setting $d 'steamvr' 'installID') -eq '5107719519045746307') "${What}: SteamVR's refresh and resolution settings are as before"
    Test-That (-not (Test-Path -LiteralPath $state)) "${What}: no session record left"
}

$tests = [ordered] @{}
$tests['openvr_paths'] = {
    $o = "$dev\windows\openvr_paths.ps1"
    Test-That ((Invoke-Script $o 'path').Trim() -eq $vrpath) 'path'
    Test-That ((Invoke-Script $o 'path' @{ VR_PATHREG_OVERRIDE = 'C:\x y\z' }).Trim() -eq 'C:\x y\z') 'path: VR_PATHREG_OVERRIDE first'
    Test-That ((Invoke-Script $o 'find-steamvr').Trim() -eq $vr) 'find-steamvr'
    Put "$root\lib2\steamapps\common\SteamVR\bin\win64\vrstartup.exe" ''; Put "$root\Steam2\steamapps\libraryfolders.vdf" "`"libraryfolders`"`n{`n`t`"0`"`n`t{`n`t`t`"path`"`t`t`"$(J "$root\lib2")`"`n`t}`n}"
    Test-That ((Invoke-Script $o 'find-steamvr' @{ STEAM_ROOT = "$root\Steam2" }).Trim() -eq "$root\lib2\steamapps\common\SteamVR") 'find-steamvr: in another library'
    $null = Invoke-Script $o 'find-steamvr' @{ STEAMVR_DIR = 'C:\nowhere' }; Test-That ($code -eq 1) 'find-steamvr: STEAMVR_DIR without SteamVR: 1'
    Test-That ((Invoke-Script $o @('dir', 'config')).Trim() -eq "$steam\config" -and (Invoke-Script $o @('dir', 'log')).Trim() -eq "$steam\logs") 'dir config, dir log'

    $start = @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state, '-RefreshHz', '119.88', '-Session', 'a')
    $end = @('end', '-State', $state)
    $say = Invoke-Script $o $start
    $p = Read-Json $vrpath; $d = Read-Json $settings
    Test-That ($code -eq 0 -and $p['external_drivers'][0] -eq $plugin -and $p['external_drivers'].Count -eq 4) "start: ours first, the others stay registered: $say"
    Test-That ((Setting $d 'driver_playstation_vr2' 'enable') -eq $false -and (Setting $d 'driver_other' 'enable') -eq $false -and (Setting $d 'driver_monado_psvr2' 'enable') -eq $true) 'start: only ours is on'
    Test-That ((Setting $d 'steamvr' 'preferredRefreshRate') -eq 119.88 -and (Setting $d 'steamvr' 'supersampleScale') -eq 1) 'start: refresh rate and resolution'
    Test-That ($d['steam.app.1'].Count -eq 2 -and @($d.Keys | Where-Object { $_.Contains([string] [char] 0x2013) }).Count -eq 1) 'start: keys that differ in case, and other alphabets, are kept'
    $null = Invoke-Script $o $end
    Test-That ($code -eq 0 -and (Text $vrpath) -ceq $pathsText -and (Text $settings) -ceq $settingsText) 'end: both files byte for byte as before'
    $null = Invoke-Script $o $end; Test-That ($code -eq 0) 'end: nothing to do is fine'

    # What others did meanwhile stays.
    $null = Invoke-Script $o $start
    $p = Read-Json $vrpath; $p['external_drivers'] = @($p['external_drivers'] | Where-Object { $_ -notlike '*other driver' }) + 'C:\new'; Write-FileText $vrpath (ConvertTo-JsonText $p)
    $d = Read-Json $settings; $d['driver_playstation_vr2']['enable'] = $true; $d['new'] = 1; Write-FileText $settings (ConvertTo-JsonText $d)
    $null = Invoke-Script $o $end; $p = Read-Json $vrpath; $d = Read-Json $settings
    Test-That (($p['external_drivers'] -join ';') -eq "$sony;$($sony.ToLower());C:\new" -and $d['driver_playstation_vr2']['enable'] -eq $true -and $d['new'] -eq 1 -and (Setting $d 'driver_other' 'enable') -eq $true) 'end: a driver added, one removed and one switched on meanwhile stay so'
    # Ours registered before (the app's Register): stays, in its place.
    Reset-World; $p = Read-Json $vrpath; $p['external_drivers'] = @($p['external_drivers'][0], $plugin); Write-FileText $vrpath (ConvertTo-JsonText $p); $was = Text $vrpath
    $null = Invoke-Script $o $start; $null = Invoke-Script $o $end; Test-That ((Text $vrpath) -ceq $was) 'end: ours registered before stays registered'
    # A runtime that isn't SteamVR first: set for the session, then back.
    Reset-World; $p = Read-Json $vrpath; $p['runtime'] = @('C:\xr'); Write-FileText $vrpath (ConvertTo-JsonText $p); $was = Text $vrpath
    $null = Invoke-Script $o $start; Test-That ((Read-Json $vrpath)['runtime'][0] -eq $vr) 'start: SteamVR is the runtime games get'
    $null = Invoke-Script $o $end; Test-That ((Text $vrpath) -ceq $was) 'end: the runtime is back'
    # Broken files: nothing changed, nothing lost.
    Reset-World; Put $settings '{"a":'; $say = Invoke-Script $o $start
    Test-That ($code -eq 2 -and $say -match "isn't valid JSON" -and (Text $vrpath) -ceq $pathsText -and -not (Test-Path -LiteralPath $state)) 'start: broken settings: refused, nothing changed'
    # Killed between the record and the changes.
    Reset-World; $null = Invoke-Script $o $start; Put $vrpath $pathsText; Put $settings $settingsText; $null = Invoke-Script $o $end
    Test-That ($code -eq 0 -and (Text $vrpath) -match 'other driver' -and (Setting (Read-Json $settings) 'driver_playstation_vr2' 'enable') -eq '(none)') 'end: killed before the change: fine'

    Reset-World; Put "$root\active_runtime.txt" "$vr\steamxr_win64.json"; Put "$vr\steamxr_win64.json" '{}'
    $say = Invoke-Script $o @('check', '-SteamVR', $vr); Test-That ($code -eq 0 -and $say -match '\[ok\] OpenVR games get SteamVR' -and $say -match '\[ok\] OpenXR games get SteamVR') 'check: all fine'
    Put "$root\active_runtime.txt" "$root\m.json"; Put "$root\m.json" '{"runtime":{"name":"Monado"}}'
    $say = Invoke-Script $o @('check', '-SteamVR', $vr) @{ VR_OVERRIDE = 'C:\v' }; Test-That ($say -match 'OpenXR games get Monado, not SteamVR' -and $say -match 'this shell has VR_OVERRIDE=C:\\v') 'check: another OpenXR runtime and variables are named'
    Remove-Item -LiteralPath "$root\active_runtime.txt"
}
$tests['damage and locks'] = {
    $o = "$dev\windows\openvr_paths.ps1"
    $start = @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state, '-RefreshHz', '89.91', '-Session', 'a', '-Stamp', 't1'); $end = @('end', '-State', $state)
    $null = Invoke-Script $o $start
    Test-That ((Text "$dev\logs\steamvr.vrsettings.backup-t1") -ceq $settingsText -and (Text "$dev\logs\openvrpaths.vrpath.backup-t1") -ceq $pathsText) 'copies of both files in logs, byte for byte'
    # What SteamVR would make anew: valid, but nothing of the player's in it.
    $new = @{ $settings = '{"steamvr":{"installID":"1"},"LastKnown":{}}'; $vrpath = "{`"config`":[`"$(J "$steam\config")`"],`"external_drivers`":null,`"log`":[],`"runtime`":[`"$(J $vr)`"],`"version`":1}" }
    foreach ($f in $settings, $vrpath) {
        foreach ($how in 'empty', 'cut', 'zeros', 'gone', 'made anew') {
            Reset-World; $null = Invoke-Script $o $start; $good = Text $f
            switch ($how) {
                'empty' { Put $f '' }
                'cut' { Put $f $good.Substring(0, [int] ($good.Length / 2)) }
                'zeros' { [IO.File]::WriteAllBytes($f, (New-Object byte[] 500)) }
                'gone' { Remove-Item -LiteralPath $f }
                'made anew' { Put $f $new[$f] }
            }
            $say = Invoke-Script $o $end
            $aside = @(Get-ChildItem "$f.psvr2-replaced-*").Count
            Test-That ($code -eq 0 -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText -and -not (Test-Path -LiteralPath $state) -and $say -match 'put back whole' -and $aside -eq $(if ($how -in 'gone', 'empty') { 0 } else { 1 })) "$(Split-Path -Leaf $f) ${how}: both files as before, byte for byte"
        }
    }
    # A start does the same first, instead of refusing.
    Reset-World; $null = Invoke-Script $o $start; Put $settings ''; $null = Invoke-Script $o $start; Test-That ($code -eq 0) 'the next start repairs it and goes on'
    $null = Invoke-Script $o $end; Test-That ((Text $settings) -ceq $settingsText) 'and that session ends as before too'

    # The record.
    Reset-World; $null = Invoke-Script $o $start; Put $state ''; $null = Invoke-Script $o $end
    Test-That ($code -eq 0 -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText -and @(Get-ChildItem "$state*").Count -eq 0) 'a damaged record: its copy is used'
    Reset-World; $null = Invoke-Script $o $start; $h = [IO.File]::Open($state, 'Open', 'ReadWrite', 'None')
    $say = Invoke-Script $o $end; $h.Dispose(); Test-That ($code -eq 2 -and $say -match 'kept for another try' -and (Test-Path -LiteralPath $state)) 'a record that is in use: 2, kept'
    $null = Invoke-Script $o $end; Test-That ($code -eq 0 -and (Text $settings) -ceq $settingsText) 'and used the next time'
    Reset-World; $null = Invoke-Script $o $start; Put $state 'x'; Put "$state.copy" 'x'; $ours = Text $settings; $say = Invoke-Script $o $end
    Test-That ($code -eq 2 -and $say -match 'switch playstation_vr2 on' -and @(Get-ChildItem "$state.unreadable-*").Count -eq 1 -and (Text $settings) -ceq $ours) 'record and copy damaged: 2, set aside, and what to do by hand'

    # A file in use: kept for another try.
    Reset-World; $null = Invoke-Script $o $start; $h = [IO.File]::Open($settings, 'Open', 'ReadWrite', 'None')
    $null = Invoke-Script $o $end; $h.Dispose(); Test-That ($code -eq 2 -and (Test-Path -LiteralPath $state)) 'settings in use: 2, kept'
    $null = Invoke-Script $o $end; Test-That ($code -eq 0 -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText) 'and both back the next time'

    # Only its own session's.
    Reset-World; $null = Invoke-Script $o $start; $ours = Text $settings
    $null = Invoke-Script $o ($end + '-Session', 'b'); Test-That ($code -eq 0 -and (Text $settings) -ceq $ours -and (Test-Path -LiteralPath $state)) "another session's end changes nothing"
    $null = Invoke-Script $o ($end + '-Session', 'a'); Test-That ((Text $settings) -ceq $settingsText) 'its own does'
    $h = Enter-Lock "$state.lock" 1; $p = Start-Script $o $start; Start-Sleep 4
    Test-That (-not $p.HasExited -and (Text $settings) -ceq $settingsText) 'a start waits while another script changes the files'
    $h.Dispose(); Test-That ($p.WaitForExit(30000) -and $p.ExitCode -eq 0) 'and goes on then'; $null = Invoke-Script $o $end

    # Our driver registered before, and switched off by the player.
    foreach ($was in $false, $true, $null) {
        Reset-World; $p = Read-Json $vrpath; $p['external_drivers'] = @($p['external_drivers'][0], $plugin); Write-FileText $vrpath (ConvertTo-JsonText $p)
        $d = Read-Json $settings; $d['driver_monado_psvr2'] = New-Object2; $d['driver_monado_psvr2']['x'] = 1; if ($null -ne $was) { $d['driver_monado_psvr2']['enable'] = $was }; Write-FileText $settings (ConvertTo-JsonText $d)
        $null = Invoke-Script $o $start; $on = (Read-Json $settings)['driver_monado_psvr2']['enable']
        $d = Read-Json $settings; $d['LastKnown'] = 1; Write-FileText $settings (ConvertTo-JsonText $d) # SteamVR has written it
        $null = Invoke-Script $o $end; $back = Setting (Read-Json $settings) 'driver_monado_psvr2' 'enable'
        Test-That ($on -eq $true -and "$back" -eq $(if ($null -eq $was) { '(none)' } else { "$was" }) -and (Setting (Read-Json $settings) 'driver_playstation_vr2' 'enable') -eq '(none)') "our own switch, before: $(if ($null -eq $was) { 'not set' } else { $was }); the same afterwards"
    }
    Reset-World; $d = Read-Json $settings; $d['driver_playstation_vr2'] = New-Object2; $d['driver_playstation_vr2']['enable'] = $false; Write-FileText $settings (ConvertTo-JsonText $d)
    $say = Invoke-Script $o $start; Test-That ($say -match 'already off in SteamVR, and stays off afterwards: playstation_vr2') "Sony's off before: said"

    # Read-only settings: fine when they are already right, a clear word when not.
    Reset-World; $null = Invoke-Script $o $start; $right = Text $settings; $null = Invoke-Script $o $end
    Put $settings $right; (Get-Item -LiteralPath $settings).IsReadOnly = $true
    $null = Invoke-Script $o $start; $c1 = $code; $null = Invoke-Script $o $end; Test-That ($c1 -eq 0 -and $code -eq 0 -and (Text $settings) -ceq $right -and (Text $vrpath) -ceq $pathsText) 'read-only settings with nothing to change: fine'
    Reset-World; (Get-Item -LiteralPath $settings).IsReadOnly = $true; $say = Invoke-Script $o $start; $c1 = $code; $null = Invoke-Script $o $end
    Test-That ($c1 -eq 2 -and $say -match 'is read-only: right-click' -and $code -eq 0 -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText) 'read-only settings that would have to change: said, and all is as before'
    # A text that looks like a date, and slashes with and without a backslash.
    Reset-World; $odd = $settingsText.Insert(1, '"odd":{"a":"\/Date(1234567890000)\/","b":"C:\\\\x\/y\\","c":"\\\\/"},'); Put $settings $odd
    $null = Invoke-Script $o $start; $d = Read-Json $settings
    Test-That ($code -eq 0 -and $d['odd']['a'] -ceq '/Date(1234567890000)/' -and $d['odd']['b'] -ceq 'C:\\x/y\' -and $d['odd']['c'] -ceq '\\/') 'texts like \/Date(1)\/ survive'
    $null = Invoke-Script $o $end; Test-That ((Text $settings) -ceq $odd) 'and go back as they were'
}
$tests['two starts at once'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match '== Settings' }) 'the first starts'
    $say = Invoke-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }
    Test-That ($code -eq 1 -and $say.TrimEnd() -match "\[!!\] DriverKit's SteamVR start is already running[^\n]*$") 'the second: refused in its last line, 1'
    $null = Invoke-Script "$kit\launch-steamvr.ps1" '-Restore'; Test-That ($code -eq 3) '-Restore meanwhile: 3'
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'the first is undisturbed'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Test-That ($p.WaitForExit(60000) -and $p.ExitCode -eq 0) 'and ends as always'
    Test-Back 'after two starts'
}
$tests['the watcher keeps trying'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'vrserver running' }) 'running'
    Start-Sleep 2; $p.Kill(); $null = $p.WaitForExit(5000)
    $h = [IO.File]::Open($state, 'Open', 'ReadWrite', 'None') # its first looks at the record fail
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Start-Sleep 12
    $h2 = [IO.File]::Open($vrpath, 'Open', 'ReadWrite', 'None'); $h.Dispose(); Start-Sleep 12
    Test-That (Test-Path -LiteralPath $state) 'not done while the files are in use'
    $h2.Dispose()
    Test-That (Wait-For { -not (Test-Path -LiteralPath $state) } 60) 'done once they are free'
    Start-Sleep 1; Test-Back 'after that'
    $log = Text (Get-Item "$logs\restore-*.log").FullName
    Test-That ($log -match "can't be read now" -and $log -match 'driver list not restored' -and $log -match "Restored SteamVR's settings" -and $log -match 'Done\.') 'its log says all of it'
}
$tests['the way out in app-scripts.md'] = {
    # The command as written there, with DriverKit where the app installs it.
    $line = @([IO.File]::ReadAllLines("$windows\app-scripts.md") | Where-Object { $_ -match '^\s*powershell -NoProfile .* -Restore$' })
    Test-That ($line.Count -eq 1) "the command: $($line[0].Trim())"
    $there = "$env:LOCALAPPDATA\Programs\PSVR2-DriverKit"; New-Item -ItemType Directory -Force $there | Out-Null; Copy-Item $kit $there -Recurse -Force
    $null = Invoke-Script "$there\kit\tools\openvr_paths.ps1" @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state, '-Stamp', '20261224-120000'); $changed = (Text $settings) -cne $settingsText
    # By hand: the copies are where the text says, and are the files as they were.
    Test-That ((Text "$there\kit\logs\steamvr.vrsettings.backup-20261224-120000") -ceq $settingsText -and (Text "$there\kit\logs\openvrpaths.vrpath.backup-20261224-120000") -ceq $pathsText) 'the copies for doing it by hand'
    $say = & powershell -NoProfile -Command $line[0].Trim() | Out-String
    Test-That ($changed -and [regex]::Matches($say, 'Restored').Count -eq 2 -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText) 'it says Restored twice and puts both files back'
    $say = & powershell -NoProfile -Command $line[0].Trim() | Out-String; Test-That ($say.Trim() -eq '') 'nothing to put back: no answer'
}
$tests['SteamVR never starts'] = {
    Put "$root\behave.txt" 'never-starts'
    $say = Invoke-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }
    Test-That ($code -eq 1 -and $say.TrimEnd() -match "\[!!\] SteamVR didn't start within 15 s[^\n]*$") 'its last line says so, exit 1'
    Test-That ((Text $vrpath) -ceq $pathsText -and (Text $settings) -ceq $settingsText) 'both files as before'
    Reset-World; (Get-Item -LiteralPath $settings).IsReadOnly = $true
    $say = Invoke-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }
    Test-That ($code -eq 1 -and $say.TrimEnd() -match "\[!!\] SteamVR's setup couldn't be changed[^\n]*$" -and -not (Test-Path "$root\steam-calls.txt") -and (Text $vrpath) -ceq $pathsText) "a setup that can't be changed: the same, SteamVR isn't started"
}
$tests['3D hands'] = {
    $hands = { param($With, $Behave)
        Reset-World; if ($Behave) { Put "$root\behave.txt" $Behave }
        if ($With.Conf) { Put "$env:LOCALAPPDATA\PSVR2-DriverKit\settings.conf" $With.Conf; $With.Remove('Conf') }
        $With.MONADO_BUILD = $build; $p = Start-Script "$kit\launch-steamvr.ps1" @() $With; $o = $script:out
        $null = Wait-For { (Text $o) -match 'SteamVR loaded' }; $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; $null = $p.WaitForExit(60000)
        Text (@(Get-Item "$logs\hand-view-*.log" -ErrorAction SilentlyContinue) + @{ FullName = '' })[0].FullName; Text $o }
    $r = & $hands @{ Conf = "HAND_TRACKING=1`nTHEATER_GAMEPAD=0`n" } 'hands-stay load-sony'
    Test-That ($r[0] -match 'hands: --profile veil' -and $r[0] -match 'ended on Ctrl\+C') 'hand tracking on in the settings file: veil; still there after SteamVR: ended with Ctrl+C'
    Test-That ([regex]::Matches($r[1], "loaded Sony's driver although").Count -eq 1) "the warning about Sony's driver: once"
    $r = & $hands @{ HAND_VIEW = 'ink'; PSVR2_HAND_TRACKING = '0' } ''; Test-That ($r[0] -match 'hands: --profile ink') 'HAND_VIEW=ink: that profile'
    $r = & $hands @{ HAND_VIEW = '0'; PSVR2_HAND_TRACKING = '1' } ''; Test-That ($r[0] -eq '' -and $r[1] -notmatch '3D hands') 'HAND_VIEW=0: none'
    $r = & $hands @{ PSVR2_HAND_TRACKING = '0'; Conf = "HAND_TRACKING=1`n" } ''; Test-That ($r[0] -eq '') 'hand tracking off for this start: none'
}
$tests['launch through Steam'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; REFRESH = '120'; PSVR2_HAND_TRACKING = '1'; OVRN_THEATER_GAMEPAD = '1'; ASYNC = '1'; WAYVR = '1'; XRT_COMPOSITOR_SCALE_PERCENTAGE = '100'; PSVR2_ACCEL_FUSION = '1' }
    $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'our driver in, said so'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Test-That ($code -eq 0) 'stop-steamvr.ps1 from the app: 0'
    Test-That ($p.WaitForExit(60000) -and $p.ExitCode -eq 0) "launch-steamvr.ps1 notices the end and exits 0"
    $say = Text $o
    Test-That ((Text "$root\steam-calls.txt").Trim() -eq '-silent steam://rungameid/250820') 'Steam started in the background with SteamVR'
    $s = Text "$steam\logs\vrserver.txt"
    Test-That ($s -match 'Loaded server driver monado_psvr2' -and $s -match 'Not loading driver playstation_vr2' -and $s -match 'Not loading driver other' -and $s -notmatch 'Loaded server driver playstation') 'only our driver ran'
    Test-That ((Text "$root\steam-env.txt") -notmatch '(?m)^(PSVR2_(?!TEST)|XRT_|MONADO_)') "Steam doesn't get this start's variables"
    $e = Text "$env:LOCALAPPDATA\PSVR2-DriverKit\driver-settings.env"
    Test-That ($e -cmatch '(?m)^PSVR2_REFRESH_HZ=119.88$' -and $e -cmatch '(?m)^PSVR2_ACCEL_FUSION=1$' -and $e -cmatch '(?m)^XRT_LOG=info$' -and $e.Contains("PSVR2_DRIVER_LOG_DIR=$logs`n") -and $e -cnotmatch 'HAND_TRACKING|GAMEPAD|RECORD|TEST_' -and $e -notmatch "`r") 'driver-settings.env as on Linux'
    Test-That ($say -match 'gamepad for flat games .*not available on Windows yet' -and $say -notmatch 'ASYNC|WAYVR|WayVR') "the gamepad: said to be missing; ASYNC and WAYVR: not options here"
    Test-That ($say -match '3D hands, profile veil' -and (Text (Get-Item "$logs\hand-view-*.log").FullName) -match '--profile veil') '3D hands started'
    Test-That ((Get-Item -LiteralPath "$plugin\resources\rendermodels\playstation_vr2_sense_left").Attributes -band [IO.FileAttributes]::ReparsePoint) "Sony's models linked"
    Test-That ($say -match 'would disconnect the left Sense controller \(AABBCCDDEEFF\)' -and $say -notmatch 'disconnect the right') 'only the connected controller is disconnected'
    Test-That ((Text (Get-Item "$logs\steamvr-????????-??????.log").FullName) -match 'v0-standin' -and @(Get-Item "$logs\report-*.tar.gz").Count -eq 1 -and @(Get-Item "$logs\steamvr-*-vrclient_game.txt").Count -eq 1) 'logs collected, one file to send'
    Test-That ($say -match '== v0-standin|driver build v0-standin' -and $say -match '\[ok\] 1 Headset opened') 'summary printed'
    Test-Back 'after the session'
}
$tests['recordings start SteamVR directly'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; RECORD_DATASET = '1'; RECORD_SLAM = '1'; RECORD_CAMERA = '1'; TRACKING = '1'; POSELOG = '1'; JITTER_CHECK = '1'; GAME = "$root\app\my app.exe"; ROOM_SETUP = '1'; PLAY_AREA = '3'; SCALE = '110'; LOG_LEVEL = 'debug'; SONY_PROPS = 'all'; ROOM_FORGET = '1'; HAND_VIEW = '0'; BASALT = '1' }
    $o = $script:out
    Test-That (Wait-For { Test-Path -LiteralPath "$root\vrlaunch.txt" } 60) 'Room Setup opened'
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'our driver in'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"
    Test-That ($p.WaitForExit(90000) -and $p.ExitCode -eq 0) 'exit 0'
    $e = Text "$root\vrserver-env.txt"; $say = Text $o
    foreach ($x in 'OVRD_PLAY_AREA_SIZE=0', 'XRT_COMPOSITOR_SCALE_PERCENTAGE=110', 'PSVR2_LOG=debug', 'OVRN_SONY_PROPS=all', 'PSVR2_RECORD_CAMERA_HZ=30', 'PSVR2_POSE_FILTER=1', 'OVRD_PSSENSE_RENDER_MODELS=1') { Test-That ($e -cmatch "(?m)^$([regex]::Escape($x))\r?$") "SteamVR gets $x" }
    foreach ($x in 'PSVR2_RECORD_SLAM_RAW=.*\\slamraw-', 'PSVR2_RECORD_CAMERA=.*\\camera-', 'CONSTELLATION_TRACKER_DATA_RECORDER_OUTPUT=.*\\dataset-', 'PSVR2_RECORD_FILE=.*\\record-.*-filter1\.csv', 'PSSENSE_RECORD_FILE=.*\\sense-') { Test-That ($e -cmatch "(?m)^$x") "SteamVR gets $x" }
    Test-That ((Text "$root\steam-calls.txt").Trim() -eq 'vrstartup') 'started directly, not through Steam'
    Test-That (-not (Test-Path "$env:LOCALAPPDATA\PSVR2-DriverKit\driver-settings.env")) 'a Room Setup start leaves the kept settings alone'
    Test-That ((Text (Get-Item "$logs\steamvr-frames-*-summary.txt").FullName) -match 'summary after Ctrl\+C') 'the recording tools end on Ctrl+C and write their summary'
    Test-That ((Text (Get-Item "$logs\steamvr-cpu-*-summary.txt").FullName) -match 's sampled; per thread') 'CPU per thread sampled'
    Test-That ((Text (Get-Item "$logs\steamvr-*-game.txt").FullName) -match 'app: ') 'the game ran'
    Test-That ($say -match 'Basalt referee .*not available on Windows yet' -and $say -match 'not in this kit, so not recorded: .*run-with-frame-log.ps1') 'what is missing is said'
    Test-That ($say -match '== Jitter check') 'jitter check printed'
    Test-That ($say.IndexOf('SteamVR loaded our driver') -gt 0 -and $say.IndexOf('SteamVR loaded our driver') -lt $say.IndexOf('my app.exe')) 'the driver is looked at before the game starts, not after'
    Test-That ($say -match "the room isn't anchored yet") "Room Setup without an anchored room: how to anchor it"
    Test-Back 'after recordings'
    Reset-World; Put "$root\behave.txt" 'anchored'; $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; ROOM_SETUP = '1' }; $o = $script:out
    $null = Wait-For { Test-Path -LiteralPath "$root\vrlaunch.txt" } 60; Start-Sleep 3; $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; $null = $p.WaitForExit(60000)
    Test-That ((Text $o) -match 'opening Room Setup' -and (Text $o) -notmatch 'anchored yet') 'with one: no hint'
}
$tests['Ctrl+C'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'vrserver running' }) 'running'
    Test-That (Send-Console $p 'CtrlC') 'Ctrl+C sent'
    Test-That ($p.WaitForExit(60000) -and $p.ExitCode -eq 0 -and (Text $o) -match 'Interrupted, stopping SteamVR' -and (Text $o) -match '== Stages') 'Ctrl+C stops SteamVR, cleans up and still summarizes'
    Test-Back 'after Ctrl+C'
}
$tests['killed'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'vrserver running' }) 'running'
    Start-Sleep 2; $p.Kill(); $null = $p.WaitForExit(5000)
    $null = Invoke-Script "$kit\launch-steamvr.ps1" '-Restore'; Test-That ($code -eq 3 -and (Test-Path -LiteralPath $state)) '-Restore while SteamVR runs: 3, and kept for later'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"
    Test-That (Wait-For { -not (Test-Path -LiteralPath $state) }) 'the waiting PowerShell takes the changes back once SteamVR ends'
    Start-Sleep 1; Test-Back 'after a kill'
    # Without it (the PC went off): the next start, or -Restore.
    $null = Invoke-Script "$kit\tools\openvr_paths.ps1" @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state)
    $say = Invoke-Script "$kit\launch-steamvr.ps1" '-Restore'; Test-That ($code -eq 0 -and $say -match 'Restored') '-Restore: 0'
    Test-Back 'after -Restore'
}
$tests['SteamVR crashes'] = {
    Put "$root\behave.txt" 'crash'
    $say = Invoke-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }
    Test-That ($code -eq 0) 'exit 0'
    Test-Back "after a crash (SteamVR's safe mode blocked every driver)"
    Reset-World; Put "$root\behave.txt" 'user-changes'; $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    $null = Wait-For { (Text $o) -match 'vrserver running' }; $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; $null = $p.WaitForExit(60000)
    Test-That ((Setting (Read-Json $settings) 'steamvr' 'preferredRefreshRate') -eq 72) 'a setting the player changed in SteamVR meanwhile stays'
}
$tests['stop-steamvr'] = {
    $stop = "$dev\windows\stop-steamvr.ps1"
    $null = Invoke-Script $stop; Test-That ($code -eq 0) 'nothing runs: 0'
    $on = { Put "$root\behave.txt" $args[0]; $script:started += [DkNative]::Start("$vr\bin\win64\vrstartup.exe", 'x', $root, $null, $null); $null = Wait-For { Test-Running 'vrserver' }; Start-Sleep 2 }
    & $on 'ignore-close'; $say = Invoke-Script $stop @() @{ STOP_WAIT = '2'; TERM_WAIT = 'abc' }
    Test-That ($code -eq 0 -and $say -match 'ended by force' -and -not (Test-Running 'vrserver', 'vrmonitor', 'vrcompositor')) "a SteamVR that won't close is ended by force (and TERM_WAIT=abc is only mentioned: $($say -match "TERM_WAIT=abc isn't a number"))"
    & $on 'no-monitor'; $say = Invoke-Script $stop @() @{ TERM_WAIT = '1' }
    Test-That ($code -eq 0 -and $say -match "isn't running, so nothing can close SteamVR properly" -and -not (Test-Running 'vrserver')) "without SteamVR's window too"
}
$tests['refusals'] = {
    $l = "$kit\launch-steamvr.ps1"
    $say = Invoke-Script $l @() @{ MONADO_BUILD = "$root\nothing" }; Test-That ($code -eq 1 -and $say -match '\[!!\] no SteamVR driver in') 'no driver'
    $say = Invoke-Script $l @() @{ MONADO_BUILD = $build; STEAMVR_DIR = 'C:\nowhere' }; Test-That ($code -eq 1 -and $say -match '\[!!\] SteamVR not found') 'no SteamVR'
    $dll = "$plugin\bin\win64\driver_monado_psvr2.dll"; $good = [IO.File]::ReadAllBytes($dll)
    $bad = [byte[]] $good.Clone(); $pe = [BitConverter]::ToInt32($bad, 0x3C); $rva = [BitConverter]::ToInt32($bad, $pe + 0x28)
    # The entry point's place in the file, and an instruction that crashes there.
    $s = $pe + 0x18 + [BitConverter]::ToInt16($bad, $pe + 0x14)
    foreach ($i in 0..([BitConverter]::ToInt16($bad, $pe + 6) - 1)) { $h = $s + 40 * $i; $va = [BitConverter]::ToInt32($bad, $h + 12); if ($rva -ge $va -and $rva -lt $va + [BitConverter]::ToInt32($bad, $h + 16)) { $at = $rva - $va + [BitConverter]::ToInt32($bad, $h + 20) } }
    $bad[$at] = 0x0F; $bad[$at + 1] = 0x0B; [IO.File]::WriteAllBytes($dll, $bad)
    $say = Invoke-Script $l @() @{ MONADO_BUILD = $build }; Test-That ($code -eq 1 -and $say -match 'fails while it''s loaded|crashes when it''s loaded') 'a driver that crashes when it is loaded'
    $bad = [byte[]] $good.Clone(); $t = [Text.Encoding]::GetEncoding(28591).GetString($bad); $i = $t.IndexOf('api-ms-win-core-'); $bad[$i] = [byte][char]'z'; [IO.File]::WriteAllBytes($dll, $bad)
    $say = Invoke-Script $l @() @{ MONADO_BUILD = $build }; Test-That ($code -eq 1 -and $say -match 'a library that .* needs isn''t there') 'a missing library'
    [IO.File]::WriteAllBytes($dll, $good)
    $say = Invoke-Script $l @() @{ MONADO_BUILD = $build; RECORD_HANDS = '1'; RECORD_HANDS_SECONDS = '9999999' }; Test-That ($code -eq 1 -and $say -match 'needs \d+ GB') 'RECORD_HANDS without the space'
    Test-That ((Text $vrpath) -ceq $pathsText -and (Text $settings) -ceq $settingsText -and -not (Test-Path "$root\steam-calls.txt")) 'nothing changed or started by any of them'
}
$tests['launch-dev'] = {
    $d = "$dev\windows\launch-dev.ps1"
    $say = Invoke-Script $d @() @{ DEV_BUILD = "$root\nothing" }; Test-That ($code -eq 1 -and $say -match 'No SteamVR driver in') 'no build: 1'
    $p = Start-Script $d @('-Record', '-RecordCamera') @{ DEV_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'vrserver running' }) 'runs, in the repository''s layout'
    $null = Invoke-Script "$dev\windows\stop-steamvr.ps1"; Test-That ($p.WaitForExit(60000) -and $p.ExitCode -eq 0) 'exit 0'
    $e = Text "$root\vrserver-env.txt"; Test-That ($e -match '(?m)^CONSTELLATION_TRACKER_DATA_RECORDER_OUTPUT=.*\\dev repo\\logs\\dataset-' -and $e -match '(?m)^PSVR2_RECORD_CAMERA=') '-Record and -RecordCamera'
}
$tests['launch-openxr'] = {
    $l = "$kit\launch-openxr.ps1"; $app = "$root\app\my app.exe"; $with = @{ MONADO_BUILD = $build; JITTER_CHECK = '1' }
    $say = Invoke-Script $l @($app, '-g', 'Vulkan2', 'two words', 'busy') $with
    Test-That ($code -eq 7) "the app's exit code: $code"
    Test-That ($say.Contains("app: -g|Vulkan2|two words|busy runtime $build\openxr_monado.json")) 'its arguments and our runtime'
    Test-That ((Text (Get-Item "$logs\monado-????????-??????.log").FullName) -match 'console input! exiting' -and $say -notmatch 'by force') 'the service ended on a key'
    Test-That ($say -match '(?s)CPU per thread:.*?\n +my app +[^\n]*? CPU +(\d+)' -and [int] $Matches[1] -gt 20) "CPU per thread: $(($say -split 'CPU per thread:')[-1])"
    $e = Text "$root\service-env.txt"; Test-That ($e -match '(?m)^PSVR2_REFRESH_HZ=89.91' -and $e -match '(?m)^XRT_LOG=info' -and $e -match '(?m)^PSVR2_RECORD_FILE=.*-openxr.csv' -and $e -match '(?m)^U_PACING_APP_LOG=debug') "the service's settings"
    $p = Start-Script $l @($app, 'wait') @{ MONADO_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'app: wait' }) 'app runs'
    $null = Send-Console $p 'CtrlC'; Test-That ($p.WaitForExit(40000) -and $p.ExitCode -eq 130 -and -not (Test-Running 'monado-service')) 'Ctrl+C: app and service end, 130'
    Put "$root\behave.txt" 'service-dies'; $say = Invoke-Script $l @($app) @{ MONADO_BUILD = $build }; Test-That ($code -eq 1 -and $say -match 'exited during startup' -and $say -match 'no Vulkan') 'a service that dies: its last lines, 1'
    $null = Invoke-Script $l @("$root\nope.exe"); Test-That ($code -eq 1) 'no such app: 1'
    Put "$root\behave.txt" ''
    $s = [DkNative]::Start("$build\bin\monado-service.exe", 'x', $root, $null, $null); $script:started += $s
    $say = Invoke-Script $l @($app) @{ MONADO_BUILD = $build }; Test-That ($code -eq 1 -and $say -match 'already running') 'another service: refused'
    $null = Stop-Quiet $s 'Key'
}
$tests['run-test'] = {
    $say = Invoke-Script "$kit\run-test.ps1" @('2') @{ MONADO_BUILD = $build }; Test-That ($code -eq 1 -and $say -match 'Sense right controller not found' -and $say -match 'Run anyway') 'a check failed and nobody answers: 1'
    Put "$root\devices.txt" ((Text "$root\devices.txt").Replace("`n0|HID", "`n1|HID"))
    $say = Invoke-Script "$kit\run-test.ps1" @('2') @{ MONADO_BUILD = $build }
    Test-That ($code -eq 0 -and $say -match 'monado-service exited \(code 0\)' -and $say -match '\[ok\] 1 Headset opened') 'runs for the time given, then summarizes'
    Test-That ((Text "$root\service-env.txt") -match '(?m)^PSSENSE_LOG=debug') 'debug logs'
}
$tests['summarize'] = {
    $say = Invoke-Script "$kit\summarize.ps1" @("$root\nope.log"); Test-That ($code -eq 1 -and $say -match 'ERROR') 'no such log: 1'
    $log = "$root\20261224-120000.log"
    $l = @(' INFO [log] ovrn: driver build v0.4-12-gabc', 'DEBUG [psvr2] PS VR2 HMD', 'Re-centered SLAM space on the first pose', 'WARN [x] slow 12.5 ms', 'WARN [x] slow 99 ms', 'ERROR [y] USB stream stopped: ep 3', 'camera 1 pose position 0.1 0.2',
        'startup: driver: Init begins (mono 1000.0 ms)', 'startup: headset open (mono 1520.6 ms)', 'SLAM reset (3): 0.42 m jump, 12.3 s in, headset worn, moving (0.4 m/s)', 'SLAM reset (4): 0.1 m jump, 3.0 s in, headset not worn, still (0)',
        'ovrn: headset wear sensor at the start: worn', 'ovrn: headset presence in the last 30 s: 1 change', 'LD stats: 60 fps ts host-now -3.1ms', 'LD stats: 60 fps ts host-now -3.1ms', 'LD stats: 60 fps ts host-now +1.0ms', 'Room: anchored in 5022',
        'Pose stats: SLAM 200/s', 'Device scan: 054c:0e45 bluetooth', 'Send stats: 60/s', 'Exposure timestamp jitter: 12 us', 'Clock model drifted -120000ns', 'Clock model drifted 300000ns', 'Transitioning from search phase 4 -> 5', 'Transitioning from search phase 9 -> 10',
        'Count calibration done: 12 us', '[left] Count hold: high LED drift 70 ppm', 'Count drift from 3 to 4', 'BG stats: 1', 'Unknown VD entry type 7', 'Unknown VD entry type 7', 'x FINAL 12 0 pos 1 2 2 flags 3 0', 'x FINAL 13 0 pos 0 0 4 flags 0 0',
        'ovrn: controller compatibility: touch', 'Tracker report: 4 blobs', 'Tracker report device 0: searches 10 found 8, fast path 100, refinement failed 1, rejected by IMU up 2 / gyro 3, accepted 700', 'Tracker report device 1: searches 5 found 0, fast path 0, refinement failed 0, rejected by IMU up 0 / gyro 0, accepted 0',
        'USB shutdown: ep 8 had already stopped', 'Found pose for device 0', 'LEDs per camera [3 0 0 0]')
    [IO.File]::WriteAllLines($log, [string[]] $l)
    $ours = Invoke-Script "$kit\summarize.ps1" @($log); Test-That ($code -eq 0 -and $ours -match 'device 0: 140 poses/s') 'summary of a made-up log'
    $bash = @("$env:ProgramFiles\Git\bin\bash.exe", "$env:LOCALAPPDATA\Programs\Git\bin\bash.exe") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ($bash) {
        $n = "$root\20261224-120001.log"; [IO.File]::WriteAllLines($n, [string[]] @('Not loading driver monado_psvr2 because it is disabled in settings', 'Using safe mode', 'WARN a', 'WARN a', 'ERROR b'))
        foreach ($f in $log, $n) {
            [IO.File]::WriteAllText($f, (Text $f).Replace("`r`n", "`n"))
            $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'; $env:LC_ALL = 'C'
            $linux = @(& $bash "$repo\summarize.sh" $f.Replace('\', '/') 2>$null) | ForEach-Object { "$_" }; $env:LC_ALL = $null; $ErrorActionPreference = $old
            $w = @((Invoke-Script "$kit\summarize.ps1" @($f.Replace('\', '/'))).TrimEnd() -split "`r?`n")
            # The one difference in wording, and Linux's Bluetooth service.
            $x = @($linux | Where-Object { $_ -notmatch 'bluetoothd write errors' } | ForEach-Object { $_.Replace('USB/udev, or another runtime holds it', 'USB/WinUSB driver, or another program holds it') })
            $diff = @(Compare-Object $x $w -SyncWindow 0 -CaseSensitive)
            Test-That ($x.Count -gt 60 -and $diff.Count -eq 0) "the same $($x.Count) lines as summarize.sh $($diff | Select-Object -First 4 | ForEach-Object { "`n   $($_.SideIndicator) $($_.InputObject)" })"
        }
    } else { Write-Host 'SKIPPED: no Git Bash here to compare with summarize.sh' }
}
$tests['install-recolor'] = {
    $r = "$dev\windows\install-recolor.ps1"; $have = "$env:LOCALAPPDATA\PSVR2-DriverKit\recolor"; $d = "$root\downloads"; $z = "$root\zip"
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    Put "$z\ort\onnxruntime-win-x64-1.32.0\include\onnxruntime_cxx_api.h" 'h'; Put "$z\ort\onnxruntime-win-x64-1.32.0\lib\onnxruntime.dll" 'd'; Put "$z\ort\onnxruntime-win-x64-1.32.0\VERSION_NUMBER" "1.32.0`n"
    Put "$z\web\onnxruntime_ep_webgpu\onnxruntime_providers_webgpu.dll" 'w'; Put "$z\web\onnxruntime_ep_webgpu\__init__.py" ''; Put "$d\ddcolor-tiny-256-b2.onnx" 'model'
    [IO.Compression.ZipFile]::CreateFromDirectory("$z\ort", "$d\ort.zip"); [IO.Compression.ZipFile]::CreateFromDirectory("$z\web", "$d\webgpu.zip")
    $sha = { @(Get-ChildItem $d -Exclude sha.txt | ForEach-Object { "$($_.Name)=$((Get-FileHash -LiteralPath $_.FullName).Hash)" }) -join "`n" }
    Put "$d\sha.txt" (& $sha)
    $null = Invoke-Script $r '-Check'; Test-That ($code -eq 1 -and -not (Test-Path $have)) '-Check: missing, 1, nothing made'
    $say = Invoke-Script $r; Test-That ($code -eq 0 -and (Test-Path "$have\onnxruntime\lib\onnxruntime.dll") -and (Text "$have\webgpu\VERSION").Trim() -eq '0.6.0' -and (Test-Path "$have\model\ddcolor-tiny-256-b2.onnx")) 'installs all three'
    $null = Invoke-Script $r '-Check'; Test-That ($code -eq 0) '-Check: all there, 0'
    Remove-Item "$have\model\ddcolor-tiny-256-b2.onnx"; Put "$d\ddcolor-tiny-256-b2.onnx" 'changed'
    $say = Invoke-Script $r; Test-That ($code -eq 1 -and $say -match "doesn't match its SHA-256" -and -not (Test-Path "$have\model\ddcolor-tiny-256-b2.onnx")) 'a changed download is refused'
}
$tests['Python helpers'] = {
    $py = Find-Python
    if (-not $py) { Write-Host 'SKIPPED: no Python here'; return }
    $csv = "$root\labels.csv"; $code = "import sys, time; sys.argv = ['x', r'$csv']; time.sleep = lambda s: None; import runpy; runpy.run_path(r'$dev\windows\gesture_prompts_windows.py', run_name='__main__')"
    $env:GESTURE_PROMPTS_SILENT = '1'; $env:GESTURE_PROMPTS_SET = 'fist'; $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { $said = & $py -I -c $code 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $old; $env:GESTURE_PROMPTS_SILENT = $null; $env:GESTURE_PROMPTS_SET = $null }
    $rows = @([IO.File]::ReadAllLines($csv))
    $now = [Diagnostics.Stopwatch]::GetTimestamp() * (1e9 / [Diagnostics.Stopwatch]::Frequency); $first = [double] ($rows[1] -split ',')[0]
    Test-That ($rows[0] -eq 'start_ns,end_ns,hand,gesture,orientation' -and $rows.Count -gt 20 -and $rows[1] -match ',left,open,any$') "gesture prompts: $($rows.Count - 1) labels"
    Test-That ([Math]::Abs($now - $first) -lt 60e9) 'their times are on the driver''s clock (QueryPerformanceCounter)'
    # The analyses, on a made-up head turning back and forth, 1000 poses and 90 frames a second.
    if (-not (Find-Python -NumPy)) { Write-Host 'SKIPPED: no numpy here'; return }
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { $said = & (Find-Python -NumPy) -I "$PSScriptRoot\check_analysis.py" "$dev\analysis" $root 2>&1 | ForEach-Object { "$_" } } finally { $ErrorActionPreference = $old }
    $said | ForEach-Object { Test-That ($_ -like 'ok *') "analysis: $_" }
    Test-That (@($said).Count -eq 6) 'analysis: all six ran'
}

try {
    # The kit as the app's package has it, and the repository's layout.
    New-Item -ItemType Directory -Force "$kit\tools", "$kit\analysis\jitter", "$dev\windows", "$dev\tools", "$dev\analysis\jitter", "$build\bin", "$vr\bin\win64", "$steam\logs", "$plugin\bin\win64", "$root\app", "$sony\resources\rendermodels\playstation_vr2_sense_left", "$sony\resources\rendermodels\playstation_vr2_sense_right" | Out-Null
    Copy-Item "$windows\launch-steamvr.ps1", "$windows\launch-openxr.ps1", "$windows\run-test.ps1", "$windows\summarize.ps1" $kit
    Copy-Item "$windows\driverkit-common.ps1", "$windows\openvr_paths.ps1", "$windows\stop-steamvr.ps1", "$windows\send-console.ps1", "$windows\cpusample.ps1", "$windows\gesture_prompts_windows.py", "$repo\tools\gesture_prompts.py" "$kit\tools"
    Copy-Item "$windows\*.ps1", "$windows\gesture_prompts_windows.py" "$dev\windows"; Copy-Item "$repo\tools\gesture_prompts.py" "$dev\tools"
    foreach ($a in "$kit\analysis", "$dev\analysis") { Copy-Item "$repo\analysis\steamvr_*.py", "$repo\analysis\sync_check.py", "$repo\analysis\xr_frame_log.py" $a; Copy-Item "$repo\analysis\jitter\logjitter.py" "$a\jitter" }
    $cs = [IO.File]::ReadAllText("$PSScriptRoot\stand-ins.cs"); $refs = 'System.Core', 'System.Drawing', 'System.Windows.Forms', 'System.Web.Extensions'
    Add-Type -TypeDefinition $cs -ReferencedAssemblies $refs -OutputAssembly "$root\gui.exe" -OutputType WindowsApplication
    Add-Type -TypeDefinition $cs -ReferencedAssemblies $refs -OutputAssembly "$root\console.exe" -OutputType ConsoleApplication
    foreach ($f in "$steam\steam.exe", "$vr\bin\win64\vrstartup.exe", "$vr\bin\win64\vrserver.exe", "$vr\bin\win64\vrmonitor.exe", "$vr\bin\win64\vrcompositor.exe") { Copy-Item "$root\gui.exe" $f }
    foreach ($f in "$build\bin\monado-service.exe", "$build\bin\psvr2-hand-view.exe", "$root\app\my app.exe") { Copy-Item "$root\console.exe" $f }
    foreach ($t in 'vrframetiming', 'vrposelog', 'vrposeprobe', 'vrhandlog', 'vrlaunch') { Copy-Item "$root\console.exe" "$kit\tools\$t.exe" }
    Copy-Item "$env:SystemRoot\System32\version.dll" "$plugin\bin\win64\driver_monado_psvr2.dll"
    Put "$plugin\driver.vrdrivermanifest" '{"name":"monado_psvr2"}'; Put "$sony\driver.vrdrivermanifest" '{"name":"playstation_vr2"}'; Put "$root\other driver\driver.vrdrivermanifest" '{"name":"other"}'
    Put "$sony\resources\icons\playstation_vr2_sense_left.svg" ''; Put "$build\openxr_monado.json" '{}'
    . "$dev\windows\driverkit-common.ps1"; Import-DkNative

    foreach ($t in $tests.Keys) {
        if ($Only -and $t -notlike "*$Only*") { continue }
        Write-Host "`n== $t"
        Reset-World
        try { & $tests[$t] } catch { Test-That $false "$t stopped: $_ $($_.ScriptStackTrace)" }
        if ($script:failed -and $Keep) { break }
    }
} finally {
    # Whatever a failed test left running: only what runs from the scratch folder, by id.
    [IO.File]::WriteAllText("$root\quit", ''); [IO.File]::WriteAllText("$root\stop-steam", '')
    foreach ($p in $script:started) { if (-not $p.HasExited) { try { $p.Kill() } catch { } } }
    Start-Sleep 1
    foreach ($p in @(Get-Process -Name 'steam', 'vrserver', 'vrmonitor', 'vrcompositor', 'vrstartup', 'monado-service', 'my app', 'psvr2-hand-view', 'vrframetiming', 'vrposelog', 'vrposeprobe', 'vrhandlog' -ErrorAction SilentlyContinue)) {
        $f = try { $p.MainModule.FileName } catch { '' }
        if ($f -and $f.StartsWith("$root\", [StringComparison]::OrdinalIgnoreCase)) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    }
    foreach ($n in $names) { [Environment]::SetEnvironmentVariable($n, $saved[$n]) }
    $realAfter = @($real | ForEach-Object { if (Test-Path -LiteralPath $_) { (Get-FileHash -LiteralPath $_).Hash } })
    Test-That (($realBefore -join ' ') -eq ($realAfter -join ' ')) "this PC's own openvrpaths.vrpath and steamvr.vrsettings weren't touched"
    if (-not $Keep) {
        # The links to Sony's (stand-in) folders first: only the links.
        Get-ChildItem -LiteralPath "$plugin\resources" -Recurse -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint } | ForEach-Object { [IO.Directory]::Delete($_.FullName) }
        foreach ($try in 1..5) { try { Remove-Item -LiteralPath $root -Recurse -Force; break } catch { Start-Sleep 2 } }
    } else { Write-Host "kept: $root" }
}
Write-Host "`n$($script:passed) passed, $($script:failed) failed"
exit $(if ($script:failed) { 1 } else { 0 })
