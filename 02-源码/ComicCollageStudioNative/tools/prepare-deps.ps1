#Requires -Version 5.1
<#
.SYNOPSIS
  Downloads, verifies and prepares the pinned third-party dependencies.

.DESCRIPTION
  Reads third_party/manifest.json, downloads anything missing into
  third_party/downloads, verifies every archive against its recorded SHA256,
  then unpacks it into the prepared location that CMake expects.

  Nothing is downloaded during CMake configure or during a normal build: if a
  dependency is missing the configure fails with a message pointing here, so a
  package can never be produced with a silently absent PDF or image codec.

  Use -Force to re-verify and re-extract from scratch.
#>
[CmdletBinding()]
param(
    [switch]$Force,
    [string]$RepoRoot
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

if (-not $RepoRoot) {
    # $PSScriptRoot is empty in this Windows PowerShell when the file is invoked
    # through `powershell -File`; fall back to the invocation path.
    $scriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
    if (-not $scriptDir) {
        $scriptDir = (Get-Location).Path
        if (Test-Path -LiteralPath (Join-Path $scriptDir 'tools')) { $scriptDir = Join-Path $scriptDir 'tools' }
    }
    $RepoRoot = Split-Path -Parent $scriptDir
}
$RepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path

function Write-Step { param([string]$Message) Write-Host "==> $Message" -ForegroundColor Cyan }
function Write-Ok { param([string]$Message) Write-Host "    $Message" -ForegroundColor Green }
function Write-Warn2 { param([string]$Message) Write-Host "    $Message" -ForegroundColor Yellow }

$manifestPath = Join-Path $RepoRoot 'third_party/manifest.json'
if (-not (Test-Path -LiteralPath $manifestPath)) {
    throw "Dependency manifest not found: $manifestPath"
}
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json

$downloads = Join-Path $RepoRoot 'third_party/downloads'
$thirdParty = Join-Path $RepoRoot 'third_party'
New-Item -ItemType Directory -Force -Path $downloads | Out-Null

function Get-RemoteFile {
    param([string]$Url, [string]$Destination, [string]$ExpectedSha256, [long]$ExpectedBytes)

    $name = Split-Path -Leaf $Destination
    if ((Test-Path -LiteralPath $Destination) -and -not $Force) {
        $existing = (Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($existing -eq $ExpectedSha256) {
            Write-Ok "$name already present and verified"
            return
        }
        Write-Warn2 "$name hash mismatch; re-downloading"
        Remove-Item -LiteralPath $Destination -Force
    }

    Write-Step "Downloading $name"
    $partial = "$Destination.partial"
    if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial -Force }
    Invoke-WebRequest -Uri $Url -OutFile $partial -UseBasicParsing -TimeoutSec 600
    Move-Item -LiteralPath $partial -Destination $Destination -Force

    $actual = (Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $ExpectedSha256) {
        Remove-Item -LiteralPath $Destination -Force -ErrorAction SilentlyContinue
        throw "SHA256 mismatch for $name`n  expected: $ExpectedSha256`n  actual  : $actual"
    }
    $actualBytes = (Get-Item -LiteralPath $Destination).Length
    if ($ExpectedBytes -gt 0 -and $actualBytes -ne $ExpectedBytes) {
        Write-Warn2 "size differs from manifest ($actualBytes vs $ExpectedBytes) but SHA256 matches"
    }
    Write-Ok "$name verified"
}

function Reset-Directory {
    param([string]$Path)
    if (Test-Path -LiteralPath $Path) { Remove-Item -LiteralPath $Path -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $Path | Out-Null
}

function Expand-TarGz {
    param([string]$Archive, [string]$Destination)
    # Windows 10 1803+ ships bsdtar as tar.exe and it handles .tar.gz natively.
    $tar = Get-Command tar.exe -ErrorAction SilentlyContinue
    if ($tar) {
        & tar.exe -xzf $Archive -C $Destination
        if ($LASTEXITCODE -ne 0) { throw "tar.exe failed extracting $Archive (exit $LASTEXITCODE)" }
        return
    }
    throw 'tar.exe is required to extract .tar.gz archives on this machine.'
}

foreach ($dep in $manifest.dependencies) {
    Write-Step "$($dep.name) $($dep.version)"
    $archiveName = [System.IO.Path]::GetFileName(([uri]$dep.url).AbsolutePath)
    if ($dep.pscustomobject.PSObject.Properties.Name -contains 'archiveName' -and $dep.archiveName) {
        $archiveName = $dep.archiveName
    }
    $archive = Join-Path $downloads $archiveName
    Get-RemoteFile -Url $dep.url -Destination $archive -ExpectedSha256 $dep.sha256 -ExpectedBytes $dep.bytes

    $target = Join-Path $RepoRoot $dep.prepareInto
    switch ($dep.kind) {
        'nupkg' {
            # A .nupkg is a zip with a different extension.
            if ($Force -or -not (Test-Path -LiteralPath (Join-Path $target 'build/native/include/WebView2.h'))) {
                Reset-Directory $target
                $staging = Join-Path $downloads 'wv2-extract'
                Reset-Directory $staging
                $zipCopy = Join-Path $downloads 'webview2-sdk.zip'
                Copy-Item -LiteralPath $archive -Destination $zipCopy -Force
                Expand-Archive -LiteralPath $zipCopy -DestinationPath $staging -Force
                Move-Item -LiteralPath (Join-Path $staging '*') -Destination $target -Force
                Remove-Item -LiteralPath $staging -Recurse -Force
                Remove-Item -LiteralPath $zipCopy -Force
                Write-Ok "prepared into $(Split-Path -Leaf $target)"
            } else { Write-Ok 'already prepared' }
        }
        'zip' {
            if ($dep.name -eq 'nlohmann/json') {
                $header = Join-Path $target 'include/nlohmann/json.hpp'
                if ($Force -or -not (Test-Path -LiteralPath $header)) {
                    Reset-Directory $target
                    $staging = Join-Path $downloads 'json-extract'
                    Reset-Directory $staging
                    Expand-Archive -LiteralPath $archive -DestinationPath $staging -Force
                    $single = Join-Path $staging 'single_include'
                    if (-not (Test-Path -LiteralPath $single)) { throw "include.zip layout unexpected: single_include missing" }
                    New-Item -ItemType Directory -Force -Path (Join-Path $target 'include') | Out-Null
                    Move-Item -LiteralPath (Join-Path $single 'nlohmann') -Destination (Join-Path $target 'include') -Force
                    Remove-Item -LiteralPath $staging -Recurse -Force
                    Write-Ok "prepared into $(Split-Path -Leaf $target)"
                } else { Write-Ok 'already prepared' }
            } else { throw "No extractor configured for zip dependency $($dep.name)" }
        }
        'tar.gz' {
            if ($dep.name -eq 'PDFium') {
                if ($Force -or -not (Test-Path -LiteralPath (Join-Path $target 'include/fpdfview.h'))) {
                    Reset-Directory $target
                    Expand-TarGz -Archive $archive -Destination $target
                    Write-Ok "prepared into $(Split-Path -Leaf $target)"
                } else { Write-Ok 'already prepared' }
            } elseif ($dep.name -eq 'libwebp') {
                # The upstream tarball already contains a libwebp-1.4.0/ root, so
                # extracting into third_party/src yields src/libwebp-1.4.0/libwebp-1.4.0.
                $sourceDir = Join-Path $target 'libwebp-1.4.0'
                if ($Force -or -not (Test-Path -LiteralPath (Join-Path $sourceDir 'CMakeLists.txt'))) {
                    Reset-Directory $target
                    Expand-TarGz -Archive $archive -Destination $target
                    if (-not (Test-Path -LiteralPath (Join-Path $sourceDir 'CMakeLists.txt'))) {
                        throw "libwebp layout unexpected: $sourceDir/CMakeLists.txt missing"
                    }
                    Write-Ok "prepared into $(Split-Path -Leaf $target)"
                } else { Write-Ok 'already prepared' }
            } else { throw "No extractor configured for tar.gz dependency $($dep.name)" }
        }
        default { throw "Unknown dependency kind '$($dep.kind)' for $($dep.name)" }
    }
}

Write-Host ''
Write-Host 'All dependencies verified and prepared.' -ForegroundColor Green
Write-Host "  third_party/webview2-sdk   WebView2 SDK (header + static loader)"
Write-Host "  third_party/pdfium         PDFium $($manifest.dependencies[1].version)"
Write-Host "  third_party/json           nlohmann/json $($manifest.dependencies[2].version)"
Write-Host "  third_party/src/libwebp-1.4.0  libwebp source"
Write-Host ''
