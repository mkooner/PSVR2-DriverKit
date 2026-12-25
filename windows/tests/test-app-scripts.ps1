# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
#
# Tests the app's scripts end to end without SteamVR, Steam, a headset or a driver: the scripts run from a copy in a scratch
# folder (with spaces in its name) against stand-ins (stand-ins.cs) and made-up files, with LOCALAPPDATA redirected. This
# PC's own files are only compared before and after. Programs are only ended by the id this test, or a script in the
# scratch folder, started.
#
#   test-app-scripts.ps1 [-Only <part of a test's name>[,<another>...]] [-Keep]

#Requires -Version 5.1
param ([string[]] $Only = @(), [switch] $Keep)
$ErrorActionPreference = 'Stop'
$Only = @($Only | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ }) # (powershell -File gives a list as one text)
$windows = Split-Path $PSScriptRoot; $repo = Split-Path $windows
$root = Join-Path ([IO.Path]::GetTempPath()) "dk scripts test $PID"
$realPath = "$env:LOCALAPPDATA\openvr\openvrpaths.vrpath"
$real = @($realPath) + @(try { @(([IO.File]::ReadAllText($realPath) | ConvertFrom-Json).config)[0] + '\steamvr.vrsettings' } catch { })
$realBefore = @($real | ForEach-Object { if (Test-Path -LiteralPath $_) { (Get-FileHash -LiteralPath $_).Hash } })
$names = 'LOCALAPPDATA', 'PSVR2_TEST_ROOT', 'STEAM_ROOT', 'STEAMVR_DIR', 'MONADO_BUILD', 'VR_PATHREG_OVERRIDE', 'XR_RUNTIME_JSON', 'STOP_WAIT', 'TERM_WAIT', 'RECOLOR_DIR', 'DEV_BUILD', 'PSVR2_TEST_SESSION'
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
# A start that has to end now that SteamVR was stopped (the stand-in runs on for 15 minutes otherwise): if it does not, that is a
# failure, with what it said.
function Wait-End([Diagnostics.Process] $Process, [string] $Output, [string] $What) {
    if ($Process.WaitForExit(150000)) { return }
    Test-That $false "${What}: the script did not end. It said:`n$(Text $Output)"
}
function Reset-World {
    # What the test before started first: it may still hold its files.
    foreach ($p in $script:started) {
        if ($p.HasExited -or $p.WaitForExit(150000)) { continue }
        # Its SteamVR is stopped too, or every test after this one fails as well.
        $name = $p.ProcessName; Put "$root\quit" ''; if (-not $p.WaitForExit(60000)) { $p.Kill(); $null = $p.WaitForExit(5000) }
        throw "a program of the test before still ran: $($p.Id) $name"
    }
    foreach ($f in "$state.running", "$state.lock") { if (-not (Wait-For { -not (Test-Path -LiteralPath $f) } 20)) { throw "$f is still held" } }
    foreach ($f in 'quit', 'restart', 'behave.txt', 'steam-calls.txt', 'stop-steam', 'session.vrpath', 'session.vrsettings', 'vrlaunch.txt', 'vrserver-env.txt', 'steam-env.txt', 'service-env.txt') { Remove-Item -LiteralPath "$root\$f" -ErrorAction SilentlyContinue }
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
function Wait-For([scriptblock] $What, [int] $Seconds = 120) { $end = (Get-Date).AddSeconds($Seconds); while ((Get-Date) -lt $end) { if (& $What) { return $true }; Start-Sleep -Milliseconds 200 }; return $false }
function Setting($Data, [string] $Section, [string] $Key) { if ($Data.ContainsKey($Section) -and $Data[$Section].ContainsKey($Key)) { $Data[$Section][$Key] } else { '(none)' } }
# Only vrstartup, which stays until End-Startup: a SteamVR that is just starting, the smallest one that counts as running.
function Start-Startup { Remove-Item -LiteralPath "$root\quit" -ErrorAction SilentlyContinue; Put "$root\behave.txt" 'startup-hangs'; $script:started += [DkNative]::Start("$vr\bin\win64\vrstartup.exe", 'x', $root, $null, $null); if (-not (Wait-For { Test-Running 'vrstartup' } 20)) { throw 'the stand-in for vrstartup did not start' } }
function End-Startup { Put "$root\quit" ''; if (-not (Wait-For { -not (Test-Running 'vrstartup') } 20)) { throw 'the stand-in for vrstartup did not end' } }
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
    Test-That (@(Get-ChildItem "$dev\logs\chaperone_info*").Count -eq 0) 'no room setup there: no copy, and no error'
    Reset-World; Put "$steam\config\chaperone_info.vrchap" 'room 1'; $null = Invoke-Script $o $start; Put "$steam\config\chaperone_info.vrchap" 'room 2'; $null = Invoke-Script $o $end
    Test-That ($code -eq 0 -and (Text "$dev\logs\chaperone_info.vrchap.backup-t1") -ceq 'room 1' -and (Text "$steam\config\chaperone_info.vrchap") -ceq 'room 2') 'the room setup: copied to the same place, never written back'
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
    Test-That ($code -eq 2 -and $say -match 'switch playstation_vr2 on' -and $say -match 'every other add-on' -and $say -match 'Refresh Rate and Render Resolution' -and @(Get-ChildItem "$state.unreadable-*").Count -eq 1 -and (Text $settings) -ceq $ours) 'record and copy damaged: 2, set aside, and what to do by hand'

    Reset-World; $null = Invoke-Script $o $start; Remove-Item -LiteralPath $state; $say = Invoke-Script $o $end
    Test-That ($code -eq 0 -and $say -match 'is gone; its copy is used' -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText -and @(Get-ChildItem "$state*").Count -eq 0) 'the record gone: its copy is used, not "nothing to do"'
    Reset-World; $null = Invoke-Script $o $start; Remove-Item -LiteralPath $state; $null = Invoke-Script $o $start; $c1 = $code; $null = Invoke-Script $o $end
    Test-That ($c1 -eq 0 -and $code -eq 0 -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText) 'the next start does that first too'

    # Steam's folder isn't there (its drive): nothing is said to be restored that isn't, and it is once the folder is back.
    Reset-World; $null = Invoke-Script $o $start; Rename-Item -LiteralPath "$steam\config" 'config-away'
    try { $say = Invoke-Script $o $end } finally { Rename-Item -LiteralPath "$steam\config-away" 'config' }
    Test-That ($code -eq 2 -and $say -match "settings not restored: .*isn't there" -and $say -notmatch "Restored SteamVR's settings" -and (Test-Path -LiteralPath $state)) "Steam's config folder missing: 2, said, the record is kept"
    $null = Invoke-Script $o $end; Test-That ($code -eq 0 -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText -and -not (Test-Path -LiteralPath $state)) 'and all back once it is there again'

    # SteamVR crashed: our driver couldn't switch the Facet renderer on again itself.
    Reset-World; $null = Invoke-Script $o $start; $d = Read-Json $settings
    $d['steamvr']['useFacetRenderer'] = $false; $d['driver_monado_psvr2']['facetRendererTurnedOffByDriver'] = $true; Write-FileText $settings (ConvertTo-JsonText $d)
    $null = Invoke-Script $o $end; $d = Read-Json $settings
    Test-That ($code -eq 0 -and (Setting $d 'steamvr' 'useFacetRenderer') -eq $true -and (Setting $d 'driver_monado_psvr2' 'facetRendererTurnedOffByDriver') -eq '(none)') "after a crash the player's useFacetRenderer is on again"
    Reset-World; $null = Invoke-Script $o $start; $d = Read-Json $settings; $d['steamvr']['useFacetRenderer'] = $false; Write-FileText $settings (ConvertTo-JsonText $d)
    $null = Invoke-Script $o $end; Test-That ((Setting (Read-Json $settings) 'steamvr' 'useFacetRenderer') -eq $false) 'switched off by the player: stays off'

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
$tests['SteamVR starts during the put-back'] = {
    $o = "$dev\windows\openvr_paths.ps1"; $start = @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state, '-RefreshHz', '89.91', '-Session', 'a'); $end = @('end', '-State', $state)
    $null = Invoke-Script $o $start; $ours = Text $settings
    Start-Startup; $say = Invoke-Script $o $end; $c1 = $code; $null = Invoke-Script $o $start; $c2 = $code; End-Startup
    Test-That ($c1 -eq 3 -and $say -match 'SteamVR is running' -and $c2 -eq 2 -and (Text $settings) -ceq $ours -and (Test-Path -LiteralPath $state)) 'vrstartup alone counts as running: end 3, start 2, nothing changed'
    # The settings are in use, so the put-back takes a while, and SteamVR starts in it.
    $h = [IO.File]::Open($settings, 'Open', 'ReadWrite', 'None'); $p = Start-Script $o $end; $out1 = $script:out
    try { $list = Wait-For { (Text $vrpath) -ceq $pathsText } 30; Start-Startup } finally { $h.Dispose() }
    $null = $p.WaitForExit(60000); $say = Text $out1
    Test-That ($list -and $p.ExitCode -eq 3 -and $say -match 'started while its setup was being put back' -and $say -notmatch 'Restored' -and (Test-Path -LiteralPath $state)) "started in between: 3, not called restored, the record is kept: $say"
    Put $settings $ours; End-Startup # it had read our values, and writes them when it closes
    $say = Invoke-Script $o $end
    Test-That ($code -eq 0 -and [regex]::Matches($say, 'Restored').Count -eq 2 -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText -and -not (Test-Path -LiteralPath $state)) 'and all is back the next time'

    # The one that waits: from an open PowerShell window the launcher's process goes on, its lock says that it is done.
    Reset-World; $null = Invoke-Script $o $start; $lock = Enter-Lock "$state.running" 1
    # (Which program holds the lock doesn't count, and isn't asked: it can be any that hosts PowerShell.)
    $p = Start-Script $o @('guard', '-State', $state, '-Session', 'a'); Start-Sleep 14
    Test-That (-not $p.HasExited -and (Test-Path -LiteralPath $state)) 'the waiting PowerShell leaves a start that still runs alone'
    $lock.Dispose(); Test-That ($p.WaitForExit(60000) -and (Text $settings) -ceq $settingsText -and (Text $vrpath) -ceq $pathsText) 'and puts the setup back when that is done, though its window is still open'
    # A lock file that a power cut left there holds nobody up.
    Put "$state.stop" ''; $a = Test-Held "$state.stop"; $h = Enter-Lock "$state.stop" 1; $b = Test-Held "$state.stop"; $h.Dispose()
    Test-That (-not $a -and $b -and -not (Test-Path -LiteralPath "$state.stop")) 'a lock counts while a program has it, not a file that was left over'
}
$tests['another Windows user''s SteamVR'] = {
    $o = "$dev\windows\openvr_paths.ps1"; $null = Invoke-Script $o @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state, '-Session', 'a'); $ours = Text $settings
    Start-Startup; $with = @{ PSVR2_TEST_SESSION = '999'; MONADO_BUILD = $build } # (the scripts take another Windows session for theirs)
    $say = Invoke-Script $o @('end', '-State', $state) $with; Test-That ($code -eq 3 -and $say -match 'running for another user' -and (Text $settings) -ceq $ours) 'end: 3, nothing changed'
    $say = Invoke-Script "$kit\launch-steamvr.ps1" @() $with; Test-That ($code -eq 1 -and $say.TrimEnd() -match '\[!!\] SteamVR is running for another user[^\n]*: that user has to close it or sign out first$' -and $say -notmatch 'close it first') 'a start: refused, and says who has to close it'
    $say = Invoke-Script "$kit\launch-openxr.ps1" @("$root\app\my app.exe") $with; Test-That ($code -eq 1 -and $say -match 'for another user[^\n]*holds the headset: that user has to close it or sign out first' -and $say -notmatch 'close it first') 'launch-openxr.ps1: the same'
    $say = Invoke-Script $o @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state, '-Session', 'b') $with; Test-That ($code -eq 2 -and $say -match 'that user has to close it or sign out first' -and (Text $settings) -ceq $ours) 'openvr_paths.ps1 start: the same'
    $say = Invoke-Script "$kit\run-test.ps1" @('1') $with; Test-That ($code -eq 1 -and $say -match 'that user has to close it or sign out first') 'run-test.ps1: the same'
    $say = Invoke-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; Test-That ($code -eq 1 -and $say.TrimEnd() -match '\[!!\] SteamVR is running: close it first$') 'one of this user''s own: close it first'
    $null = Invoke-Script "$dev\windows\stop-steamvr.ps1" @() $with; Test-That ($code -eq 0 -and (Test-Running 'vrstartup')) 'stop-steamvr.ps1 leaves it alone'
    End-Startup; $null = Invoke-Script $o @('end', '-State', $state) $with; Test-That ($code -eq 0 -and (Text $settings) -ceq $settingsText) 'back once it has closed'
}
$tests['the record lost'] = {
    $o = "$kit\tools\openvr_paths.ps1"; $end = @('end', '-State', $state)
    $start = { param($Stamp) @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state, '-RefreshHz', '89.91', '-Session', $Stamp, '-Stamp', $Stamp) }
    $wrote = { $d = Read-Json $settings; $d['LastKnown'] = 1; Write-FileText $settings (ConvertTo-JsonText $d) } # SteamVR has written it
    foreach ($how in 'with the copies', 'without copies', 'Sony''s off by the player') {
        Reset-World
        if ($how -like 'Sony*') { $d = Read-Json $settings; $d['driver_playstation_vr2'] = New-Object2; $d['driver_playstation_vr2']['enable'] = $false; Write-FileText $settings (ConvertTo-JsonText $d) }
        $null = Invoke-Script $o (& $start '20260101-000000'); & $wrote; Put $state 'x'; Put "$state.copy" 'x'
        $null = Invoke-Script $o $end; $c1 = $code
        if ($how -eq 'without copies') { Remove-Item "$logs\*.backup-*" }
        $say = Invoke-Script $o (& $start '20990101-000000'); $d = Read-Json $settings
        Test-That ($c1 -eq 2 -and $code -eq 0 -and (Setting $d 'driver_playstation_vr2' 'enable') -eq $false -and (Setting $d 'driver_monado_psvr2' 'enable') -eq $true -and (Read-Json $vrpath)['external_drivers'][0] -eq $plugin) "${how}: the second start works: $say"
        & $wrote; $null = Invoke-Script $o $end; $d = Read-Json $settings; $p = Read-Json $vrpath; $copy = Read-Json "$logs\steamvr.vrsettings.backup-20990101-000000"
        $off = $how -like 'Sony*'
        Test-That ($code -eq 0 -and ((Setting $d 'driver_playstation_vr2' 'enable') -eq $false) -eq $off -and ((Setting $copy 'driver_playstation_vr2' 'enable') -eq $false) -eq $off -and (Setting $d 'driver_other' 'enable') -ne $false) "${how}: afterwards Sony's is $(if ($off) { 'off, as the player had it' } else { 'on again' }), in the new copy too"
        Test-That ($p['external_drivers'].Count -eq 3 -and $plugin -notin $p['external_drivers'] -and (Setting $d 'driver_monado_psvr2' 'enable') -eq '(none)') "${how}: ours is off the list again"
        if ($how -ne 'without copies') { Test-That ((Setting $d 'steamvr' 'preferredRefreshRate') -eq '(none)' -and [Math]::Abs((Setting $d 'steamvr' 'supersampleScale') - 0.8) -lt 0.001) "${how}: refresh rate and resolution are the player's again" }
    }
    # A damaged record can still say when its session began and which refresh rate it set. (Cut: everything but its end.)
    $cut = { foreach ($f in $state, "$state.copy") { $t = Text $f; Put $f $t.Substring(0, $t.Length - 5) } }
    $lose = { $null = Invoke-Script $o (& $start '20260101-000000'); & $wrote; & $cut; $null = Invoke-Script $o $end; Test-That ($code -eq 2) 'a record cut short: 2, set aside' }
    Reset-World; & $lose; $say = Invoke-Script $o (& $start '20990101-000000')
    Test-That ($code -eq 0 -and $say -match "as in that session's own copy, steamvr\.vrsettings\.backup-20260101-000000") 'which copy is used: said'
    foreach ($x in 'driver playstation_vr2 .*: false -> not set', 'driver other .*: false -> true', 'switch of our driver, monado_psvr2: true -> not set', "refresh rate: 89\.91\d* -> not set", 'resolution \(supersampleScale\): \S+.* -> 0\.8', "driver list: without $([regex]::Escape($plugin))") { Test-That ($say -match $x) "a change it makes is said: $x" }
    $null = Invoke-Script $o $end
    # That session's own copy is gone: an older one, and it says so.
    Reset-World; & $lose; Remove-Item "$logs\*.backup-20260101-000000"; $d = Read-Json $settings; $d['steamvr']['preferredRefreshRate'] = 72; $d['steamvr']['supersampleScale'] = 0.5; $d.Remove('driver_playstation_vr2'); $d['driver_other']['enable'] = $true; $null = $d.Remove('driver_monado_psvr2')
    Write-FileText "$logs\steamvr.vrsettings.backup-20250101-000000" (ConvertTo-JsonText $d); Put "$logs\openvrpaths.vrpath.backup-20250101-000000" $pathsText
    Put "$logs\steamvr.vrsettings.backup-20260601-000000" '{"steamvr":{"preferredRefreshRate":60}}' # a later session's: isn't how it was before the lost one
    $say = Invoke-Script $o (& $start '20990101-000000'); & $wrote; $null = Invoke-Script $o $end; $d = Read-Json $settings
    Test-That ($say -match "own copy, steamvr\.vrsettings\.backup-20260101-000000, isn't there: as in the older steamvr\.vrsettings\.backup-20250101-000000" -and (Setting $d 'steamvr' 'preferredRefreshRate') -eq 72) 'its own copy missing: the older one, and it says so'
    # A rate that isn't the one it set is the player's own.
    Reset-World; & $lose; $d = Read-Json $settings; $d['steamvr']['preferredRefreshRate'] = 119.88; Write-FileText $settings (ConvertTo-JsonText $d)
    $say = Invoke-Script $o (& $start '20990101-000000'); & $wrote; $null = Invoke-Script $o $end; $d = Read-Json $settings
    $hz = Setting $d 'steamvr' 'preferredRefreshRate'; Test-That ($hz -isnot [string] -and [Math]::Abs($hz - 119.88) -lt 0.001 -and $say -notmatch 'refresh rate: ') 'another refresh rate than that session set: stays'
    # Our driver switched off since: the player has set the drivers, so ours stays registered.
    Reset-World; & $lose; $d = Read-Json $settings; $d['driver_monado_psvr2']['enable'] = $false; Write-FileText $settings (ConvertTo-JsonText $d)
    $say = Invoke-Script $o (& $start '20990101-000000'); & $wrote; $null = Invoke-Script $o $end; $d = Read-Json $settings
    Test-That ($say -match 'driver list stays as it is' -and $plugin -in (Read-Json $vrpath)['external_drivers'] -and (Setting $d 'driver_monado_psvr2' 'enable') -eq $false) 'our driver switched off since: the driver list is left alone, and it says so'
    # -Restore has nothing to go by then, but that isn't "nothing to put back".
    Reset-World; & $lose; $aside = @(Get-ChildItem "$state*.unreadable-*"); $is = Text $settings
    $say = Invoke-Script "$kit\launch-steamvr.ps1" '-Restore'
    Test-That ($code -eq 2 -and $aside.Count -eq 2 -and $say.Contains($aside[0].FullName) -and $say.Contains($aside[1].FullName) -and $say -match 'switch playstation_vr2 on' -and (Text $settings) -ceq $is) '-Restore after a lost record: 2, names the files and what to do'
    $null = Invoke-Script $o ($end + '-Session', 'x'); Test-That ($code -eq 0) 'the end of a session that has nothing to do with it: 0'
    $null = Invoke-Script $o (& $start '20990101-000000'); $null = Invoke-Script $o $end; $say = Invoke-Script "$kit\launch-steamvr.ps1" '-Restore'; Test-That ($code -eq 0 -and $say.Trim() -eq '') 'and once a start has dealt with it: nothing to do again'
    # Dealt with once: what the player switches off later is their own choice.
    Reset-World; $null = Invoke-Script $o (& $start '20260101-000000'); Put $state 'x'; Put "$state.copy" 'x'; $null = Invoke-Script $o $end
    $null = Invoke-Script $o (& $start '20990101-000000'); $null = Invoke-Script $o $end
    $d = Read-Json $settings; $d['driver_playstation_vr2'] = New-Object2; $d['driver_playstation_vr2']['enable'] = $false; Write-FileText $settings (ConvertTo-JsonText $d)
    $null = Invoke-Script $o (& $start '20990102-000000'); $null = Invoke-Script $o $end
    Test-That ((Setting (Read-Json $settings) 'driver_playstation_vr2' 'enable') -eq $false) 'switched off by the player after that: stays off'
}
$tests['redirected AppData'] = {
    # A link into a folder named as an app's private copy of AppData: Windows gives the same answer for a file there.
    $o = "$dev\windows\openvr_paths.ps1"; $private = "$root\Packages\Some.App_1\LocalCache\Local\openvr"; $own = "$root\own place\openvr"
    $links = "$root\redirected", "$root\own link"
    Put "$private\openvrpaths.vrpath" $pathsText; Put "$own\openvrpaths.vrpath" $pathsText
    $null = New-Item -ItemType Junction -Path $links[0] -Target $private; $null = New-Item -ItemType Junction -Path $links[1] -Target $own
    try {
        $f = "$($links[0])\openvrpaths.vrpath"; $s = "$f.psvr2-driverkit-session"; $with = @{ VR_PATHREG_OVERRIDE = $f; MONADO_BUILD = $build }
        $clean = { (Text $f) -ceq $pathsText -and (Text $settings) -ceq $settingsText -and @(Get-ChildItem -LiteralPath $private -Force).Count -eq 1 }
        $say = Invoke-Script $o @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $s, '-RefreshHz', '89.91', '-Session', 'a') $with
        Test-That ($code -eq 2 -and $say.Contains("goes to $private instead") -and $say -match 'Nothing was changed' -and (& $clean)) "start: refused, says where the files would go: $say"
        $say = Invoke-Script $o @('end', '-State', $s) $with; Test-That ($code -eq 2 -and $say.Contains("goes to $private instead")) 'end: refused, not "nothing to do"'
        $say = Invoke-Script "$kit\launch-steamvr.ps1" '-Restore' $with; Test-That ($code -eq 2 -and $say.Contains("goes to $private instead") -and (& $clean)) 'launch-steamvr.ps1 -Restore: the same'
        $say = Invoke-Script "$kit\launch-steamvr.ps1" @() $with
        Test-That ($code -eq 1 -and $say.Contains("goes to $private instead") -and (& $clean) -and -not (Test-Path "$root\steam-calls.txt") -and -not (Test-Path "$env:LOCALAPPDATA\PSVR2-DriverKit\driver-settings.env")) 'launch-steamvr.ps1: refused before anything is written or started'
        # The user's own link is no such thing: SteamVR follows it as well.
        $f = "$($links[1])\openvrpaths.vrpath"; $s = "$f.psvr2-driverkit-session"; $with = @{ VR_PATHREG_OVERRIDE = $f }
        $null = Invoke-Script $o @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $s, '-Session', 'a') $with; $c1 = $code; $changed = (Text "$own\openvrpaths.vrpath") -cne $pathsText
        $null = Invoke-Script $o @('end', '-State', $s) $with; Test-That ($c1 -eq 0 -and $changed -and $code -eq 0 -and (Text $f) -ceq $pathsText) "a link of the user's own: works as always"
    } finally { foreach ($l in $links) { [IO.Directory]::Delete($l) } } # only the links
}
$tests['two starts at once'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match '== Settings' }) 'the first starts'
    $say = Invoke-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }
    Test-That ($code -eq 1 -and $say.TrimEnd() -match "\[!!\] DriverKit's SteamVR start is already running[^\n]*$") 'the second: refused in its last line, 1'
    $null = Invoke-Script "$kit\launch-steamvr.ps1" '-Restore'; Test-That ($code -eq 3) '-Restore meanwhile: 3'
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'the first is undisturbed'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Test-That ($p.WaitForExit(150000) -and $p.ExitCode -eq 0) 'and ends as always'
    Test-Back 'after two starts'
}
$tests['the watcher keeps trying'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'vrserver running' }) 'running'
    Start-Sleep 2; $p.Kill(); $null = $p.WaitForExit(5000)
    $h = [IO.File]::Open($state, 'Open', 'ReadWrite', 'None') # its first looks at the record fail
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; $w = { Text (Get-Item "$logs\restore-*.log" -ErrorAction SilentlyContinue).FullName }
    $null = Wait-For { (& $w) -match "can't be read now" } 60
    $h2 = [IO.File]::Open($vrpath, 'Open', 'ReadWrite', 'None'); $h.Dispose(); $null = Wait-For { (& $w) -match 'driver list not restored' } 60
    Test-That (Test-Path -LiteralPath $state) 'not done while the files are in use'
    $h2.Dispose()
    Test-That (Wait-For { -not (Test-Path -LiteralPath $state) } 90) 'done once they are free'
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
    Test-That ($say -notmatch 'would disconnect') 'the controllers stay connected: SteamVR never came up'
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
        Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' } 120) 'SteamVR runs with our driver'; $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Wait-End $p $o "hands $($With.HAND_VIEW)"
        Text (@(Get-Item "$logs\hand-view-*.log" -ErrorAction SilentlyContinue) + @{ FullName = '' })[0].FullName; Text $o }
    $r = & $hands @{ Conf = "HAND_TRACKING=1`nTHEATER_GAMEPAD=0`n" } 'hands-stay load-sony'
    Test-That ($r[0] -match 'hands: --profile veil' -and $r[0] -match 'ended on Ctrl\+C') 'hand tracking on in the settings file: veil; still there after SteamVR: ended with Ctrl+C'
    Test-That ([regex]::Matches($r[1], "loaded Sony's driver although").Count -eq 1) "the warning about Sony's driver: once"
    $r = & $hands @{ HAND_VIEW = 'ink'; PSVR2_HAND_TRACKING = '0' } ''; Test-That ($r[0] -match 'hands: --profile ink') 'HAND_VIEW=ink: that profile'
    $r = & $hands @{ HAND_VIEW = '0'; PSVR2_HAND_TRACKING = '1' } ''; Test-That ($r[1] -match 'SteamVR loaded our driver' -and $r[0] -eq '' -and $r[1] -notmatch '3D hands') 'HAND_VIEW=0: none'
    $r = & $hands @{ PSVR2_HAND_TRACKING = '0'; Conf = "HAND_TRACKING=1`n" } ''; Test-That ($r[1] -match 'SteamVR loaded our driver' -and $r[0] -eq '' -and $r[1] -notmatch '3D hands') 'hand tracking off for this start: none'
}
$tests['launch through Steam'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; REFRESH = '120'; PSVR2_HAND_TRACKING = '1'; OVRN_THEATER_GAMEPAD = '1'; ASYNC = '1'; WAYVR = '1'; XRT_COMPOSITOR_SCALE_PERCENTAGE = '100'; PSVR2_ACCEL_FUSION = '1' }
    $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'our driver in, said so'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Test-That ($code -eq 0) 'stop-steamvr.ps1 from the app: 0'
    Test-That ($p.WaitForExit(150000) -and $p.ExitCode -eq 0) "launch-steamvr.ps1 notices the end and exits 0"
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
$tests['what the driver reads from settings.conf'] = {
    # Those settings are never in the kept file, so that a start from Steam alone gets what DriverKit's Settings tab says now:
    # every one that launch-steamvr.sh leaves out has to be left out here.
    $left = { param($File) $m = [regex]::Match((Text $File), '\^\((OVRN_CAMERA_MODE\|[A-Z0-9_|]+)\)'); $m.Groups[1].Value -split '\|' }
    $linux = & $left "$repo\launch-steamvr.sh"; $ours = & $left "$windows\launch-steamvr.ps1"; $missing = @($linux | Where-Object { $_ -cnotin $ours })
    Test-That ($linux.Count -gt 10 -and -not $missing.Count) "all $($linux.Count) that launch-steamvr.sh leaves out are left out $missing"
    # (OVRN_STEAMVR_INTERNAL, STEAMVR_INTERNAL there, is only on Windows: not in Linux' list.)
    # Set by the caller, through Steam: the driver doesn't get them (as on Linux), settings.conf decides and isn't changed.
    $conf = "$env:LOCALAPPDATA\PSVR2-DriverKit\settings.conf"; $kept = "$env:LOCALAPPDATA\PSVR2-DriverKit\driver-settings.env"; $text = "HAND_TRACKING=0`nPSVR2_HAND_RATE=60`nPSVR2_HAND_CAMERAS=4`n"
    $with = @{ MONADO_BUILD = $build; HAND_TRACKING = '1'; PSVR2_HAND_RATE = '30'; PSVR2_HAND_CAMERAS = '2'; OVRN_STEAMVR_INTERNAL = '0'; HAND_VIEW = '0' }
    foreach ($direct in $false, $true) {
        if ($direct) { Reset-World; $with.STEAMVR_DIRECT = '1' }
        Put $conf $text; $p = Start-Script "$kit\launch-steamvr.ps1" @() $with; $o = $script:out
        Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) "runs, directly: $direct"
        $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Wait-End $p $o "hands from the caller, directly: $direct"
        $e = Text "$root\vrserver-env.txt"; $k = Text $kept
        Test-That ($k -cmatch '(?m)^PSVR2_REFRESH_HZ=' -and $k -cnotmatch 'PSVR2_HAND_|OVRN_STEAMVR_INTERNAL' -and (Text $conf) -ceq $text) "not in the kept settings, and settings.conf as it was (directly: $direct)"
        if ($direct) { Test-That ($e -cmatch '(?m)^PSVR2_HAND_TRACKING=1\r?$' -and $e -cmatch '(?m)^PSVR2_HAND_RATE=30\r?$' -and $e -cmatch '(?m)^PSVR2_HAND_CAMERAS=2\r?$' -and $e -cmatch '(?m)^OVRN_STEAMVR_INTERNAL=0\r?$') 'started directly: SteamVR gets all four' }
        else { Test-That ($e -cmatch '(?m)^PSVR2_TEST_ROOT=' -and $e -cnotmatch '(?m)^(PSVR2_HAND_|OVRN_STEAMVR_INTERNAL)') 'started through Steam: SteamVR gets none of them' }
    }
}
$tests['recordings start SteamVR directly'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; RECORD_DATASET = '1'; RECORD_SLAM = '1'; RECORD_CAMERA = '1'; TRACKING = '1'; POSELOG = '1'; JITTER_CHECK = '1'; GAME = "$root\app\my app.exe"; ROOM_SETUP = '1'; PLAY_AREA = '3'; SCALE = '110'; LOG_LEVEL = 'debug'; SONY_PROPS = 'all'; ROOM_FORGET = '1'; HAND_VIEW = '0'; BASALT = '1' }
    $o = $script:out
    Test-That (Wait-For { Test-Path -LiteralPath "$root\vrlaunch.txt" } 60) 'Room Setup opened'
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'our driver in'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"
    Test-That ($p.WaitForExit(150000) -and $p.ExitCode -eq 0) 'exit 0'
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
    $null = Wait-For { Test-Path -LiteralPath "$root\vrlaunch.txt" } 60; Start-Sleep 3; $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Wait-End $p $o 'Room Setup'
    Test-That ((Text $o) -match 'opening Room Setup' -and (Text $o) -notmatch 'anchored yet') 'with one: no hint'
}
$tests['Ctrl+C'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'vrserver running' }) 'running'
    Test-That (Send-Console $p 'CtrlC') 'Ctrl+C sent'
    Test-That ($p.WaitForExit(150000) -and $p.ExitCode -eq 0 -and (Text $o) -match 'Interrupted, stopping SteamVR' -and (Text $o) -match '== Stages') 'Ctrl+C stops SteamVR, cleans up and still summarizes'
    Test-Back 'after Ctrl+C'
}
$tests['Ctrl+C before vrserver'] = {
    Put "$root\behave.txt" 'slow-start'
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '1' }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'SteamVR started through Steam' }) 'Steam was asked to start SteamVR'
    Test-That ((Send-Console $p 'CtrlC') -and -not (Test-Running 'vrserver')) 'Ctrl+C sent, before vrserver is up'
    $came = Wait-For { Test-Path -LiteralPath "$root\session.vrsettings" } 40 # (vrserver has read its settings)
    Test-That ($came -and $p.WaitForExit(150000) -and $p.ExitCode -eq 0) 'SteamVR comes up all the same, and the script ends after that'
    Start-Sleep 2; $say = Text $o
    Test-That (-not (Test-Running $DkSteamVRAny)) 'SteamVR was stopped'
    Test-That ($say -match 'still being started' -and $say -match 'Interrupted, stopping SteamVR' -and $say -notmatch 'by force|3D hands') 'properly, and without starting anything else'
    Test-Back 'after an early Ctrl+C'
}
$tests['SteamVR restarts itself'] = {
    $again = { param($First) Put "$root\restart" ''; (Wait-For { Test-Running 'restarthelper' } 20) -and (Wait-For { $s = @(Get-Running 'vrserver'); $s.Count -and $s[0].Id -ne $First } 60) }
    $good = { $log = Text "$steam\logs\vrserver.txt"; $log -match 'Loaded server driver monado_psvr2' -and $log -notmatch 'Loaded server driver playstation' -and (Test-Path -LiteralPath $state) }
    Put "$root\behave.txt" 'fast-close' # restarthelper is never seen together with the SteamVR it belongs to
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'running'
    $first = @(Get-Running 'vrserver')[0].Id; $back = & $again $first; Start-Sleep 3
    Test-That ($back -and -not $p.HasExited -and (& $good)) 'the script waits for the new one, which has our driver and not Sony''s'
    $null = Send-Console $p 'CtrlC'
    Test-That ($p.WaitForExit(150000) -and $p.ExitCode -eq 0 -and -not (Test-Running $DkSteamVRAny)) 'Ctrl+C closes that one too: it is this start''s'
    Test-Back 'after a restart'
    # The same for the PowerShell that waits when the script was killed.
    Reset-World; $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
    $null = Wait-For { (Text $o) -match 'SteamVR loaded our driver' }; $p.Kill(); $null = $p.WaitForExit(5000)
    $first = @(Get-Running 'vrserver')[0].Id; $back = & $again $first; Start-Sleep 3
    Test-That ($back -and (& $good)) 'killed: nothing is put back while SteamVR restarts'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Test-That (Wait-For { -not (Test-Path -LiteralPath $state) } 60) 'and all once it has closed'
    Start-Sleep 1; Test-Back 'after a restart without the script'
}
$tests['Ctrl+C or Stop between two SteamVRs'] = {
    # restarthelper has ended, and of the new SteamVR there is only vrstartup, which restarthelper started: it is this start's.
    foreach ($how in 'Ctrl+C', 'stop-steamvr.ps1') {
        Reset-World; $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
        Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'running'
        Put "$root\restart" ''; $gap = (Wait-For { Test-Running 'restarthelper' } 20) -and (Wait-For { (Test-Running 'vrstartup') -and -not (Test-Running 'restarthelper') } 40); Remove-Item -LiteralPath "$root\session.vrsettings"
        if ($how -eq 'Ctrl+C') { $sent = Send-Console $p 'CtrlC' } else { $say = Invoke-Script "$kit\tools\stop-steamvr.ps1" @() @{} 120; $sent = $code -eq 0 -and $say -match 'closed as soon as it is up' -and -not (Test-Running $DkSteamVRAny) }
        Test-That ($gap -and $sent) "${how} in between"
        Test-That ($p.WaitForExit(150000) -and $p.ExitCode -eq 0) 'the script ends'
        $came = Test-Path -LiteralPath "$root\session.vrsettings"; Start-Sleep 8
        Test-That ($came -and -not (Test-Running $DkSteamVRAny) -and (Text $o) -notmatch 'by force') 'after the new SteamVR came up and was closed, properly'
        Test-Back "after $how in a restart"
    }
    # Nothing of SteamVR runs for a moment, and Steam starts the new one, as it would for the player: it can't be told apart.
    foreach ($how in 'Ctrl+C', 'stop-steamvr.ps1') {
        Reset-World; Put "$root\behave.txt" 'restart-by-steam'; $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
        Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'running, restarted by Steam'
        Put "$root\restart" ''; $gap = (Wait-For { Test-Running 'restarthelper' } 20) -and (Wait-For { -not (Test-Running $DkSteamVRAny) } 40)
        if ($how -eq 'Ctrl+C') { $sent = Send-Console $p 'CtrlC' } else { $say = Invoke-Script "$kit\tools\stop-steamvr.ps1" @() @{} 120; $sent = $code -eq 1 -and $say -match '\[!!\] SteamVR still runs: .*left open' }
        Test-That ($gap -and $sent) "${how}: $(if ($how -eq 'Ctrl+C') { 'sent' } else { '1, and says that it is left open' })"
        Test-That ($p.WaitForExit(60000) -and $p.ExitCode -eq 1 -and (Text $o) -match 'may be restarting: this waits' -and (Text $o) -match "can't be told from one that you started yourself: it is left open" -and (Text $o).TrimEnd() -match '\[!!\] SteamVR is still open: its setup is put back when it closes$') 'the script waits for it, says that it leaves it open, 1'
        Start-Sleep 3; Test-That ((Test-Running 'vrserver') -and (Test-Running 'vrmonitor') -and (Test-Path -LiteralPath $state)) 'it is, and the record is kept'
        $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; $c1 = $code; Test-That ($c1 -eq 0 -and (Wait-For { -not (Test-Path -LiteralPath $state) } 60)) 'stopped once more: closed, and the setup put back'; Start-Sleep 1; Test-Back 'after that'
    }
}
$tests['the player''s start after a Stop'] = {
    # While restarthelper runs: that is ended, and what the player starts then isn't ours.
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'running'
    Put "$root\restart" ''; $alone = Wait-For { (Test-Running 'restarthelper') -and -not (Test-Running $DkSteamVR) } 30
    $s = Start-Script "$kit\tools\stop-steamvr.ps1"; $gone = Wait-For { -not (Test-Running 'restarthelper') } 12; Start-Startup
    Test-That ($alone -and $gone -and $p.WaitForExit(90000) -and $s.WaitForExit(90000)) 'Stop while restarthelper runs, then the player''s own start: both scripts end'
    Start-Sleep 2; Test-That (Test-Running 'vrstartup') 'the player''s SteamVR is left open'
    End-Startup; Test-That (Wait-For { -not (Test-Path -LiteralPath $state) } 60) 'the setup is back once it has closed'; Start-Sleep 1; Test-Back 'after that'

    # Stop while SteamVR is being started, and the player starts it again while its setup is put back. (The driver list is in use from
    # when vrserver has read it, so that this takes some seconds.)
    Reset-World; Remove-Item -LiteralPath "$steam\logs\vrserver.txt" -ErrorAction SilentlyContinue; Put "$root\behave.txt" 'slow-start'; $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
    $null = Wait-For { (Text $o) -match 'SteamVR started through Steam' }; $s = Start-Script "$kit\tools\stop-steamvr.ps1"; $so = $script:out
    $up = Wait-For { (Text "$steam\logs\vrserver.txt") -match 'Loaded server driver monado_psvr2' } 40; $h = [IO.File]::Open($vrpath, 'Open', 'ReadWrite', 'None')
    try { $closed = Wait-For { -not (Test-Running $DkSteamVRAny) -and (Test-Path -LiteralPath "$state.lock") } 60; Start-Sleep 1; Start-Startup } finally { $h.Dispose() } # (the lock: the put-back has begun)
    Test-That ($up -and $closed -and $p.WaitForExit(90000) -and $p.ExitCode -eq 1 -and (Text $o) -match 'started while its setup was being put back') 'Stop while starting, then the player''s own start during the put-back'
    Test-That ($s.WaitForExit(60000) -and $s.ExitCode -eq 1 -and (Text $so) -match '\[!!\] SteamVR still runs: vrstartup .*left open') "stop-steamvr.ps1: 1, says what still runs: $(Text $so)"
    Start-Sleep 2; Test-That ((Test-Running 'vrstartup') -and (Test-Path -LiteralPath $state)) 'the player''s SteamVR is left open, the record kept'
    End-Startup; Test-That (Wait-For { -not (Test-Path -LiteralPath $state) } 60) 'the setup is back once it has closed'; Start-Sleep 1; Test-Back 'after that too'

    # A stop during the put-back, and nobody starts anything: it waits, and all is fine. (The put-back waits up to 30 s for its lock.)
    Reset-World; $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
    $null = Wait-For { (Text $o) -match 'SteamVR loaded our driver' }; $h = Enter-Lock "$state.lock" 5
    try {
        Put "$root\quit" ''; $out = Wait-For { (Text $o) -match 'SteamVR exited' } 60; $s = Start-Script "$kit\tools\stop-steamvr.ps1"; $so = $script:out
        $in = (Wait-For { (Text $so) -match 'closed as soon as it is up' } 20) -and -not $p.HasExited -and (Test-Path -LiteralPath $state)
    } finally { if ($h) { $h.Dispose() } }
    Test-That ($out -and $in) 'a stop during the put-back: it waits for that'
    Test-That ($s.WaitForExit(60000) -and $s.ExitCode -eq 0 -and (Text $so) -notmatch '\[!!\]' -and $p.WaitForExit(60000) -and $p.ExitCode -eq 0) 'then 0, and the script ends as always'
    Test-Back 'after a stop during the put-back'
}
$tests['the script killed while Stop waits'] = {
    # Without SteamVR's window Stop leaves it to the script, which waits up to 20 s for that window: it is killed in that time.
    foreach ($how in 'no-monitor', 'no-monitor load-sony') {
        Reset-World; Put "$root\behave.txt" $how; $sonys = $how -match 'sony'
        $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
        Test-That (Wait-For { (Text $o) -match $(if ($sonys) { "loaded Sony's driver although" } else { 'SteamVR loaded our driver' }) }) "running, with $(if ($sonys) { 'both drivers' } else { 'our driver' })"; $id = @(Get-Running 'vrserver')[0].Id
        $s = Start-Script "$kit\tools\stop-steamvr.ps1" @() @{ STOP_WAIT = '2'; TERM_WAIT = '1' }; $so = $script:out
        $in = (Wait-For { (Text $so) -match 'closed as soon as it is up' } 20) -and -not $p.HasExited -and (Test-Running 'vrserver'); $p.Kill(); $null = $p.WaitForExit(5000)
        Test-That ($in -and $s.WaitForExit(60000)) 'the script is killed while Stop waits for it, and Stop ends'
        if ($sonys) {
            Test-That ($s.ExitCode -eq 1 -and (Text $so) -match '\[!!\] SteamVR still runs: .*left open' -and @(Get-Running 'vrserver')[0].Id -eq $id -and (Test-Path -LiteralPath $state)) "Sony's driver in it: 1, left open, the record kept"
            Put "$root\quit" ''
        } else { Test-That ($s.ExitCode -eq 0 -and (Text $so) -match 'ended by force' -and -not (Test-Running $DkSteamVRAny)) 'only our driver in it: closed, 0' }
        Test-That (Wait-For { -not (Test-Path -LiteralPath $state) } 60) 'the setup is back once SteamVR has closed'; Start-Sleep 1; Test-Back 'after that'
    }
}
$tests['a program''s id used again'] = {
    # Windows can give the id of a program that has ended to another one, but not on demand. So: launch-steamvr.ps1's own functions,
    # with the id of the player's vrstartup noted as one that a program of ours had. vrstartup starts vrserver after 8 s and ends.
    $t = $null; $e = $null; $ast = [Management.Automation.Language.Parser]::ParseFile("$dev\windows\launch-steamvr.ps1", [ref] $t, [ref] $e)
    foreach ($f in $ast.FindAll({ $args[0] -is [Management.Automation.Language.FunctionDefinitionAst] -and $args[0].Name -in 'Get-Key', 'Get-Ours', 'Test-Child', 'Watch-SteamVR' }, $true)) { . ([scriptblock]::Create($f.Extent.Text)) }
    foreach ($same in $true, $false) {
        Reset-World; $script:ours = @{}; $script:keys = @{}; $script:pending = $false; $script:starting = $false; $script:cameUp = $false
        [DkNative]::Start("$vr\bin\win64\vrstartup.exe", 'x later', $root, $null, $null).Dispose() # (a kept handle would keep the id)
        $null = Wait-For { Test-Running 'vrstartup' } 20; $v = @(Get-Running 'vrstartup')[0]; $id = $v.Id
        if ($same) { $script:ours[(Get-Key $v)] = $true; $script:keys[$id] = Get-Key $v } else { $script:keys[$id] = "$id 1" }
        $v = $null; Watch-SteamVR; $up = Wait-For { (Test-Running 'vrserver') -and -not (Test-Running 'vrstartup') } 30; Watch-SteamVR
        Test-That ($up -and @(Get-Ours 'vrserver').Count -eq [int] $same) $(if ($same) { 'what our vrstartup has started is ours, also once that has ended' } else { 'not if the id was only ours before: then it is the player''s' })
        Put "$root\quit" ''; $null = Wait-For { -not (Test-Running $DkSteamVRAll) } 20
    }
}
$tests['a SteamVR with Sony''s driver isn''t forced'] = {
    foreach ($how in 'load-sony not-ours', 'load-sony') {
        Reset-World; Put "$root\behave.txt" "$how ignore-close"; $with = if ($how -eq 'load-sony') { 'both drivers' } else { 'only Sony''s driver' }
        $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0'; STOP_WAIT = '2'; TERM_WAIT = '1' }; $o = $script:out
        Test-That (Wait-For { (Text $o) -match "loaded Sony's driver although" }) "running, with $with"; $id = @(Get-Running 'vrserver')[0].Id; Start-Sleep 1
        $null = Send-Console $p 'CtrlC'
        Test-That ((Wait-For { (Text $o) -match "\[!!\] SteamVR can't be ended from here" } 60) -and (Text $o) -match "SteamVR is still closing: .*isn't ended by force" -and (Text $o) -notmatch 'ending it|was ended by force') "Ctrl+C with ${with}: asked to close, not forced, and it says so"
        Start-Sleep 3; Test-That (@(Get-Running 'vrserver')[0].Id -eq $id -and (Test-Running 'vrmonitor') -and -not $p.HasExited) 'it is left running, and the script waits for it'
        $null = Send-Console $p 'CtrlC'; Test-That ($p.WaitForExit(60000) -and $p.ExitCode -eq 1 -and (Test-Running 'vrserver') -and (Test-Path -LiteralPath $state)) 'a second Ctrl+C leaves it, with the record kept'
        $say = Invoke-Script "$kit\tools\stop-steamvr.ps1" @() @{ STOP_WAIT = '2'; TERM_WAIT = '1' }; Test-That ($code -eq 1 -and @(Get-Running 'vrserver')[0].Id -eq $id) 'nor does stop-steamvr.ps1 by itself force it'
        Put "$root\quit" ''; Test-That (Wait-For { -not (Test-Path -LiteralPath $state) } 60) 'the setup is back once it has closed'; Start-Sleep 1; Test-Back "after $with"
    }
    # The log names no driver: Sony's may be in it all the same.
    Reset-World; Put "$root\behave.txt" 'says-nothing ignore-close'
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0'; STOP_WAIT = '2'; TERM_WAIT = '1' }; $o = $script:out
    Test-That ((Wait-For { (Text $o) -match 'vrserver running \(pid' }) -and (Wait-For { Test-Running 'vrmonitor' } 20)) 'running, and its log names no driver'; $id = @(Get-Running 'vrserver')[0].Id; Start-Sleep 1
    $null = Send-Console $p 'CtrlC'
    Test-That ((Wait-For { (Text $o) -match "\[!!\] SteamVR can't be ended from here" } 60) -and (Text $o) -match "isn't ended by force, as SteamVR's log doesn't say which driver" -and (Text $o) -notmatch 'ending it|was ended by force') 'Ctrl+C: asked to close, not forced, and it says why'
    Test-That (@(Get-Running 'vrserver')[0].Id -eq $id -and -not $p.HasExited) 'it is left running, and the script waits for it'
    Put "$root\quit" ''; Test-That ($p.WaitForExit(60000) -and -not (Test-Path -LiteralPath $state)) 'the script ends once it has closed'; Test-Back 'after a log without a driver'
}
$tests['Stop before vrserver'] = {
    Put "$root\behave.txt" 'slow-start'
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '1' }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'SteamVR started through Steam' }) 'Steam was asked to start SteamVR'
    $none = -not (Test-Running $DkSteamVRAny); $two = Start-Script "$kit\tools\stop-steamvr.ps1"; $say = Invoke-Script "$kit\tools\stop-steamvr.ps1" @() @{} 120
    Test-That ($none -and $code -eq 0 -and $say -match 'closed as soon as it is up') 'stop-steamvr.ps1 (the app''s Stop button) then: 0, and says that it waits'
    Test-That ((Test-Path -LiteralPath "$root\session.vrsettings") -and -not (Test-Running $DkSteamVRAny)) 'by then SteamVR has come up and is closed'
    Test-That ($two.WaitForExit(30000) -and $two.ExitCode -eq 0) 'a second one at the same time: 0 too'
    Test-That ($p.WaitForExit(60000) -and $p.ExitCode -eq 0 -and (Text $o) -notmatch 'by force|3D hands') 'properly, and without starting anything else'
    Test-Back 'after an early Stop'
    # Even before Steam was asked: then it isn't.
    Reset-World; $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    $null = Wait-For { Test-Path -LiteralPath "$state.running" } 30; $null = Invoke-Script "$kit\tools\stop-steamvr.ps1" @() @{} 120; $c1 = $code
    Test-That ($c1 -eq 0 -and $p.WaitForExit(60000) -and $p.ExitCode -eq 0 -and (Text $o) -match "SteamVR wasn't started" -and -not (Test-Path "$root\steam-calls.txt")) 'Stop during the checks before that: SteamVR is never started'
    Test-That ((Text $vrpath) -ceq $pathsText -and (Text $settings) -ceq $settingsText) 'both files as before'
}
$tests['SteamVR can''t be ended'] = {
    Put "$root\behave.txt" 'ignore-close unkillable'
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0'; STOP_WAIT = '2'; TERM_WAIT = '1' }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'running'; Start-Sleep 1
    $null = Send-Console $p 'CtrlC'
    Test-That ((Wait-For { (Text $o) -match "\[!!\] SteamVR can't be ended from here" } 60) -and (Text $o) -match "programs can't be ended: .*vrserver") 'Ctrl+C: it says that SteamVR can''t be ended'
    Start-Sleep 5; Test-That (-not $p.HasExited -and (Test-Running 'vrserver')) 'and waits for it'
    $null = Send-Console $p 'CtrlC'
    Test-That ($p.WaitForExit(60000) -and $p.ExitCode -eq 1 -and (Text $o).TrimEnd() -match '\[!!\] SteamVR is still open: its setup is put back when it closes$') 'a second Ctrl+C leaves, and says what happens then'
    Test-That ((Test-Path -LiteralPath $state) -and (Test-Running 'vrserver')) 'the record is kept'
    Put "$root\quit" ''; Test-That (Wait-For { -not (Test-Path -LiteralPath $state) } 60) 'and the setup put back once SteamVR has closed'; Start-Sleep 1; Test-Back 'after that'
}
$tests['other programs with the names of SteamVR''s'] = {
    foreach ($n in 'restarthelper', 'vrstartup') { New-Item -ItemType Directory -Force "$root\other tool" | Out-Null; Copy-Item "$root\gui.exe" "$root\other tool\$n.exe"; $script:started += [DkNative]::Start("$root\other tool\$n.exe", 'x', $root, $null, $null) }
    $there = $script:started[-2..-1]; Start-Sleep 2
    try {
        $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Test-That ($code -eq 0 -and -not $there[0].HasExited -and -not $there[1].HasExited) 'stop-steamvr.ps1 leaves them alone'
        $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
        Test-That (Wait-For { $p.HasExited -or (Text $o) -match 'SteamVR loaded our driver' }) 'a start: goes on'
        $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; $c1 = $code
        Test-That ($c1 -eq 0 -and $p.WaitForExit(60000) -and $p.ExitCode -eq 0 -and (Text $o) -match 'SteamVR loaded our driver') 'and ends when SteamVR has closed'
        Test-That (-not $there[0].HasExited -and -not $there[1].HasExited) 'they still run'
        Test-Back 'with them there'
    } finally { Put "$root\stop-steam" ''; $there | ForEach-Object { $null = $_.WaitForExit(10000) } }
}
$tests['the player''s own SteamVR'] = {
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build; HAND_VIEW = '0' }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'running'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; $null = Wait-For { -not (Test-Running $DkSteamVRAny) } 30; Start-Sleep 2
    # Ours is closed. The player starts SteamVR before the script has put its setup back.
    $script:started += [DkNative]::Start("$vr\bin\win64\vrstartup.exe", 'x', $root, $null, $null)
    Test-That ((Wait-For { Test-Running 'vrserver' } 20) -and -not $p.HasExited) 'the player starts their own'
    Start-Sleep 3; $own = @(Get-Running 'vrserver')[0].Id; $null = Send-Console $p 'CtrlC'
    Test-That ($p.WaitForExit(60000) -and $p.ExitCode -eq 1) 'Ctrl+C ends the script'; $say = Text $o
    Test-That (@(Get-Running 'vrserver' | Where-Object { $_.Id -eq $own }).Count -eq 1 -and (Test-Running 'vrmonitor') -and $say -match "isn't the one started here") 'that SteamVR is left open'
    Test-That ($say.TrimEnd() -match '\[!!\] SteamVR is still open: its setup is put back when it closes$' -and $say -notmatch 'would disconnect' -and (Test-Path -LiteralPath $state)) 'said, the record is kept, the controllers stay connected'
    $say = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Test-That ($code -eq 0 -and $say -match "closing SteamVR: .*vrserver \($own\)") 'stop-steamvr.ps1 by itself closes it, and says what it closes'
    Test-That (Wait-For { -not (Test-Path -LiteralPath $state) } 60) 'the setup is put back then'; Start-Sleep 1; Test-Back "after the player's own"
}
$tests['two starts in one window'] = {
    # As typed into an open PowerShell window, one after the other. ("crash": SteamVR ends by itself after 4 s.)
    Put "$root\behave.txt" 'crash'
    Put "$root\window.ps1" @'
param ([string] $Launch, [string] $State, [string] $Build)
function Get-Variables { return @([Environment]::GetEnvironmentVariables().GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" } | Sort-Object) -join "`n" }
function Invoke-Start([string] $What, [switch] $Restore) {
    $was = Get-Variables; & $Launch -Restore:$Restore; $code = $LASTEXITCODE
    Write-Host "window: $What gave $code, lock held: $(Test-Path -LiteralPath "$State.running"), variables as before: $((Get-Variables) -ceq $was)"
}
# There, but empty: .NET can't set that. launch-steamvr.ps1 sets the second one for itself.
$native = Add-Type -PassThru -Name Native -Namespace Window -MemberDefinition '[DllImport("kernel32.dll", CharSet = CharSet.Unicode)] public static extern bool SetEnvironmentVariableW(string n, string v);'
foreach ($n in 'DK_EMPTY', 'PSVR2_DRIVER_LOG_DIR') { $null = $native::SetEnvironmentVariableW($n, '') }
function Test-Empty { $e = [Environment]::GetEnvironmentVariables(); return $e.ContainsKey('DK_EMPTY') -and $e.ContainsKey('PSVR2_DRIVER_LOG_DIR') -and "$($e['DK_EMPTY'])$($e['PSVR2_DRIVER_LOG_DIR'])" -eq '' }
Write-Host "window: empty before: $(Test-Empty)"
Invoke-Start 'restore' -Restore
$env:MONADO_BUILD = 'C:\nowhere'; Invoke-Start 'refusal'
$env:MONADO_BUILD = $Build; $env:REFRESH = '120'; $env:ROOM_SETUP = '1'; Invoke-Start 'room setup'
$env:REFRESH = $null; $env:ROOM_SETUP = $null; Invoke-Start 'normal start'
Write-Host "window: empty after: $(Test-Empty)"
'@
    $say = Invoke-Script "$root\window.ps1" @('-Launch', "$kit\launch-steamvr.ps1", '-State', $state, '-Build', $build) @{} 240
    foreach ($x in @('restore', 0), @('refusal', 1), @('room setup', 0), @('normal start', 0)) { Test-That ($say -match "window: $($x[0]) gave $($x[1]), lock held: False, variables as before: True") "$($x[0]): $($x[1]), the lock is free and the window's variables are as before" }
    Test-That ($say -match 'window: empty before: True' -and $say -match 'window: empty after: True') 'variables that are there but empty stay so'
    Test-That ($say -notmatch 'already running') 'none was refused because of the one before'
    $e = Text "$env:LOCALAPPDATA\PSVR2-DriverKit\driver-settings.env"
    Test-That ($e -cmatch '(?m)^PSVR2_REFRESH_HZ=89.91$' -and $e -cnotmatch 'OVRD_PLAY_AREA_SIZE') 'the normal start keeps nothing of the Room Setup start before it'
    Test-Back 'after both'
}
$tests['OpenXR and run-test in one window'] = {
    Put "$root\devices.txt" ((Text "$root\devices.txt").Replace("`n0|HID", "`n1|HID"))
    Put "$root\window2.ps1" @'
param ([string] $Kit, [string] $App, [string] $Root)
function Get-Variables { return @([Environment]::GetEnvironmentVariables().GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" } | Sort-Object) -join "`n" }
function Invoke-One([string] $What, [string] $Script, [string] $Argument) {
    Remove-Item "$Root\service-env.txt" -ErrorAction SilentlyContinue
    $was = Get-Variables; & "$Kit\$Script" $Argument; $code = $LASTEXITCODE
    $hz = @([IO.File]::ReadAllLines("$Root\service-env.txt") | Where-Object { $_ -like 'PSVR2_REFRESH_HZ=*' })
    Write-Host "window: $What gave $code, $hz, variables as before: $((Get-Variables) -ceq $was)"
}
$env:REFRESH = '120'; $env:SMOOTH_CORRECTION = '0'; $env:TRACKING = '1'; $env:XRT_NO_STDIN = '1'; Invoke-One 'openxr 120' 'launch-openxr.ps1' $App
$env:REFRESH = $null; $env:SMOOTH_CORRECTION = $null; $env:TRACKING = $null; Invoke-One 'openxr 90' 'launch-openxr.ps1' $App
Invoke-One 'run-test' 'run-test.ps1' '1'
[IO.File]::WriteAllText("$Root\behave.txt", 'service-dies'); Invoke-One 'openxr, no service' 'launch-openxr.ps1' $App
'@
    $say = Invoke-Script "$root\window2.ps1" @('-Kit', $kit, '-App', "$root\app\my app.exe", '-Root', $root) @{ MONADO_BUILD = $build } 120
    foreach ($x in 'openxr 120 gave 7, PSVR2_REFRESH_HZ=119\.88', 'openxr 90 gave 7, PSVR2_REFRESH_HZ=89\.91', 'run-test gave 0, ', 'openxr, no service gave 1, PSVR2_REFRESH_HZ=89\.91') { Test-That ($say -match "window: $x[^\n]*, variables as before: True") "$($x.Replace('\', '')): the window's variables are as before" }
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
    $null = Wait-For { (Text $o) -match 'vrserver running' }; $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Wait-End $p $o 'user-changes'
    Test-That ((Setting (Read-Json $settings) 'steamvr' 'preferredRefreshRate') -eq 72) 'a setting the player changed in SteamVR meanwhile stays'
}
$tests['stop-steamvr'] = {
    $stop = "$dev\windows\stop-steamvr.ps1"
    $null = Invoke-Script $stop; Test-That ($code -eq 0) 'nothing runs: 0'
    $on = { Put "$root\behave.txt" $args[0]; $script:started += [DkNative]::Start("$vr\bin\win64\vrstartup.exe", 'x', $root, $null, $null); $null = Wait-For { Test-Running 'vrserver' }; Start-Sleep 2 }
    # One that doesn't run our driver (Sony's writes its room map when it closes): asked, given time, never ended by force.
    $all = 'vrserver', 'vrmonitor', 'vrcompositor'; $runs = { @($all | Where-Object { Test-Running $_ }).Count }
    & $on 'ignore-close'; $say = Invoke-Script $stop @() @{ STOP_WAIT = '2'; TERM_WAIT = '1' }
    Test-That ($code -eq 1 -and $say -match '\[!!\] SteamVR is still closing: .*isn''t ended by force' -and (& $runs) -eq 3) "Sony's driver in it, and it won't close: 1, says so, left running"
    Put "$root\behave.txt" ''; $say = Invoke-Script $stop; Test-That ($code -eq 0 -and $say -notmatch 'by force' -and (Wait-For { (& $runs) -eq 0 } 10)) 'closed properly once it can: 0'
    & $on 'no-monitor'; $say = Invoke-Script $stop @() @{ STOP_WAIT = '2'; TERM_WAIT = '1' }
    Test-That ($code -eq 1 -and $say -match "couldn't be asked to close" -and (Test-Running 'vrserver')) 'the same without its window: 1, left running'
    Put "$root\quit" ''; $null = Wait-For { (& $runs) -eq 0 } 20
    # DriverKit's record is there, but SteamVR was started with the setup already back: its log says that Sony's driver runs.
    $session = { $null = Invoke-Script "$dev\windows\openvr_paths.ps1" @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state) }
    & $session; Put $vrpath $pathsText; Put $settings $settingsText; & $on 'ignore-close'; $say = Invoke-Script $stop @() @{ STOP_WAIT = '2'; TERM_WAIT = '1' }
    Test-That ($code -eq 1 -and (& $runs) -eq 3) 'the log decides, not the record'
    Put "$root\behave.txt" ''; $null = Invoke-Script $stop; Reset-World
    # Ours.
    & $session; & $on 'ignore-close'; Put "$steam\logs\vrserver.txt" ''; $say = Invoke-Script $stop @() @{ STOP_WAIT = '2'; TERM_WAIT = '1' }
    Test-That ($code -eq 1 -and $say -match "\[!!\] SteamVR is still closing: .*isn't ended by force, as SteamVR's log doesn't say which driver .*Close it in its own window" -and $say -notmatch 'ending it|was ended by force' -and (& $runs) -eq 3) 'without a log: asked, never forced, also with DriverKit''s setup; it says why and what to do'
    Put "$root\behave.txt" ''; $say = Invoke-Script $stop; Test-That ($code -eq 0 -and $say -notmatch 'by force' -and (Wait-For { (& $runs) -eq 0 } 10)) 'closed properly once it can: 0'
    & $on 'ignore-close'; $say = Invoke-Script $stop @() @{ STOP_WAIT = '2'; TERM_WAIT = 'abc' }
    Test-That ($code -eq 0 -and $say -match 'ended by force' -and -not (Test-Running 'vrserver', 'vrmonitor', 'vrcompositor')) "a SteamVR that won't close is ended by force (and TERM_WAIT=abc is only mentioned: $($say -match "TERM_WAIT=abc isn't a number"))"
    & $on 'no-monitor'; $say = Invoke-Script $stop @() @{ TERM_WAIT = '1' }
    Test-That ($code -eq 0 -and $say -match "isn't running, so nothing can close SteamVR properly" -and -not (Test-Running 'vrserver')) "without SteamVR's window too"
    Reset-World; & $on ''; $say = Invoke-Script $stop @('-Id', '999999'); Test-That ($code -eq 0 -and $say.Trim() -eq '' -and (Test-Running 'vrserver')) 'with ids: only those programs'
    $id = @(Get-Running 'vrserver')[0].Id; $say = Invoke-Script $stop; Test-That ($code -eq 0 -and $say -match "closing SteamVR: .*vrserver \($id\)" -and -not (Test-Running 'vrserver')) 'by itself: the SteamVR that runs, and it says which'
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
    $say = Invoke-Script $l @() @{ MONADO_BUILD = $build; RECORD_HANDS = '1'; RECORD_HANDS_SECONDS = 'abc' }; Test-That ($code -eq 1 -and $say.TrimEnd() -match "\[!!\] RECORD_HANDS_SECONDS=abc isn't a number of seconds[^\n]*$") 'RECORD_HANDS_SECONDS=abc: said in words'
    # No new files allowed in the folder of SteamVR's driver list.
    $dir = Split-Path $vrpath; $deny = New-Object Security.AccessControl.FileSystemAccessRule([Security.Principal.WindowsIdentity]::GetCurrent().User, 'CreateFiles', 'Deny')
    $acl = [IO.Directory]::GetAccessControl($dir, 'Access'); $acl.AddAccessRule($deny); [IO.Directory]::SetAccessControl($dir, $acl)
    try { $say = Invoke-Script $l @() @{ MONADO_BUILD = $build }; $c1 = $code; $null = Invoke-Script $l '-Restore'; $c2 = $code }
    finally { $acl = [IO.Directory]::GetAccessControl($dir, 'Access'); $acl.RemoveAccessRuleSpecific($deny); [IO.Directory]::SetAccessControl($dir, $acl) }
    Test-That ($c1 -eq 1 -and $c2 -eq 2 -and $say.Contains("can't write in $dir") -and $say -notmatch 'already running') "no write access to the openvr folder: said so: $say"
    Test-That ((Text $vrpath) -ceq $pathsText -and (Text $settings) -ceq $settingsText -and -not (Test-Path "$root\steam-calls.txt")) 'nothing changed or started by any of them'
    # The last session's changes can't be taken back: what to do is in the output, not in a file that the kit doesn't have.
    $null = Invoke-Script "$kit\tools\openvr_paths.ps1" @('start', '-Plugin', $plugin, '-SteamVR', $vr, '-State', $state); $h = [IO.File]::Open($settings, 'Open', 'ReadWrite', 'None')
    try { $say = Invoke-Script $l @() @{ MONADO_BUILD = $build } } finally { $h.Dispose() }
    Test-That ($code -eq 1 -and $say -match 'switch playstation_vr2 on' -and $say -match 'Refresh Rate and Render Resolution' -and $say -notmatch 'app-scripts\.md') 'changes that cannot be taken back: the steps by hand are printed'
}
$tests['launch-dev'] = {
    $d = "$dev\windows\launch-dev.ps1"
    $say = Invoke-Script $d @() @{ DEV_BUILD = "$root\nothing" }; Test-That ($code -eq 1 -and $say -match 'No SteamVR driver in') 'no build: 1'
    $p = Start-Script $d @('-Record', '-RecordCamera') @{ DEV_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'vrserver running' }) 'runs, in the repository''s layout'
    $null = Invoke-Script "$dev\windows\stop-steamvr.ps1"; Test-That ($p.WaitForExit(150000) -and $p.ExitCode -eq 0) 'exit 0'
    $e = Text "$root\vrserver-env.txt"; Test-That ($e -match '(?m)^CONSTELLATION_TRACKER_DATA_RECORDER_OUTPUT=.*\\dev repo\\logs\\dataset-' -and $e -match '(?m)^PSVR2_RECORD_CAMERA=') '-Record and -RecordCamera'
}
$tests['launch-openxr'] = {
    $l = "$kit\launch-openxr.ps1"; $app = "$root\app\my app.exe"; $with = @{ MONADO_BUILD = $build; JITTER_CHECK = '1' }
    $say = Invoke-Script $l @($app, '-g', 'Vulkan2', 'two words', 'busy') $with
    Test-That ($code -eq 7) "the app's exit code: $code"
    Test-That ($say.Contains("app: -g|Vulkan2|two words|busy runtime $build\openxr_monado.json")) 'its arguments and our runtime'
    Test-That ((Text (Get-Item "$logs\monado-????????-??????.log").FullName) -match 'console input! exiting' -and $say -notmatch 'by force') 'the service ended on a key'
    Test-That ($say -match '(?s)CPU per thread:.*?\n +my app +[^\n]*? CPU +(\d+)' -and [int] $Matches[1] -gt 20) "CPU per thread ($([regex]::Match($say, 'sampled after [\d.]+ s').Value)): $(($say -split 'CPU per thread:')[-1])"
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
$tests['device ids in small letters'] = {
    # Windows gives them that way too, for example MI_0a.
    Put "$root\devices.txt" (Text "$root\devices.txt").ToLowerInvariant().Replace('usb\vid_054c&pid_0cde\1', 'usb\vid_054c&pid_0cde&mi_0a\1')
    $p = Start-Script "$kit\launch-steamvr.ps1" @() @{ MONADO_BUILD = $build }; $o = $script:out
    Test-That (Wait-For { (Text $o) -match 'SteamVR loaded our driver' }) 'runs'
    $null = Invoke-Script "$kit\tools\stop-steamvr.ps1"; Wait-End $p $o 'small letters'; $say = Text $o
    Test-That ($say -match '\[ok\] PS VR2 headset on USB' -and $say -notmatch 'no Bluetooth adapter') 'headset and Bluetooth adapter seen'
    Test-That ($say -match '\[ok\] left Sense controller connected over Bluetooth' -and $say -match 'right Sense controller paired but not connected') 'controllers seen, and which is connected'
    Test-That ($say -match 'would disconnect the left Sense controller \(aabbccddeeff\)') 'and disconnected at the end'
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
    # The tracker's report as the driver writes it now (t_constellation_tracker.cpp): more after "found" and after "accepted".
    $now = "$root\20261224-120002.log"
    [IO.File]::WriteAllLines($now, [string[]] @(' INFO [log] ovrn: driver build v0.6', " INFO [diag_maybe_report] Tracker report device 0: searches 6 found 1 (1 by the gyro's rotation), fast path 2, refinement failed 0, rejected by IMU up 0 / gyro 0, accepted 0 (multi-camera 0, 0 of them searched, 0 from 2-3 lights)",
        " INFO [diag_maybe_report] Tracker report device 1: searches 0 found 0 (0 by the gyro's rotation), fast path 0, refinement failed 0, rejected by IMU up 0 / gyro 0, accepted 300 (multi-camera 300, 0 of them searched, 0 from 2-3 lights)",
        " INFO [diag_maybe_report] Tracker report device 1: searches 3 found 2 (0 by the gyro's rotation), fast path 4, refinement failed 1, rejected by IMU up 5 / gyro 6, accepted 200 (multi-camera 150, 7 of them searched, 9 from 2-3 lights)"))
    $say = Invoke-Script "$kit\summarize.ps1" @($now)
    Test-That ($say -match 'device 0: 0 poses/s accepted on average, poses in 0 of 1 reports' -and $say -match 'device 1: 50 poses/s accepted on average, poses in 2 of 2 reports') 'poses a second from the number after "accepted"'
    Test-That ($say -match 'device 0: searches 6 found 1, fast path 2, .* accepted 0' -and $say -match 'device 1: searches 3 found 2, fast path 4, refinement failed 1, rejected up 5 / gyro 6, accepted 500') "each controller's totals over the run"
    $bash = @("$env:ProgramFiles\Git\bin\bash.exe", "$env:LOCALAPPDATA\Programs\Git\bin\bash.exe") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ($bash) {
        $n = "$root\20261224-120001.log"; [IO.File]::WriteAllLines($n, [string[]] @('Not loading driver monado_psvr2 because it is disabled in settings', 'Using safe mode', 'WARN a', 'WARN a', 'ERROR b'))
        foreach ($f in $log, $n, $now) {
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
    foreach ($f in "$steam\steam.exe", "$vr\bin\win64\vrstartup.exe", "$vr\bin\win64\vrserver.exe", "$vr\bin\win64\vrmonitor.exe", "$vr\bin\win64\vrcompositor.exe", "$vr\bin\win64\restarthelper.exe") { Copy-Item "$root\gui.exe" $f }
    foreach ($f in "$build\bin\monado-service.exe", "$build\bin\psvr2-hand-view.exe", "$root\app\my app.exe") { Copy-Item "$root\console.exe" $f }
    foreach ($t in 'vrframetiming', 'vrposelog', 'vrposeprobe', 'vrhandlog', 'vrlaunch') { Copy-Item "$root\console.exe" "$kit\tools\$t.exe" }
    Copy-Item "$env:SystemRoot\System32\version.dll" "$plugin\bin\win64\driver_monado_psvr2.dll"
    Put "$plugin\driver.vrdrivermanifest" '{"name":"monado_psvr2"}'; Put "$sony\driver.vrdrivermanifest" '{"name":"playstation_vr2"}'; Put "$root\other driver\driver.vrdrivermanifest" '{"name":"other"}'
    Put "$sony\resources\icons\playstation_vr2_sense_left.svg" ''; Put "$build\openxr_monado.json" '{}'
    . "$dev\windows\driverkit-common.ps1"; Import-DkNative

    foreach ($x in $Only) { if (-not @($tests.Keys | Where-Object { $_ -like "*$x*" }).Count) { Test-That $false "no test has `"$x`" in its name" } }
    foreach ($t in $tests.Keys) {
        if ($Only.Count -and -not @($Only | Where-Object { $t -like "*$_*" }).Count) { continue }
        Write-Host "`n== $t"
        try { Reset-World; & $tests[$t] } catch { Test-That $false "$t stopped: $_ $($_.ScriptStackTrace)" }
        if ($script:failed -and $Keep) { break }
    }
} finally {
    # Whatever a failed test left running: only what runs from the scratch folder, by id.
    [IO.File]::WriteAllText("$root\quit", ''); [IO.File]::WriteAllText("$root\stop-steam", '')
    foreach ($p in $script:started) { if (-not $p.HasExited) { try { $p.Kill() } catch { } } }
    Start-Sleep 1
    foreach ($p in @(Get-Process -Name 'steam', 'vrserver', 'vrmonitor', 'vrcompositor', 'vrstartup', 'restarthelper', 'monado-service', 'my app', 'psvr2-hand-view', 'vrframetiming', 'vrposelog', 'vrposeprobe', 'vrhandlog' -ErrorAction SilentlyContinue)) {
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
