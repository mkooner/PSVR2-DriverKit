<#
Tests for headset-display.ps1: the changed EDID, and that undo restores exactly what was there, also after an interrupted
apply. Everything happens in a stand-in under HKCU\Software, which is removed at the end. The real entries under HKLM and
the headset aren't touched.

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

$OldEntry = "$Headset\1&8713bca&0&UID0"
$NewPath = "$Headset\5&1012a81&0&UID45317"
$RealWriteBlock = ${function:Write-Block}
# In place of the graphics card and of Windows' device list.
function Get-Headset { [pscustomobject]@{ Target = 45317; Edid = (Get-RealEdid) } }
function Get-NewEntryPath($Target) { $NewPath }

function Reset-StandIn([switch] $NoEntry) {
    foreach ($n in $Base.GetSubKeyNames()) { $Base.DeleteSubKeyTree($n) }
    $Base.CreateSubKey('SOFTWARE').Close() # there on every PC, and undo must leave it
    $k = $Base.CreateSubKey("$Displays\GSM7707\5&1012a81&0&UID45313\Device Parameters"); $k.SetValue('EDID', [byte[]] (1, 2, 3), 'Binary'); $k.Close()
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
} finally {
    $Base.Close()
    $User.DeleteSubKeyTree($StandIn)
}
"$script:Passed passed, $script:Failed failed"
exit [int] ($script:Failed -gt 0)
