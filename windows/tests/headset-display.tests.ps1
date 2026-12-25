<#
Tests for headset-display.ps1: the changed EDID, and that undo restores exactly what was there, also after an interrupted
apply; what status says for each result; what is saved. Everything happens in a stand-in under HKCU\Software and in a
folder under TEMP, which are removed at the end. The real entries under HKLM, the headset and SteamVR aren't touched.

  powershell -NoProfile -ExecutionPolicy Bypass -File headset-display.tests.ps1

Exit code: 0 = all passed, 1 = something failed.
#>
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\headset-display.ps1')
Set-StrictMode -Version 2

$StandIn = "Software\PSVR2DriverKit-test-$([guid]::NewGuid().ToString('N'))"
$User = [Microsoft.Win32.Registry]::CurrentUser
$Base = $User.CreateSubKey($StandIn)
if ($Base.Name -notlike 'HKEY_CURRENT_USER\Software\PSVR2DriverKit-test-*') { throw 'Not the stand-in: stopped.' }
$RealFolder = $Folder
$Folder = Join-Path ([IO.Path]::GetTempPath()) (Split-Path $StandIn -Leaf)

$script:Failed = 0; $script:Passed = 0
function Check([string] $What, $Condition) {
    if ($Condition) { $script:Passed++ } else { $script:Failed++; Write-Host "FAILED: $What" -ForegroundColor Red }
}
function Get-Failure([scriptblock] $Do) { try { & $Do | Out-Null; '' } catch { $_.Exception.Message } }

# The PS VR2's three blocks, as this headset gives them.
function Get-RealEdid {
    $edid = New-Object byte[] 384
    $blocks = @(
        '00FFFFFFFFFFFF004DD907C20000000019200104B54F0078003931AD5238BA230B5054000000010101010101010101010101010101010' +
        '23A801871382D40582C450020C23100001E000000100000000000000000000000000000000000FC0050532056523' +
        '20A202020202020000000FD081878140C77000A20202020202002D1'
        '0203268044103F201F23090407755C12CA0207' + '00' * 16 + 'E2002A'
        '70122B000003002898CF01849F0FF30157802B00F7079F0007800900B25B01049F0FF30157802B00F7079F0007800900F8'
    )
    for ($b = 0; $b -lt 3; $b++) { for ($i = 0; $i -lt $blocks[$b].Length / 2; $i++) { $edid[128 * $b + $i] = [Convert]::ToByte($blocks[$b].Substring(2 * $i, 2), 16) } }
    $edid[255] = 0x8A; $edid[383] = 0x90
    , $edid
}

# Every key and value of the stand-in, as text.
function Get-Picture([string] $Path = '') {
    $key = if ($Path) { $Base.OpenSubKey($Path) } else { $Base }
    foreach ($n in $key.GetValueNames() | Sort-Object) {
        $v = $key.GetValue($n); if ($v -is [byte[]]) { $v = [BitConverter]::ToString($v) }
        "$Path|$n=$($v -join ',')"
    }
    foreach ($n in $key.GetSubKeyNames() | Sort-Object) { $sub = if ($Path) { "$Path\$n" } else { $n }; "[$sub]"; Get-Picture $sub }
    if ($Path) { $key.Close() }
}

# Whether the stand-in is as it was; says what isn't.
function Test-AsBefore {
    $changes = @(Compare-Object $before @(Get-Picture))
    foreach ($c in $changes) { Write-Host "  $($c.SideIndicator) $($c.InputObject)" }
    -not $changes
}

$OldEntry = "$Headset\1&aaaaaaa&0&UID0"
$NewPath = "$Headset\5&bbbbbbb&0&UID45317"
$RealWriteBlock = ${function:Write-Block}
# In place of the graphics card and of Windows' device list.
# Used: what the driver says it uses. Older: what NvAPI_GPU_GetEDID gives, the same unless said otherwise.
function New-Headset($Used, $Registry = $null, $Older = $Used) {
    [pscustomobject]@{ Target = 45317; CardLow = 7; CardHigh = 0; Edid = $Older; Active = $Used; ActiveCode = 0; ActiveKind = 0; Monitor = (Get-RealEdid); MonitorCode = 0; Registry = $Registry; RegistryCode = $(if ($Registry) { 0 } else { -1 }) }
}
$script:TheHeadset = New-Headset (Get-RealEdid)
function Get-Headset { if (-not $script:TheHeadset) { throw 'stand-in: no headset' }; $script:TheHeadset }
$script:Displays2 = @()
function Get-WindowsDisplays { $script:Displays2 }
function New-Display($Output, $Usage, $Card = 7) { [pscustomobject]@{ Output = $Output; Name = "display $Output"; Usage = $Usage; CardLow = $Card; CardHigh = 0 } }
$script:Boot = [datetime] '2000-01-01'
function Get-BootTime { $script:Boot }
function Get-SteamVrLog { Join-Path $Folder 'vrcompositor.txt' }
function Assert-Ready { }
# Makes a block's checksum right again.
function Set-Checksum([byte[]] $Edid, [int] $Block) {
    $sum = 0; for ($i = 0; $i -lt 127; $i++) { $sum += $Edid[128 * $Block + $i] }
    $Edid[128 * $Block + 127] = (256 - $sum % 256) % 256
}
function Get-NewEntryPath($Target) { $NewPath }

function Reset-StandIn([switch] $NoEntry) {
    foreach ($n in $Base.GetSubKeyNames()) { $Base.DeleteSubKeyTree($n) }
    $Base.CreateSubKey('SOFTWARE').Close() # there on every PC, and undo must leave it
    $k = $Base.CreateSubKey("$Displays\GSM7707\5&bbbbbbb&0&UID45313\Device Parameters"); $k.SetValue('EDID', [byte[]] (1, 2, 3), 'Binary'); $k.Close()
    if (-not $NoEntry) {
        $k = $Base.CreateSubKey($OldEntry); $k.SetValue('HardwareID', [string[]] 'MONITOR\SNYC207', 'MultiString'); $k.Close()
        $k = $Base.CreateSubKey("$OldEntry\Device Parameters"); $k.SetValue('EDID', [byte[]] (4, 5, 6), 'Binary'); $k.Close()
    }
    Set-Item function:script:Write-Block $RealWriteBlock
}
# From the n-th block on, writing fails.
function Stop-AtBlock([int] $Number) {
    $script:Left = $Number - 1
    Set-Item function:script:Write-Block { param($Key, $Name, $Block) if ($script:Left-- -le 0) { throw 'stand-in failure' }; $Key.SetValue($Name, $Block, 'Binary') }
}

try {
    # The changed EDID.
    $edid = Get-RealEdid; $copy = [byte[]] $edid.Clone(); $new = Get-ChangedEdid $edid
    $different = @(0..383 | Where-Object { $edid[$_] -ne $new[$_] })
    Check 'only maker and checksum change' (($different -join ',') -eq '8,9,127')
    Check 'the new bytes' ($new[8] -eq 0x62 -and $new[9] -eq 0x54 -and $new[127] -eq 0x41)
    Check 'the original is left alone' (-not (Compare-Object $edid $copy -SyncWindow 0))
    Check 'both are the PS VR2' ((Test-Headset $edid) -and (Test-Headset $new))
    Check 'changing it twice is the same' (-not (Compare-Object $new (Get-ChangedEdid $new) -SyncWindow 0))
    foreach ($at in 20, 200, 300) {
        $bad = [byte[]] $edid.Clone(); $bad[$at] = $bad[$at] -bxor 1
        Check "a wrong checksum in block $([Math]::Floor($at / 128)) is refused" ((Get-Failure { Get-ChangedEdid $bad }) -like "Block $([Math]::Floor($at / 128)) of the headset's*")
    }
    Check 'a missing block is refused' ((Get-Failure { Get-ChangedEdid ([byte[]] $edid[0..255]) }) -like '*incomplete*')
    Check 'headset block version 2' ((Get-HeadsetBlockVersion $edid) -eq 2)
    $none = [byte[]] $edid.Clone(); $none[142] = 0
    Check 'no headset block' ((Get-HeadsetBlockVersion $none) -eq 0)

    # apply and undo.
    foreach ($case in @{ New = $false; Bare = $false }, @{ New = $true; Bare = $false }, @{ New = $true; Bare = $true }) {
        $NewEntry = $case.New; $name = "NewEntry=$($case.New), no entry before=$($case.Bare)"
        Reset-StandIn -NoEntry:$case.Bare; $before = Get-Picture
        Set-Ours (Get-Change)
        $entries = @(Get-Entries)
        Check "${name}: every entry has ours" ($entries.Count -ge 1 -and -not ($entries | Where-Object { $_.Kind -ne 'ours' }))
        $key = Open-Key $entries[0].Override
        for ($b = 0; $b -lt 3; $b++) { Check "${name}: block $b" (-not (Compare-Object $key.GetValue("$b") ([byte[]] $new[(128 * $b)..(128 * $b + 127)]) -SyncWindow 0)) }
        $key.Close()
        Set-Ours (Get-Change)
        Check "${name}: apply can be repeated" (-not (Get-Entries | Where-Object { $_.Kind -ne 'ours' }))
        Remove-Ours
        Check "${name}: undo restores exactly" (Test-AsBefore)

        # Interrupted: the program ends at once (Write-Ours), or the error is handled (Set-Ours).
        for ($n = 1; $n -le 3; $n++) {
            Reset-StandIn -NoEntry:$case.Bare
            $change = Get-Change; Stop-AtBlock $n
            Check "${name}: ended at block $n" ((Get-Failure { Write-Ours $change }) -eq 'stand-in failure')
            Set-Item function:script:Write-Block $RealWriteBlock
            Check "${name}: apply again after an end at block $n" ((Get-Failure { Set-Ours (Get-Change) }) -eq '')
            Remove-Ours
            Check "${name}: undo after an end at block $n restores exactly" (Test-AsBefore)
            Stop-AtBlock $n
            Check "${name}: a failure at block $n is said" ((Get-Failure { Set-Ours (Get-Change) }) -like 'Writing failed, everything was taken back*')
            Check "${name}: and taken back exactly" (Test-AsBefore)
        }
        # Ended between the note and the first key, and with only the outer keys made.
        Reset-StandIn -NoEntry:$case.Bare
        $change = Get-Change; Set-Noted $change.NewKeys
        for ($n = 0; $n -le $change.NewKeys.Count; $n++) {
            Set-Noted $change.NewKeys
            for ($i = 0; $i -lt $n; $i++) { $Base.CreateSubKey($change.NewKeys[$i]).Close() }
            Remove-Ours
            Check "${name}: undo with $n keys made restores exactly" (Test-AsBefore)
        }
    }

    # A clean-up that fails too is said, and undo still works afterwards.
    $NewEntry = $false; Reset-StandIn; $before = Get-Picture; $real = ${function:Remove-Ours}
    Stop-AtBlock 1; Set-Item function:script:Remove-Ours { throw 'stand-in clean-up failure' }
    $said = Get-Failure { Set-Ours (Get-Change) }
    Set-Item function:script:Remove-Ours $real
    Check 'a failed clean-up is reported' ($said -like '*stand-in failure*stand-in clean-up failure*undo*')
    Remove-Ours
    Check 'undo after a failed clean-up restores exactly' (Test-AsBefore)

    # The note is lost: undo deletes nothing that isn't noted, and names it.
    $NewEntry = $false; Reset-StandIn; Set-Ours (Get-Change); $Base.DeleteSubKeyTree($Note); $before = Get-Picture
    $said = Get-Failure { Undo-Ours }
    Check 'lost note: undo names the key' ($said.Contains("HKLM\$OldEntry\Device Parameters\EDID_OVERRIDE") -and $said.Contains('regedit'))
    Check 'lost note: apply says so too' ((Get-Failure { Get-Change }) -like 'Our override is set already, but the note*lost*undo*Nothing was changed.')
    Check 'lost note: nothing is changed' (Test-AsBefore)
    # Only a part of the note is lost: what is noted goes, the rest is named.
    $NewEntry = $true; Reset-StandIn; $change = Get-Change; Set-Ours $change
    Set-Noted @($change.NewKeys | Where-Object { $_ -like "$NewPath*" })
    $said = Get-Failure { Undo-Ours }
    Check 'half a note: undo names only the key that stays' ($said.Contains("HKLM\$OldEntry\") -and -not $said.Contains($NewPath))
    Check 'half a note: the noted entry is gone, the other stays' (-not (Test-Key $NewPath) -and (Get-OverrideKind "$OldEntry\Device Parameters\EDID_OVERRIDE") -eq 'ours')
    # With its note, and with nothing set.
    $NewEntry = $false; Reset-StandIn; $before = Get-Picture; Set-Ours (Get-Change)
    Check 'undo says that it took it back' ((Undo-Ours) -like 'Taken back*')
    Check 'and did' (Test-AsBefore)
    Check 'undo with nothing set says so' ((Undo-Ours) -eq 'Nothing of ours is set.')

    # What others made stays.
    foreach ($foreign in 'full', 'empty') {
        Reset-StandIn; $k = $Base.CreateSubKey("$OldEntry\Device Parameters\EDID_OVERRIDE")
        if ($foreign -eq 'full') { $k.SetValue('0', [byte[]] (Get-RealEdid)[0..127], 'Binary') }
        $k.Close(); $before = Get-Picture
        $wanted = if ($foreign -eq 'full') { "*isn't ours, it stays*" } else { '*has no note of, it stays*' }
        Check "someone else's $foreign override: refused" ((Get-Failure { Get-Change }) -like $wanted)
        Remove-Ours
        Check "someone else's $foreign override: stays" (Test-AsBefore)
    }
    # Windows has started to use the entry that -NewEntry made.
    $NewEntry = $true; Reset-StandIn; Set-Ours (Get-Change)
    $k = $Base.CreateSubKey($NewPath); $k.SetValue('HardwareID', [string[]] 'MONITOR\SNYC207', 'MultiString'); $k.Close()
    Remove-Ours
    Check 'an entry that Windows uses stays, without our override' ((Test-Key $NewPath) -and (Get-OverrideKind "$NewPath\Device Parameters\EDID_OVERRIDE") -eq 'none' -and -not (Test-Key $Note))

    # Too little room in an extension block: refused before anything is written.
    Check 'free bytes of the real EDID' ((@(Get-FreeBytes (Get-RealEdid)) -join ',') -eq '89,78')
    foreach ($case in @{ Block = 1; End = 126; Free = 1 }, @{ Block = 1; End = 125; Free = 2 }, @{ Block = 2; End = 120; Free = 1 }, @{ Block = 2; End = 119; Free = 2 }) {
        $tight = Get-RealEdid; $tight[128 * $case.Block + 2] = $case.End; Set-Checksum $tight $case.Block
        $name = "$($case.Free) free bytes in block $($case.Block)"
        Check "${name}: counted" (@(Get-FreeBytes $tight)[$case.Block - 1] -eq $case.Free)
        $NewEntry = $true; Reset-StandIn; $before = Get-Picture; $script:TheHeadset = New-Headset $tight
        $said = Get-Failure { Start-Action 'apply' }
        if ($case.Free -lt 2) { Check "${name}: apply refuses and changes nothing" ($said -like "Block $($case.Block) *free bytes*Nothing was changed." -and (Test-AsBefore)) }
        else { Check "${name}: apply goes on" ($said -eq '' -and -not (Test-AsBefore 6>$null)) }
    }
    $timed = Get-RealEdid; $timed[128 + 38] = 1
    Check 'a timing takes 18 bytes' (@(Get-FreeBytes $timed)[0] -eq 71)
    $strange = Get-RealEdid; $strange[128] = 0x99; Set-Checksum $strange 1
    Check 'an unknown block is no reason to refuse' (@(Get-FreeBytes $strange)[0] -eq -1 -and (Get-Failure { Assert-Room $strange }) -eq '')
    $script:TheHeadset = New-Headset (Get-RealEdid)

    # NVIDIA's NvAPI_DISP_GetEdidData, with a stand-in for the driver: the monitor's EDID and the registry's kept apart.
    Add-Type -TypeDefinition $NvSource
    $script:Asked = @()
    $answer = [PsVr2Nv+GetEdidData] {
        param($id, $data, $kind)
        $m = [Runtime.InteropServices.Marshal]
        $which = $m::ReadInt32($kind); $buffer = $m::ReadIntPtr($data, 8)
        $script:Asked += "$id $which $($m::ReadInt32($data).ToString('x'))"
        if ($which -eq 4 -and $script:NoRegistry) { return -1 }
        if ($which -eq 0) { $m::WriteInt32($kind, 4) }
        $edid = Get-RealEdid; if ($which -ne 5) { $edid = Get-ChangedEdid $edid }
        if ($buffer -ne [IntPtr]::Zero) { if ($m::ReadInt32($data, 16) -lt 384) { return -2 }; $m::Copy($edid, 0, $buffer, 384) }
        $m::WriteInt32($data, 16, 384)
        0
    }
    $code = 99; $kindSaid = 99; $script:NoRegistry = $false
    $monitor = [PsVr2Nv]::ReadKind($answer, 77, [PsVr2Nv]::FromMonitor, [ref] $code, [ref] $kindSaid)
    Check 'the EDID from the headset' ($code -eq 0 -and $monitor.Length -eq 384 -and (Get-Maker $monitor) -eq 'SNY (its own)')
    Check 'asked as nvapi.h says' (($script:Asked -join ';') -eq '77 5 20038;77 5 20038')
    Check 'the EDID from the registry' ((Get-Maker ([PsVr2Nv]::ReadKind($answer, 77, [PsVr2Nv]::FromRegistry, [ref] $code, [ref] $kindSaid))) -eq 'XRT (ours)')
    $script:NoRegistry = $true
    Check 'none in the registry, and the code says so' ($null -eq [PsVr2Nv]::ReadKind($answer, 77, [PsVr2Nv]::FromRegistry, [ref] $code, [ref] $kindSaid) -and $code -eq -1)
    # The one in use is asked for by itself, and the driver says which kind it is.
    $o = New-Object PsVr2Nv+Output; $o.Id = 77; $script:Asked = @(); [PsVr2Nv]::ReadKinds($answer, $o)
    Check 'the EDID in use is kind 0' ($script:Asked[0] -eq '77 0 20038' -and (Get-Maker $o.Active) -eq 'XRT (ours)' -and $o.ActiveCode -eq 0)
    Check 'and the kind that the driver says is kept' ($o.ActiveKind -eq 4 -and (Get-KindName $o.ActiveKind) -eq 'from the registry')
    Check 'the other two are filled in' ((Get-Maker $o.Monitor) -eq 'SNY (its own)' -and $null -eq $o.Registry -and $o.RegistryCode -eq -1)

    # The result that status names, and that status changes nothing in the registry.
    $sny = Get-RealEdid; $xrt = Get-ChangedEdid $sny
    $lg = New-Display 45313 'Standard'
    foreach ($case in
        @{ Set = 'new'; Used = $xrt; Registry = $xrt; Usage = 'HeadMounted'; Want = 'RESULT A*Our change did it*' },
        @{ Set = 'new'; Used = $sny; Registry = $null; Usage = 'HeadMounted'; Want = 'RESULT A*can''t be put down to our change: *SNY*' },
        @{ Set = 'old'; Used = $xrt; Registry = $xrt; Usage = 'HeadMounted'; Want = 'RESULT A*can''t be put down*another output*' },
        @{ Set = 'new'; Used = $xrt; Registry = $xrt; Usage = 'HeadMounted'; Card = 8; Want = 'RESULT C so far*' },
        @{ Set = 'new'; Used = $xrt; Registry = $xrt; Usage = 'Standard'; Want = 'RESULT B*undo*' },
        @{ Set = 'new'; Used = $xrt; Registry = $xrt; Usage = ''; Want = 'RESULT C so far*restart*status again*' },
        @{ Set = 'new'; Used = $xrt; Registry = $xrt; Usage = ''; Restarted = $true; Want = 'RESULT C:*also after a restart*undo*' },
        @{ Set = 'new'; Used = $xrt; Registry = $xrt; Older = $sny; Usage = ''; Restarted = $true; Want = 'RESULT C:*' },
        @{ Set = 'new'; Used = $sny; Registry = $null; Older = $xrt; Usage = ''; Restarted = $true; Want = 'RESULT D:*' },
        @{ Set = 'new'; Used = $sny; Registry = $null; NoMonitor = $true; Usage = ''; Want = 'RESULT D so far*unknown*fails as well*' },
        @{ Set = 'new'; Used = $sny; Registry = $null; NoActive = $true; Usage = ''; Want = 'RESULT: C or D*code -5*' },
        @{ Set = 'new'; Used = $sny; Registry = $null; Usage = ''; Want = 'RESULT D so far*doesn''t read*restart*' },
        @{ Set = 'new'; Used = $sny; Registry = $xrt; Usage = ''; Want = 'RESULT D so far*reads our change but doesn''t use it*' },
        @{ Set = 'new'; Used = $sny; Registry = $null; Usage = ''; Restarted = $true; Want = 'RESULT D:*also after a restart*undo*' },
        @{ Set = 'old'; Used = $sny; Registry = $null; Usage = ''; Want = 'RESULT: none yet*not for the output*-NewEntry*' },
        @{ Set = ''; Used = $sny; Registry = $null; Usage = ''; Want = '*nothing of ours is set*hidden*as usual*' },
        @{ Set = ''; Used = $xrt; Registry = $xrt; Usage = ''; Want = '*not*any more*restart*' },
        @{ Set = 'new'; Used = $null; Registry = $null; Usage = ''; Want = 'RESULT: none yet*is it on*' }) {
        if (Test-Path -LiteralPath $Folder) { Remove-Item -LiteralPath $Folder -Recurse -Force }
        $NewEntry = $case.Set -eq 'new'; Reset-StandIn; $script:TheHeadset = New-Headset $sny; $script:Boot = [datetime] '2000-01-01'
        if ($case.Set) { Start-Action 'apply' | Out-Null }
        $script:TheHeadset = if ($case.Used) { New-Headset $case.Used $case.Registry } else { $null }
        if ($case['Older']) { $script:TheHeadset.Edid = $case.Older }
        if ($case['NoMonitor']) { $script:TheHeadset.Monitor = $null; $script:TheHeadset.MonitorCode = -5 }
        if ($case['NoActive']) { $script:TheHeadset.Active = $null; $script:TheHeadset.ActiveCode = -5 }
        $card = 7; if ($case['Card']) { $card = $case.Card }
        $script:Displays2 = @($lg); if ($case.Usage) { $script:Displays2 += New-Display 45317 $case.Usage $card }
        if ($case['Restarted']) { $script:Boot = (Get-Date).AddMinutes(1) }
        $before = Get-Picture; $said = @(Start-Action 'status')
        $result = @($said -like '*RESULT*')
        Check "result '$($case.Want)'" ($result.Count -eq 1 -and $result[0] -like $case.Want)
        if ($result.Count -ne 1 -or $result[0] -notlike $case.Want) { Write-Host "  it said: $($result -join ' / ')" }
        Check "result '$($case.Want)': status changes nothing" (Test-AsBefore)
    }
    $script:TheHeadset = New-Headset $sny; $script:Displays2 = @()

    # What is saved: the text of status, apply and undo, and each EDID once, complete.
    Remove-Item -LiteralPath $Folder -Recurse -Force
    $NewEntry = $true; Reset-StandIn
    Start-Action 'apply' | Out-Null; $script:TheHeadset = New-Headset $xrt $xrt
    $said = @(Start-Action 'status'); Start-Action 'undo' | Out-Null
    foreach ($n in 'apply', 'status', 'undo') { Check "$n is saved" (@(Get-ChildItem -LiteralPath $Folder -Filter "$n-*.txt").Count -eq 1) }
    $file = @(Get-ChildItem -LiteralPath $Folder -Filter 'status-*.txt')[0]
    Check 'what status said is in its file' (-not (Compare-Object @($said[0..($said.Count - 2)]) @([IO.File]::ReadAllLines($file.FullName)) -SyncWindow 0))
    $kept = @(Get-ChildItem -LiteralPath $Folder -Filter 'edid-monitor-*.bin')
    Check "the headset's EDID is saved once, complete" ($kept.Count -eq 1 -and -not (Compare-Object ([IO.File]::ReadAllBytes($kept[0].FullName)) $sny -SyncWindow 0))
    Check 'the one from the registry too' (@(Get-ChildItem -LiteralPath $Folder -Filter 'edid-registry-*.bin').Count -eq 1)
    Check 'when undo ran is known' (((Get-Date) - (Get-LastRun 'undo')).TotalMinutes -lt 5)
    Check 'the real folder is outside the repository' ($RealFolder -eq "$env:LOCALAPPDATA\PSVR2-DriverKit\headset-display" -and "$RealFolder\" -notlike "$(Split-Path (Split-Path $PSScriptRoot))\*")
    # A folder that can't be written doesn't stop apply or undo, and is said.
    $real = $Folder; $Folder = Join-Path $file.FullName 'inside a file'; $script:TheHeadset = New-Headset $sny
    Reset-StandIn; $before = Get-Picture
    Check 'apply without its files' (((Start-Action 'apply') -join "`n") -like '*could not be saved*Set. Now*Could not be saved*' -and (Get-OverrideKind "$NewPath\Device Parameters\EDID_OVERRIDE") -eq 'ours')
    Check 'undo without its files' (((Start-Action 'undo') -join "`n") -like 'Taken back*Could not be saved*' -and (Test-AsBefore))
    $Folder = $real

    # An entry that Windows made under our maker: shown, and undo leaves it.
    $NewEntry = $true; Reset-StandIn; Start-Action 'apply' | Out-Null
    $k = $Base.CreateSubKey("$Displays\XRTC207\5&bbbbbbb&0&UID45317"); $k.SetValue('HardwareID', [string[]] 'MONITOR\XRTC207', 'MultiString'); $k.Close()
    Check 'status shows the XRTC207 entry' (((Start-Action 'status') -join "`n") -like '*XRTC207\5&bbbbbbb&0&UID45317: made by Windows*')
    Start-Action 'undo' | Out-Null
    Check 'undo leaves the XRTC207 entry' (Test-Key "$Displays\XRTC207\5&bbbbbbb&0&UID45317")
    Reset-StandIn
    Check 'no XRTC207 entry, no word of it' (((Start-Action 'status') -join "`n") -notlike '*XRTC207*')

    # The hint to restart, and a disk repair that waits for it.
    foreach ($case in @{ Boot = 'autocheck autochk *'; Warn = $false }, @{ Boot = 'autocheck autochk /m /f \Device\HarddiskVolume2', 'autocheck autochk *'; Warn = $true }) {
        Reset-StandIn
        $k = $Base.CreateSubKey('SYSTEM\CurrentControlSet\Control\Session Manager'); $k.SetValue('BootExecute', [string[]] $case.Boot, 'MultiString'); $k.Close()
        foreach ($n in 'apply', 'undo') {
            $said = (Start-Action $n) -join "`n"
            Check "$n says to restart if nothing changed" ($said -like '*restart the PC*')
            Check "${n}: warning of a disk repair = $($case.Warn)" (($said -like '*CAREFUL: a disk repair*HarddiskVolume2*') -eq $case.Warn)
        }
    }
    # That setting can't be read: undo and apply go on, and say so.
    $realOpen = ${function:Open-Key}
    Reset-StandIn; $before = Get-Picture
    Set-Item function:script:Open-Key { param([string] $Path) if ($Path -like '*Session Manager') { throw 'stand-in: not readable' }; $Base.OpenSubKey($Path) }
    $said = (Start-Action 'apply') -join "`n"
    Check 'apply goes on without the disk repair setting' ($said -like '*Set. Now*disk repair*could not be read: stand-in*')
    $said = (Start-Action 'undo') -join "`n"
    Set-Item function:script:Open-Key $realOpen
    Check 'undo goes on without it' ($said -like 'Taken back*disk repair*could not be read: stand-in*' -and (Test-AsBefore))

    # SteamVR's log.
    $log = Get-SteamVrLog
    $took = 'Thu Dec 24 2026 17:23:21.326 [Info] - Creating nvapi display. requested size: 4000 2040, preferred refresh: 89.910004'
    $rate = 'Thu Dec 24 2026 17:23:21.844 [Info] - [NvAPI] Current headset frequency: 89.91Hz'
    Check 'SteamVR: no log' ((Get-SteamVrText (Join-Path $Folder 'none.txt') $null) -eq 'no log found')
    [IO.File]::WriteAllLines($log, [string[]] @('Thu Dec 24 2026 17:23:20.465 [Info] - Headset is using direct mode'))
    Check 'SteamVR: never took it' ((Get-SteamVrText $log $null) -like "hasn't taken*")
    [IO.File]::WriteAllLines($log, [string[]] @(($took -replace '17:23', '16:01'), ($rate -replace '17:23', '16:01'), $took, $rate))
    Check 'SteamVR: the last time counts' ((Get-SteamVrText $log $null) -like "took*4000x2040, 89.91 Hz*2026-12-24 17:23:21")
    Check 'SteamVR: after undo' ((Get-SteamVrText $log ([datetime] '2026-12-24 17:00')) -like '*finds the headset again')
    Check 'SteamVR: before undo' ((Get-SteamVrText $log ([datetime] '2026-12-24 18:00')) -like '*before the last undo*')
    [IO.File]::WriteAllLines($log, [string[]] @($took, $rate, ($took -replace '17:23', '17:40')))
    Check 'SteamVR: tried without a picture' ((Get-SteamVrText $log ([datetime] '2026-12-24 17:30')) -like 'tried*no picture rate followed')
    $open = New-Object IO.FileStream($log, [IO.FileMode]::Open, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)
    try { Check 'SteamVR: read while it writes' ((Get-SteamVrText $log $null) -like 'tried*') } finally { $open.Dispose() }
} finally {
    $Base.Close()
    $User.DeleteSubKeyTree($StandIn)
    if ($Folder -like '*\PSVR2DriverKit-test-*' -and (Test-Path -LiteralPath $Folder)) { Remove-Item -LiteralPath $Folder -Recurse -Force }
}
"$script:Passed passed, $script:Failed failed"
exit [int] ($script:Failed -gt 0)
