<#
Makes PSVR2-DriverKit-<version>-Windows-Setup.exe from a finished package (windows\package.ps1). Nothing is built, downloaded or uploaded.

  powershell -NoProfile -ExecutionPolicy Bypass -File windows\installer\make-installer.ps1 -PackageDir <package.ps1's -OutDir>

The setup program is the package's own PSVR2-DriverKit.exe with the package's zip after its end: started like that, the app is
the setup (launcher-gui/src/win/setup.rs). Between the two: "DriverKit-setup1", the zip's size (8 bytes, the lowest first) and its
SHA-256 (32 bytes), which the setup checks before it writes anything.
#>
[CmdletBinding()]
param(
    # The folder with windows-release.json, the zip and the package's folder.
    [Parameter(Mandatory = $true)] [string] $PackageDir,
    # Where the setup program goes. Default: there too.
    [string] $OutDir = ''
)
$ErrorActionPreference = 'Stop'
$PackageDir = (Resolve-Path -LiteralPath $PackageDir).ProviderPath
if ($OutDir -eq '') { $OutDir = $PackageDir }
$OutDir = (New-Item -ItemType Directory -Force -Path $OutDir).FullName

$release = Get-Content -LiteralPath (Join-Path $PackageDir 'windows-release.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$zip = Join-Path $PackageDir $release.file
$app = Join-Path $PackageDir "$([IO.Path]::GetFileNameWithoutExtension($release.file))\PSVR2-DriverKit.exe"
$out = Join-Path $OutDir "PSVR2-DriverKit-$($release.version)-Windows-Setup.exe"
if (Test-Path -LiteralPath $out) { throw "$out is there already: remove it yourself, or pick another -OutDir." }
$sum = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash
if ($sum -ne $release.sha256) { throw "$zip isn't the one that windows-release.json names." }
$list = Get-Content -LiteralPath (Join-Path (Split-Path $app) 'package.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$listed = @($list.files | Where-Object { $_.path -eq 'PSVR2-DriverKit.exe' })[0].sha256
if ((Get-FileHash -LiteralPath $app -Algorithm SHA256).Hash -ne $listed) { throw "$app isn't the one that its package.json names." }

$mark = 'DriverKit-setup1'
$bytes = [IO.File]::ReadAllBytes($app)
if (-not [Text.Encoding]::GetEncoding(28591).GetString($bytes).Contains($mark)) { throw "$app is from before there was a setup: make the package again, with today's app." }
# Where the program ends by its own list of parts; the setup looks for the zip there.
$pe = [BitConverter]::ToInt32($bytes, 0x3C)
$first = $pe + 24 + [BitConverter]::ToUInt16($bytes, $pe + 20)
$end = 0
for ($i = 0; $i -lt [BitConverter]::ToUInt16($bytes, $pe + 6); $i++) {
    $end = [Math]::Max($end, [BitConverter]::ToUInt32($bytes, $first + 40 * $i + 16) + [BitConverter]::ToUInt32($bytes, $first + 40 * $i + 20))
}
if ($end -ne $bytes.Length) { throw "$app has something after its end already (a signature?): the setup couldn't find its package." }

$from = [IO.File]::OpenRead($zip)
$to = [IO.File]::Open($out, [IO.FileMode]::CreateNew)
try {
    $to.Write($bytes, 0, $bytes.Length)
    $to.Write([Text.Encoding]::ASCII.GetBytes($mark), 0, 16)
    $to.Write([BitConverter]::GetBytes([uint64]$from.Length), 0, 8)
    $hash = [byte[]]@(for ($i = 0; $i -lt 64; $i += 2) { [Convert]::ToByte($sum.Substring($i, 2), 16) })
    $to.Write($hash, 0, 32)
    $from.CopyTo($to)
} finally { $to.Dispose(); $from.Dispose() }
Write-Host "== $out ($([Math]::Round((Get-Item -LiteralPath $out).Length / 1MB, 1)) MB), version $($release.version), commit $($list.commit)"
Write-Host 'Read NOTICES.txt in the package before you give it to anyone: it says what is for testing only.'
