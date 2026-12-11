#Requires -Version 5.1
<#
.SYNOPSIS
  Builds the standard portable delivery for Comic Collage Studio Native.

.DESCRIPTION
  Produces, under <source parent>/03-交付/ComicCollageStudioNative:

      portable-x64/            runnable directory (EXE, pdfium.dll, licences, README)
      ComicCollageStudioNative-x64.zip
      source/                  reproducible sources and lock files
      reports/                 filled in by tools/write-reports.ps1

  Safety rules this script obeys, because the development docs require them:

    * it recognises its OWN output directories and only clears a verified staging area
      INSIDE the delivery root, never a parent or a user directory;
    * it refuses to run when the build output is missing, so an empty "successful"
      package cannot be produced;
    * it never writes into the source tree.

  This file is deliberately ASCII-only: the Chinese user documentation lives in
  packaging/README.txt, which is copied verbatim.  Keeping the script ASCII means an
  encoding round-trip cannot corrupt it.

  Exit codes: 0 success, 1 failure with the reason on stderr.

.PARAMETER Configuration
  Build configuration to package. Default Release.

.PARAMETER SkipBuild
  Package what is already built instead of invoking CMake.
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'RelWithDebInfo', 'Debug')]
    [string]$Configuration = 'Release',
    [switch]$SkipBuild,
    [switch]$SkipReports,
    [string]$RepoRoot
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

# ---------------------------------------------------------------------------
# Paths, derived from the repository root so the script works from anywhere.
# ---------------------------------------------------------------------------
if (-not $RepoRoot) {
    $scriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
    if (-not $scriptDir) { $scriptDir = (Get-Location).Path }
    $RepoRoot = Split-Path -Parent $scriptDir
}
$RepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path
$SourceParent = Split-Path -Parent $RepoRoot

$DeliveryName = 'ComicCollageStudioNative'
# "03-交付" built from code points (U+4EA4 U+4ED8 = 交付).
#
# The literal is avoided deliberately: this script is invoked with `powershell -File`,
# and an encoding round-trip through a non-UTF-8 code page mangled the literal into
# mojibake in an earlier revision, silently writing the package to the wrong directory.
# Constructing from code points is immune to that.
$deliveryFolder = '03-' + [char]0x4EA4 + [char]0x4ED8

# 00-阅读入口与决策.md places the delivery at
#   D:\agent\2611\10-PS命名重构\03-交付\ComicCollageStudioNative
# i.e. a SIBLING of 02-源码, not inside it. $SourceParent is 02-源码, so the delivery
# root is its parent. An earlier revision joined onto $SourceParent and shipped to
# 02-源码\03-交付, one level too deep and not where the docs say.
$workspaceRoot = Split-Path -Parent $SourceParent
$DeliveryRoot = Join-Path $workspaceRoot $deliveryFolder
$Delivery = Join-Path $DeliveryRoot $DeliveryName
$Staging = Join-Path $DeliveryRoot '.staging'

function Write-Step { param([string]$Message) Write-Host "==> $Message" -ForegroundColor Cyan }
function Write-Ok { param([string]$Message) Write-Host "    $Message" -ForegroundColor Green }
function Write-Warn2 { param([string]$Message) Write-Host "    $Message" -ForegroundColor Yellow }
function Fail { param([string]$Message) Write-Host "ERROR: $Message" -ForegroundColor Red; exit 1 }

# Never delete anything that is not clearly inside the delivery root.
function Assert-SafeToRemove {
    param([string]$Path)
    $full = [System.IO.Path]::GetFullPath($Path)
    $root = [System.IO.Path]::GetFullPath($DeliveryRoot)
    if (-not $full.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) {
        Fail "refusing to remove '$full' because it is outside the delivery root '$root'"
    }
    if ($full -eq $root) { Fail 'refusing to remove the delivery root itself' }
    if ($full -eq [System.IO.Path]::GetPathRoot($full)) { Fail 'refusing to remove a drive root' }
}

function Get-DirectoryBytes {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { return [int64]0 }
    $sum = (Get-ChildItem -LiteralPath $Path -Recurse -File -ErrorAction SilentlyContinue |
            Measure-Object -Property Length -Sum).Sum
    if ($null -eq $sum) { return [int64]0 }
    return [int64]$sum
}

function Format-MiB { param([int64]$Bytes) return ('{0:N2} MiB' -f ($Bytes / 1MB)) }

function Replace-Tree {
    param([string]$Path)
    if (Test-Path -LiteralPath $Path) {
        Assert-SafeToRemove $Path
        Remove-Item -LiteralPath $Path -Recurse -Force
    }
}

# ---------------------------------------------------------------------------
# 1. Verify (or produce) the build.
# ---------------------------------------------------------------------------
Write-Step 'Verifying build output'
$buildDir = Join-Path $SourceParent (".build/windows-x64-" + $Configuration.ToLower())
$binDir = Join-Path $buildDir 'bin'
$exe = Join-Path $binDir 'ComicCollageStudioNative.exe'

if (-not $SkipBuild) {
    Write-Step 'Building'
    $envScript = Join-Path $RepoRoot 'tools/env.ps1'
    if (-not (Test-Path -LiteralPath $envScript)) { Fail "missing $envScript" }
    . $envScript -Quiet
    Push-Location $RepoRoot
    try {
        & cmake --preset windows-x64-release 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) { Fail 'cmake configure failed' }
        & cmake --build --preset windows-x64-release 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) { Fail 'cmake build failed' }
    } finally {
        Pop-Location
    }
    Write-Ok 'build completed'
}

if (-not (Test-Path -LiteralPath $exe)) {
    Fail "executable not found at $exe - build first, or omit -SkipBuild"
}
$exeBytes = (Get-Item -LiteralPath $exe).Length
Write-Ok ("executable: {0} ({1})" -f $exe, (Format-MiB $exeBytes))

$pdfiumDll = Join-Path $binDir 'pdfium.dll'
if (-not (Test-Path -LiteralPath $pdfiumDll)) {
    Fail "pdfium.dll missing from $binDir - a package without PDF support must not be produced"
}

# The embedded frontend must be present, or the app launches to an empty window.
$embedded = Join-Path $RepoRoot 'native/host/src/embedded_frontend.cpp'
if (-not (Test-Path -LiteralPath $embedded)) {
    Fail 'embedded_frontend.cpp is missing - run tools/embed_frontend.py first'
}
$embeddedText = Get-Content -LiteralPath $embedded -Raw
if ($embeddedText -notmatch 'kAssets\[\]' -or $embeddedText -match 'kAssets\[\] = \{\s*\}') {
    Fail 'the embedded frontend has no assets - run tools/embed_frontend.py after a frontend build'
}

# ---------------------------------------------------------------------------
# 2. Clean staging area inside the delivery root only.
# ---------------------------------------------------------------------------
Write-Step 'Preparing staging area'
New-Item -ItemType Directory -Force -Path $DeliveryRoot | Out-Null
Replace-Tree $Staging
New-Item -ItemType Directory -Force -Path $Staging | Out-Null

$portable = Join-Path $Staging 'portable-x64'
$reports = Join-Path $Staging 'reports'
$licences = Join-Path $portable 'licenses'
New-Item -ItemType Directory -Force -Path $portable, $reports, $licences | Out-Null

# ---------------------------------------------------------------------------
# 3. Populate the portable directory.
# ---------------------------------------------------------------------------
Write-Step 'Assembling portable-x64'
Copy-Item -LiteralPath $exe -Destination (Join-Path $portable 'ComicCollageStudioNative.exe')
Copy-Item -LiteralPath $pdfiumDll -Destination (Join-Path $portable 'pdfium.dll')

# Licences: copy what the dependencies require, and report anything missing rather than
# shipping without it silently.
$missingLicences = @()
$licenceMap = @(
    @{ From = 'third_party/pdfium/LICENSE';                                To = 'PDFium.txt';            Directory = $false },
    @{ From = 'third_party/pdfium/licenses';                               To = 'PDFium-third-party';    Directory = $true  },
    @{ From = 'third_party/src/libwebp-1.4.0/libwebp-1.4.0/COPYING';       To = 'libwebp.txt';           Directory = $false },
    @{ From = 'third_party/src/libwebp-1.4.0/libwebp-1.4.0/PATENTS';       To = 'libwebp-PATENTS.txt';   Directory = $false },
    @{ From = 'packaging/licenses/WebView2.txt';                            To = 'WebView2.txt';          Directory = $false },
    @{ From = 'packaging/licenses/nlohmann-json.txt';                       To = 'nlohmann-json.txt';     Directory = $false }
)
foreach ($entry in $licenceMap) {
    $from = Join-Path $RepoRoot $entry.From
    if (-not (Test-Path -LiteralPath $from)) {
        $missingLicences += $entry.From
        continue
    }
    $to = Join-Path $licences $entry.To
    if ($entry.Directory) {
        Copy-Item -LiteralPath $from -Destination $to -Recurse -Force
    } else {
        Copy-Item -LiteralPath $from -Destination $to -Force
    }
}
if ($missingLicences.Count -gt 0) {
    Write-Warn2 ("licence sources not found: " + ($missingLicences -join ', '))
}

# The Chinese user documentation is a separate file so this script stays ASCII-only.
$readmeSource = Join-Path $RepoRoot 'packaging/README.txt'
if (-not (Test-Path -LiteralPath $readmeSource)) {
    Fail 'packaging/README.txt is missing - the package must ship user documentation'
}
Copy-Item -LiteralPath $readmeSource -Destination (Join-Path $portable 'README.txt') -Force
Write-Ok 'licences and README staged'

# ---------------------------------------------------------------------------
# 4. Measure the package.
# ---------------------------------------------------------------------------
Write-Step 'Measuring package'
$portableBytes = Get-DirectoryBytes $portable
$pdfiumBytes = (Get-Item -LiteralPath $pdfiumDll).Length
$licenceBytes = Get-DirectoryBytes $licences
Write-Ok ("portable-x64 total: {0}" -f (Format-MiB $portableBytes))

$zipPath = Join-Path $Staging 'ComicCollageStudioNative-x64.zip'
Write-Step 'Creating zip'
Compress-Archive -Path (Join-Path $portable '*') -DestinationPath $zipPath -CompressionLevel Optimal
$zipBytes = (Get-Item -LiteralPath $zipPath).Length
Write-Ok ("zip: {0}" -f (Format-MiB $zipBytes))

# ---------------------------------------------------------------------------
# 5. Source archive: reproducible inputs only, no build output and no dependencies.
# ---------------------------------------------------------------------------
Write-Step 'Archiving sources'
$sourceDir = Join-Path $Staging 'source'
New-Item -ItemType Directory -Force -Path $sourceDir | Out-Null
$sourceZip = Join-Path $sourceDir 'ComicCollageStudioNative-source.zip'

$sourceItems = @(
    'native', 'cmake', 'tests', 'schemas', 'docs', 'tools', 'packaging',
    'CMakeLists.txt', 'CMakePresets.json',
    'third_party/manifest.json',
    'frontend/src', 'frontend/index.html', 'frontend/package.json',
    'frontend/package-lock.json', 'frontend/tsconfig.json',
    'frontend/vite.config.ts', 'frontend/vitest.config.ts'
)
$staged = Join-Path $Staging '.srccopy'
New-Item -ItemType Directory -Force -Path $staged | Out-Null

# A top-level README, because the archive extracts FLAT: someone who just unzipped it sees
# CMakeLists.txt and a dozen folders with no statement of what this is or how to build it.
# Without it the "source and build instructions" deliverable is technically present but
# practically unusable.
$sourceReadme = @'
ComicCollageStudioNative - source archive
=========================================

Native Windows rewrite of Comic Collage Studio 1.0.0.
C++20 + Win32 + WebView2 + Svelte/TypeScript/Vite.

This archive is FLAT: the build files are at the top level, not inside a subfolder.


Prerequisites
-------------

  * Windows 10 1809+ or Windows 11, x64
  * Visual Studio 2022/2026 Build Tools with the C++ desktop workload
  * CMake 3.25+ and Ninja
  * Node.js 20+ and npm (frontend only)
  * Python 3.10+ (build tooling only)
  * Microsoft Edge WebView2 Evergreen Runtime (required at RUN time)


Build
-----

  powershell -NoProfile -File tools/prepare-deps.ps1     # fetch + verify pinned deps

  npm --prefix frontend ci
  npm --prefix frontend run check
  npm --prefix frontend run test
  npm --prefix frontend run build
  python tools/embed_frontend.py                          # embed into the EXE resources

  . .\tools\env.ps1                                       # loads vcvars64 + VS CMake/Ninja
  cmake --preset windows-x64-release
  cmake --build --preset windows-x64-release
  ctest --preset windows-x64-release --output-on-failure

  powershell -NoProfile -File tools/package.ps1            # build the delivery + reports
  powershell -NoProfile -File tools/verify-package.ps1     # gate it


Order matters: the frontend must be built and embedded BEFORE the native build, because
the EXE embeds the bundle as a resource. Skipping embed_frontend.py produces an EXE with an
empty asset table that shows a native dialog instead of the UI.


Dependencies
------------

third_party/manifest.json pins every dependency by version and SHA-256.
docs/DEPENDENCIES.md is generated from it - do not edit that file by hand.


What is NOT in this archive
---------------------------

The pinned dependency archives and the built binaries. run prepare-deps.ps1 to fetch them;
it verifies each SHA-256 before unpacking.
'@
Set-Content -LiteralPath (Join-Path $staged 'README-BUILD.txt') -Value $sourceReadme -Encoding utf8

foreach ($item in $sourceItems) {
    $from = Join-Path $RepoRoot $item
    if (-not (Test-Path -LiteralPath $from)) { continue }
    $to = Join-Path $staged $item
    $parent = Split-Path -Parent $to
    if ($parent -and -not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Force -Path $parent | Out-Null
    }
    if ((Get-Item -LiteralPath $from).PSIsContainer) {
        Copy-Item -LiteralPath $from -Destination $to -Recurse -Force
    } else {
        Copy-Item -LiteralPath $from -Destination $to -Force
    }
}
Compress-Archive -Path (Join-Path $staged '*') -DestinationPath $sourceZip -CompressionLevel Optimal
Replace-Tree $staged
$sourceBytes = (Get-Item -LiteralPath $sourceZip).Length
Write-Ok ("source archive: {0}" -f (Format-MiB $sourceBytes))

# ---------------------------------------------------------------------------
# 6. Promote staging into the delivery directory.
#
# The promotion is a MOVE, so a failure before this point leaves the previous delivery
# intact rather than producing a half-written one.
# ---------------------------------------------------------------------------
Write-Step "Publishing to $Delivery"
Replace-Tree $Delivery
Move-Item -LiteralPath $Staging -Destination $Delivery
if (Test-Path -LiteralPath $Staging) { Replace-Tree $Staging }

# ---------------------------------------------------------------------------
# 7. Fill in the reports.
#
# The reports are generated AFTER publishing because they must describe the published
# files (hashes, sizes, measured exits), not the staging copy.  Doing it here means one
# command produces a complete delivery that tools/verify-package.ps1 can gate on.
# ---------------------------------------------------------------------------
if (-not $SkipReports) {
    # Regenerate the dependency document from the manifest BEFORE the report copy, so a
    # promised licence or a missing mustShip file fails the package rather than shipping a
    # document that disagrees with reality.
    Write-Step 'Checking the dependency document against the manifest'
    $depDoc = Join-Path $RepoRoot 'tools/write_dependency_doc.py'
    if (-not (Test-Path -LiteralPath $depDoc)) {
        Fail "missing $depDoc - the dependency document would go stale"
    }
    & python -X utf8 $depDoc --check
    if ($LASTEXITCODE -ne 0) {
        Fail 'the dependency check failed: a licence or a mustShip file is missing'
    }
    Write-Ok 'dependency document matches the manifest'

    # A parameter the page sends but the host never reads fails silently: the host uses its
    # default, so the behaviour is not what the page asked for and nothing errors.
    Write-Step 'Checking that every parameter the page sends is read by the host'
    $paramCheck = Join-Path $RepoRoot 'tools/check_param_usage.py'
    if (-not (Test-Path -LiteralPath $paramCheck)) {
        Fail "missing $paramCheck - parameter drift would go unnoticed"
    }
    & python -X utf8 $paramCheck
    if ($LASTEXITCODE -ne 0) {
        Fail 'the parameter-usage check failed: the page sends a parameter the host ignores'
    }
    Write-Ok 'every parameter the page sends is read by the host'

    # 03 §1 requires executable schema and contract samples. Regenerating with --check makes
    # a stale schema impossible to ship: the file must byte-match what the live router
    # produces, and each sample must satisfy the schema it ships with.
    # A shipped document that contradicts the delivered state is worse than a missing
    # one: reviewers trust the reports most. Three separate rounds here shipped stale
    # prose (workspaces listed as placeholders, measurements listed as unexecuted,
    # "no image has been decoded yet"), so the falsifiable claims are now checked.
    Write-Step 'Checking that shipped documents do not contradict the build'
    $docCheck = Join-Path $RepoRoot 'tools/check_docs_truthful.py'
    if (-not (Test-Path -LiteralPath $docCheck)) {
        Fail "missing $docCheck - stale documentation would ship unnoticed"
    }
    & python -X utf8 $docCheck
    if ($LASTEXITCODE -ne 0) {
        Fail 'a shipped document contradicts the delivered state'
    }
    Write-Ok 'shipped documents match the build'

    Write-Step 'Checking the executable resources (manifest, icon, version)'
    $resCheck = Join-Path $RepoRoot 'tools/verify_exe_resources.py'
    if (-not (Test-Path -LiteralPath $resCheck)) {
        Fail "missing $resCheck - missing resources would go unnoticed"
    }
    & python -X utf8 $resCheck --exe (Join-Path $Delivery 'portable-x64/ComicCollageStudioNative.exe')
    if ($LASTEXITCODE -ne 0) {
        Fail 'the executable is missing required resources (manifest, icon or version info)'
    }
    Write-Ok 'manifest, icon and version resource verified'

    Write-Step 'Checking the protocol schema against the live router' 
    $schemaGen = Join-Path $RepoRoot 'tools/generate_schemas.py'
    if (-not (Test-Path -LiteralPath $schemaGen)) {
        Fail "missing $schemaGen - the schema would go stale"
    }
    & python -X utf8 $schemaGen --check
    if ($LASTEXITCODE -ne 0) {
        Fail 'the protocol schema does not match the live router'
    }
    Write-Ok 'protocol schema matches the live router'

    Write-Step 'Generating reports'
    $reporter = Join-Path $RepoRoot 'tools/write_reports.py'
    if (-not (Test-Path -LiteralPath $reporter)) {
        Fail "missing $reporter - the delivery would ship without reports"
    }
    & python -X utf8 $reporter --delivery $Delivery
    if ($LASTEXITCODE -ne 0) {
        Fail "report generation failed with exit code $LASTEXITCODE"
    }
    Write-Ok 'reports written'
}

Write-Host 'PACKAGE_OK' -ForegroundColor Green
Write-Host ("  exe          : {0}" -f (Format-MiB $exeBytes))
Write-Host ("  portable-x64 : {0}" -f (Format-MiB $portableBytes))
Write-Host ("  zip          : {0}" -f (Format-MiB $zipBytes))
Write-Host ("  source       : {0}" -f (Format-MiB $sourceBytes))
Write-Host ("  delivery     : {0}" -f $Delivery)
exit 0
