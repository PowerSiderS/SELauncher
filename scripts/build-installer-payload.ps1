#Requires -Version 5.1
[CmdletBinding()]
param(
	[Parameter(Mandatory = $true)][string]$Launcher,
	[Parameter(Mandatory = $true)][string]$Assets,
	[Parameter(Mandatory = $true)][string]$FfmpegDirectory,
	[Parameter(Mandatory = $true)][string]$FfmpegLicense,
	[Parameter(Mandatory = $true)][string]$OutputDirectory,
	[Parameter(Mandatory = $true)][string]$ResourceScript
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

foreach ($path in @($Launcher, $Assets, $FfmpegLicense)) {
	if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
		throw "Installer input is missing: $path"
	}
}
if (-not (Test-Path -LiteralPath $FfmpegDirectory -PathType Container)) {
	throw "FFmpeg directory is missing: $FfmpegDirectory"
}

$dlls = @()
foreach ($pattern in @('avcodec-*.dll', 'avformat-*.dll', 'avutil-*.dll', 'swresample-*.dll', 'swscale-*.dll')) {
	$match = @(Get-ChildItem -LiteralPath $FfmpegDirectory -Filter $pattern -File)
	if ($match.Count -ne 1) {
		throw "Expected one FFmpeg DLL for '$pattern' in $FfmpegDirectory; found $($match.Count)."
	}
	$dlls += $match[0]
}

New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
$OutputDirectory = (Resolve-Path -LiteralPath $OutputDirectory).Path
$makecab = Join-Path $env:WINDIR 'System32\makecab.exe'
if (-not (Test-Path -LiteralPath $makecab -PathType Leaf)) {
	throw "Windows makecab.exe was not found: $makecab"
}

$ddf = Join-Path $OutputDirectory 'payload.ddf'
$cabinet = Join-Path $OutputDirectory 'SELauncherPayload.cab'
$indexPath = Join-Path $OutputDirectory 'payload.index'
$launcher = (Resolve-Path -LiteralPath $Launcher).Path
$assets = (Resolve-Path -LiteralPath $Assets).Path
$FfmpegLicense = (Resolve-Path -LiteralPath $FfmpegLicense).Path

$lines = [System.Collections.Generic.List[string]]::new()
$lines.Add('.Set Cabinet=ON')
$lines.Add('.Set Compress=ON')
$lines.Add('.Set CompressionType=MSZIP')
$lines.Add('.Set CabinetNameTemplate=SELauncherPayload.cab')
$lines.Add(".Set DiskDirectory1=$OutputDirectory")
$lines.Add('.Set MaxDiskSize=0')
$lines.Add('.Set InfFileName=NUL')
$lines.Add('.Set RptFileName=NUL')
$lines.Add("`"$launcher`" `"SELauncher.exe`"")
$lines.Add('.Set DestinationDir=SELauncher')
$lines.Add("`"$assets`" `"SELauncherAssets.dll`"")
$index = [System.Collections.Generic.List[string]]::new()
$launcherInfo = Get-Item -LiteralPath $launcher
$index.Add("SELauncher.exe|$($launcherInfo.Length)")
$assetInfo = Get-Item -LiteralPath $assets
$index.Add("SELauncher/SELauncherAssets.dll|$($assetInfo.Length)")
foreach ($dll in $dlls) {
	$lines.Add("`"$($dll.FullName)`" `"$($dll.Name)`"")
	$index.Add("SELauncher/$($dll.Name)|$($dll.Length)")
}
$lines.Add("`"$FfmpegLicense`" `"FFMPEG_LICENSE.txt`"")
$licenseInfo = Get-Item -LiteralPath $FfmpegLicense
$index.Add("SELauncher/FFMPEG_LICENSE.txt|$($licenseInfo.Length)")

[System.IO.File]::WriteAllLines($ddf, $lines, [System.Text.Encoding]::ASCII)
$makecabLog = Join-Path $OutputDirectory 'makecab.log'
& $makecab /F $ddf *> $makecabLog
if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $cabinet -PathType Leaf)) {
	Get-Content -LiteralPath $makecabLog | Write-Error
	throw "makecab failed with exit code $LASTEXITCODE."
}

$utf8 = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllLines($indexPath, $index, $utf8)
$cabRc = $cabinet.Replace('\', '\\')
$indexRc = $indexPath.Replace('\', '\\')
$rc = @"
#include <windows.h>
SELAUNCHER_PAYLOAD RCDATA "$cabRc"
SELAUNCHER_PAYLOAD_INDEX RCDATA "$indexRc"
"@
[System.IO.File]::WriteAllText($ResourceScript, $rc, $utf8)
