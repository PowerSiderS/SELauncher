#Requires -Version 5.1
<#
.SYNOPSIS
    Fetches every third-party dependency the SE Launcher needs to build.

.DESCRIPTION
    The repository deliberately does NOT track third-party sources or the
    prebuilt FFmpeg binaries (see .gitignore). This script recreates the exact
    layout the top-level CMakeLists.txt expects:

        third_party/RmlUi       RmlUi 5.1               (static UI library)
        third_party/freetype    FreeType VER-2-13-3      (font engine, source)
        third_party/prefix      FreeType build output    (freetype.lib + headers)
        third_party/ffmpeg      FFmpeg 9.0 LGPL shared   (headers + 5 DLLs)

    It is safe to re-run: existing checkouts/build output are skipped unless
    -Force is given.

.PARAMETER Generator
    CMake Visual Studio generator. Auto-detected (2022 > 2019 > 2017) when
    omitted. FreeType and the launcher must use the same one.

.PARAMETER Force
    Re-clone / re-build everything from scratch.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts\get_dependencies.ps1
    powershell -ExecutionPolicy Bypass -File scripts\get_dependencies.ps1 -Generator "Visual Studio 15 2017"
#>
[CmdletBinding()]
param(
    [string]$Generator,
    [string]$Arch = "x64",
    [switch]$Force
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
try {
    [Net.ServicePointManager]::SecurityProtocol =
        [Net.SecurityProtocolType]::Tls12 -bor [Net.SecurityProtocolType]::Tls13
} catch {
    # Older .NET (e.g. on Windows 7) has no Tls13 enum member.
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
}

# --- versions (keep in sync with the tables in README.md) -------------------
$RmlUiVersion    = "5.1"
$RmlUiUrl        = "https://github.com/mikke89/RmlUi.git"
$FreeTypeVersion = "VER-2-13-3"
$FreeTypeUrl     = "https://gitlab.freedesktop.org/freetype/freetype.git"
$FfmpegUrl       = "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-n9.0-latest-win64-lgpl-shared-9.0.zip"

$root = Split-Path -Parent $PSScriptRoot          # ...\SELauncher
$tp   = Join-Path $root "third_party"

function Info  ($m) { Write-Host "[deps] $m"    -ForegroundColor Cyan }
function Ok    ($m) { Write-Host "[deps] $m"    -ForegroundColor Green }

function Resolve-Generator {
    if ($Generator) { return $Generator }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $ver = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -property installationVersion 2>$null
        if ($ver) {
            switch ([int]($ver.Split('.')[0])) {
                17 { return "Visual Studio 17 2022" }
                16 { return "Visual Studio 16 2019" }
                15 { return "Visual Studio 15 2017" }
            }
        }
    }
    return "Visual Studio 15 2017"
}

function Clone-Repo ($url, $path, $tag, $label) {
    if ($Force -or -not (Test-Path (Join-Path $path ".git"))) {
        if (Test-Path $path) { Remove-Item $path -Recurse -Force }
        Info "cloning $label ($tag)"
        git clone --depth 1 --branch $tag $url $path
        if ($LASTEXITCODE -ne 0) { throw "git clone failed for $label" }
    } else {
        Info "$label already present"
    }
}

function Download-File ($url, $out) {
    # curl.exe (Windows 10 1803+ / Server 2019+ / CI runners) follows redirects
    # and retries better than Invoke-WebRequest. GitHub's release-asset host is
    # occasionally slow to accept connections, hence the generous retries.
    $curl = Get-Command curl.exe -ErrorAction SilentlyContinue
    if ($curl) {
        & $curl.Source --location --fail --silent --show-error `
            --retry 5 --retry-delay 2 --connect-timeout 30 `
            --output $out $url
        if ($LASTEXITCODE -ne 0) { throw "download failed (curl exit $LASTEXITCODE): $url" }
    } else {
        Invoke-WebRequest -Uri $url -OutFile $out -UseBasicParsing
    }
    if (-not (Test-Path $out) -or (Get-Item $out).Length -lt 10MB) {
        throw "download produced no usable file: $url"
    }
}

function Fetch-Ffmpeg ($dest) {
    if (-not $Force -and (Test-Path (Join-Path $dest "include")) -and (Test-Path (Join-Path $dest "bin"))) {
        Info "FFmpeg already present"
        return
    }
    Info "downloading FFmpeg 9.0 LGPL shared (BtbN, ~74 MB)"
    $zip = Join-Path $env:TEMP "ffmpeg-n9.0-win64-lgpl-shared.zip"
    Download-File $FfmpegUrl $zip

    $tmp = Join-Path $env:TEMP ("ffmpeg-x-" + [guid]::NewGuid().ToString("N"))
    try {
        Expand-Archive -Path $zip -DestinationPath $tmp -Force
        $inner = (Get-ChildItem $tmp -Directory | Select-Object -First 1).FullName
        New-Item -ItemType Directory -Force -Path (Join-Path $dest "bin") | Out-Null
        Copy-Item (Join-Path $inner "include")    -Destination $dest -Recurse -Force
        Copy-Item (Join-Path $inner "LICENSE.txt") -Destination $dest -Force
        foreach ($pat in "avcodec-*.dll","avformat-*.dll","avutil-*.dll","swresample-*.dll","swscale-*.dll") {
            Copy-Item (Join-Path $inner "bin\$pat") -Destination (Join-Path $dest "bin") -Force
        }
    } finally {
        Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item $zip -Force -ErrorAction SilentlyContinue
    }
}

# ---------------------------------------------------------------------------
New-Item -ItemType Directory -Force -Path $tp | Out-Null

$gen = Resolve-Generator
Info "generator: $gen  arch: $Arch"

# 1. Sources ---------------------------------------------------------------
Clone-Repo $RmlUiUrl    (Join-Path $tp "RmlUi")    $RmlUiVersion    "RmlUi"
Clone-Repo $FreeTypeUrl (Join-Path $tp "freetype") $FreeTypeVersion "FreeType"

# 2. FreeType static build -> third_party/prefix ---------------------------
$ftSrc = Join-Path $tp "freetype"
$ftBl  = Join-Path $tp "build\freetype"
$ftPfx = Join-Path $tp "prefix"
if ($Force -or -not (Test-Path (Join-Path $ftPfx "lib\freetype.lib"))) {
    Info "building FreeType -> third_party/prefix"
    & cmake -S $ftSrc -B $ftBl -G $gen -A $Arch `
        -DBUILD_SHARED_LIBS=OFF `
        -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON `
        -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON `
        -DCMAKE_INSTALL_PREFIX="$ftPfx"
    if ($LASTEXITCODE -ne 0) { throw "FreeType configure failed" }
    & cmake --build $ftBl --config Release
    if ($LASTEXITCODE -ne 0) { throw "FreeType build failed" }
    & cmake --install $ftBl --config Release
    if ($LASTEXITCODE -ne 0) { throw "FreeType install failed" }
} else {
    Info "FreeType already built (third_party/prefix)"
}

# 3. FFmpeg ----------------------------------------------------------------
Fetch-Ffmpeg (Join-Path $tp "ffmpeg")

Ok "dependencies ready. Configure the launcher with:"
Ok "  cmake -S . -B build/launcher -G `"$gen`" -A $Arch"
