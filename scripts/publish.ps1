#Requires -Version 5.1
<#
.SYNOPSIS
    Builds the update manifest and catalogue that the launcher fetches from the
    update server.

.DESCRIPTION
    Walks a game folder, hashes every game file (SHA-256) and writes two JSON
    documents that are uploaded to the server:

        <OutDir>\manifests\<Version>.json   full file list (path/size/sha256)
        <OutDir>\updates.json               the release catalogue

    The launcher compares its local folder against the manifest and downloads
    only the files whose size or hash differ, then deletes files that dropped
    out of the manifest - exactly like pulling a git tree.

    Launcher-owned files are never listed (SELauncher.exe, SELauncher/, 
    launcher_config.json, engine.log).

    Publish order matters so a client never sees a manifest before its files:
        1. upload the changed game files
        2. upload manifests\<Version>.json
        3. upload updates.json last (this is what advertises the new version)

.PARAMETER GameDir
    Folder that mirrors what is served (the folder you upload from).

.PARAMETER OutDir
    Folder to write updates.json and manifests\ into. If it already contains
    an updates.json, its entries are kept and this version is inserted.

.PARAMETER Version
    Version being published, e.g. 1.2.0.

.PARAMETER Changes
    One or more changelog lines for the Updates tab.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\publish.ps1 `
        -GameDir  ..\..\gamefiles `
        -OutDir   ..\..\publish `
        -Version  1.2.0 `
        -Changes  "Added a new audio output system.", "Fixed voice chat."
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$GameDir,
    [Parameter(Mandatory = $true)][string]$OutDir,
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$Title,
    [string]$Date = (Get-Date -Format "dd-MM-yyyy"),
    [string]$Channel = "stable",
    [ValidateSet("game", "launcher")][string]$Kind = "game",
    [string]$Base = "",
    [string[]]$Changes = @(),
    [string[]]$Exclude = @(),
    [switch]$NoCatalogue
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

# Paths that must never appear in a manifest: runtime state the client rewrites
# for itself, plus the launcher's own staging folder. Which of the launcher's
# files count as "runtime" depends on what is being published.
$IgnoreFiles = @()
$IgnorePrefixes = @("manifests/")
if ($Kind -eq "launcher") {
    # The launcher bundle *is* the payload: SELauncher.exe and SELauncher/ are
    # kept, and only the state files and the updater's staging folder are dropped.
    $IgnoreFiles = @(
        "launcher_config.json", "engine.log", "updates.json", "launcher.bat",
        "update_state.json", "launcher_update_state.json",
        "selauncher/launcher_config.json", "selauncher/updates.json",
        "selauncher/update_state.json", "selauncher/launcher_update_state.json",
        "selauncher/engine.log"
    )
    $IgnorePrefixes += "selauncher/update/"
} else {
    # A game manifest owns the game tree only - never the launcher's own files.
    $IgnoreFiles = @("selauncher.exe", "prelauncher.exe", "launcher_config.json", "engine.log", "updates.json", "launcher.bat")
    $IgnorePrefixes += "selauncher/"
}

function Info ($m) { Write-Host "[publish] $m" -ForegroundColor Cyan }
function Ok ($m) { Write-Host "[publish] $m" -ForegroundColor Green }

# ---------------------------------------------------------------------------
# Small JSON helpers. The documents are written by hand so the output is
# compact, stable and free of the ANSI escapes ConvertTo-Json adds.
# ---------------------------------------------------------------------------
function ConvertTo-JsonString([string]$s) {
    if ($null -eq $s) { $s = "" }
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    foreach ($ch in $s.ToCharArray()) {
        $code = [int]$ch
        if ($ch -eq '"') { [void]$sb.Append('\"') }
        elseif ($ch -eq '\') { [void]$sb.Append('\\') }
        elseif ($code -eq 10) { [void]$sb.Append('\n') }
        elseif ($code -eq 13) { [void]$sb.Append('\r') }
        elseif ($code -eq 9) { [void]$sb.Append('\t') }
        elseif ($code -lt 32) { [void]$sb.Append(('\u{0:x4}' -f $code)) }
        else { [void]$sb.Append($ch) }
    }
    [void]$sb.Append('"')
    return $sb.ToString()
}

# Reads a property that may be absent (older catalogues have no "manifest").
function Prop($obj, [string]$name) {
    if ($null -eq $obj) { return $null }
    $p = $obj.PSObject.Properties[$name]
    if ($p) { return $p.Value }
    return $null
}

function Write-EntryJson($e) {
    $kindValue = Prop $e "kind"
    $kind = if ($kindValue) { [string]$kindValue } else { "game" }
    $lines = New-Object System.Collections.Generic.List[string]
    $lines.Add('    {')
    $lines.Add(('      "version": {0},' -f (ConvertTo-JsonString ([string](Prop $e "version")))))
    $lines.Add(('      "date": {0},' -f (ConvertTo-JsonString ([string](Prop $e "date")))))
    $lines.Add(('      "channel": {0},' -f (ConvertTo-JsonString ([string](Prop $e "channel")))))
    $lines.Add(('      "title": {0},' -f (ConvertTo-JsonString ([string](Prop $e "title")))))
    $lines.Add(('      "kind": {0},' -f (ConvertTo-JsonString $kind)))
    $lines.Add(('      "size_kb": {0},' -f [long](Prop $e "size_kb")))
    $lines.Add(('      "manifest": {0},' -f (ConvertTo-JsonString ([string](Prop $e "manifest")))))

    $changelog = @()
    $changesValue = Prop $e "changes"
    if ($changesValue) { $changelog = @($changesValue) }
    if ($changelog.Count -eq 0) {
        $lines.Add('      "changes": []')
    } else {
        $lines.Add('      "changes": [')
        for ($i = 0; $i -lt $changelog.Count; $i++) {
            $comma = if ($i -lt $changelog.Count - 1) { "," } else { "" }
            $lines.Add(('        {0}{1}' -f (ConvertTo-JsonString ([string]$changelog[$i])), $comma))
        }
        $lines.Add('      ]')
    }
    $lines.Add('    }')
    return ($lines -join "`r`n")
}

function Write-Utf8NoBom([string]$path, [string]$text) {
    [System.IO.File]::WriteAllText($path, $text, (New-Object System.Text.UTF8Encoding($false)))
}

# ---------------------------------------------------------------------------
$GameDir = (Resolve-Path -LiteralPath $GameDir).Path.TrimEnd('\', '/')
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path -LiteralPath $OutDir).Path
$manifestDir = Join-Path $OutDir "manifests"
New-Item -ItemType Directory -Force -Path $manifestDir | Out-Null

if (-not $Title) { $Title = if ($Kind -eq "launcher") { "Launcher $Version" } else { "Game files $Version" } }

Info "scanning $GameDir"
$files = Get-ChildItem -LiteralPath $GameDir -Recurse -File | Sort-Object FullName

$records = New-Object System.Collections.Generic.List[string]
$count = 0
$total = [long]0
foreach ($f in $files) {
    $rel = $f.FullName.Substring($GameDir.Length).TrimStart('\', '/').Replace('\', '/')
    $lower = $rel.ToLowerInvariant()
    if ($IgnoreFiles -contains $lower) { continue }
    $skip = $false
    foreach ($prefix in $IgnorePrefixes) { if ($lower.StartsWith($prefix)) { $skip = $true; break } }
    if (-not $skip) {
        # -Exclude entries are relative paths; an entry drops itself and
        # everything beneath it (e.g. "cstrike/download" excludes that whole
        # folder, which holds content downloaded from game servers).
        foreach ($ex in $Exclude) {
            $e = $ex.Trim('/').Replace('\', '/').ToLowerInvariant()
            if ($e -and ($lower -eq $e -or $lower.StartsWith($e + '/'))) { $skip = $true; break }
        }
    }
    if ($skip) { continue }

    $hash = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $total += $f.Length
    $records.Add(('    {{ "path": {0}, "size": {1}, "sha256": {2} }}' -f `
        (ConvertTo-JsonString $rel), $f.Length, (ConvertTo-JsonString $hash)))
    $count++
    if ($count % 250 -eq 0) { Info "  hashed $count files..." }
}

Info "hashed $count files, $([math]::Round($total / 1MB, 1)) MB"

# --- manifest ---------------------------------------------------------------
# Launcher manifests get their own name so they can never collide with a game
# manifest that happens to carry the same version number.
$manifestName = if ($Kind -eq "launcher") { "launcher-$Version.json" } else { "$Version.json" }
$manifestPath = Join-Path $manifestDir $manifestName
$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine('{')
[void]$sb.AppendLine(('  "version": {0},' -f (ConvertTo-JsonString $Version)))
[void]$sb.AppendLine(('  "base": {0},' -f (ConvertTo-JsonString $Base)))
[void]$sb.AppendLine('  "files": [')
for ($i = 0; $i -lt $records.Count; $i++) {
    $comma = if ($i -lt $records.Count - 1) { "," } else { "" }
    [void]$sb.AppendLine($records[$i] + $comma)
}
[void]$sb.AppendLine('  ]')
[void]$sb.AppendLine('}')
Write-Utf8NoBom $manifestPath $sb.ToString()
Ok "wrote $manifestPath"

if ($NoCatalogue) {
    Ok "catalogue skipped (-NoCatalogue)"
    exit 0
}

# --- catalogue --------------------------------------------------------------
$cataloguePath = Join-Path $OutDir "updates.json"
$existing = @()
if (Test-Path -LiteralPath $cataloguePath) {
    try {
        $parsed = Get-Content -LiteralPath $cataloguePath -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($parsed.updates) { $existing = @($parsed.updates) }
    } catch {
        Info "existing updates.json could not be parsed; starting a fresh catalogue"
        $existing = @()
    }
}

# Drop any entry this publish replaces (same kind + version).
$kept = @()
foreach ($e in $existing) {
    $kindValue = Prop $e "kind"
    $ekind = if ($kindValue) { [string]$kindValue } else { "game" }
    if ($ekind -eq $Kind -and [string](Prop $e "version") -eq $Version) { continue }
    $kept += $e
}

$newEntry = [pscustomobject]@{
    version  = $Version
    date     = $Date
    channel  = $Channel
    title    = $Title
    kind     = $Kind
    size_kb  = [long][math]::Round($total / 1KB)
    manifest = "manifests/$manifestName"
    changes  = @($Changes)
}

$blocks = New-Object System.Collections.Generic.List[string]
$blocks.Add((Write-EntryJson $newEntry))
foreach ($e in $kept) { $blocks.Add((Write-EntryJson $e)) }

$catalogue = "{`r`n  `"updates`": [`r`n" + ($blocks -join ",`r`n") + "`r`n  ]`r`n}`r`n"
Write-Utf8NoBom $cataloguePath $catalogue
Ok "wrote $cataloguePath ($($kept.Count + 1) entries)"

Ok "done. Upload manifests\$manifestName and updates.json to the server."
