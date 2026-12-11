#Requires -Version 5.1
<#
.SYNOPSIS
  Loads the MSVC x64 toolchain plus the CMake/Ninja shipped with Visual Studio.

.DESCRIPTION
  Dot-source this from the repository root before any build command:

      . .\tools\env.ps1
      cmake --preset windows-x64-release

  The machine has no machine-wide CMake or Ninja on PATH and `cl` is only
  reachable after vcvars64.  This script locates a Visual Studio installation
  through vswhere, imports vcvars64.bat into the current PowerShell session and
  prepends the VS-bundled CMake/Ninja directories to PATH.

  Setting -Quiet suppresses the environment banner.
#>
[CmdletBinding()]
param(
    [switch]$Quiet,
    [switch]$PassThru
)

$ErrorActionPreference = 'Stop'

function Find-VsWhere {
    $candidates = @(
        (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'),
        (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\Installer\vswhere.exe')
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate)) { return $candidate }
    }
    throw 'vswhere.exe not found. Install Visual Studio Build Tools or the VS IDE.'
}

$vswhere = Find-VsWhere
# Prefer an installation that actually ships the C++ toolset, newest first.
$json = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json
if (-not $json) {
    $json = & $vswhere -latest -products '*' -format json
}
$instances = @($json | ConvertFrom-Json)
if ($instances.Count -eq 0) { throw 'No Visual Studio installation with a C++ toolset was found.' }
$vs = $instances[0]

$vcvars = Join-Path $vs.installationPath 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path -LiteralPath $vcvars)) { throw "vcvars64.bat not found under $($vs.installationPath)" }

# Import the MSVC environment by running cmd.exe and echoing the resulting set.
# A temporary batch file avoids cmd /c quoting problems with paths containing spaces.
$tempBatch = [System.IO.Path]::Combine(
    [System.IO.Path]::GetTempPath(),
    ('ccs-env-' + [guid]::NewGuid().ToString('N') + '.bat'))
try {
    $batchText = "@echo off`r`ncall `"$vcvars`" >nul 2>&1`r`nif errorlevel 1 exit /b 1`r`nset`r`n"
    [System.IO.File]::WriteAllText($tempBatch, $batchText, [System.Text.Encoding]::Default)
    $capture = & cmd.exe /d /c call $tempBatch
    if ($LASTEXITCODE -ne 0) { throw "vcvars64.bat failed with exit code $LASTEXITCODE" }
} finally {
    Remove-Item -LiteralPath $tempBatch -Force -ErrorAction SilentlyContinue
}
foreach ($line in $capture) {
    $idx = $line.IndexOf('=')
    if ($idx -lt 1) { continue }
    $name = $line.Substring(0, $idx)
    $value = $line.Substring($idx + 1)
    Set-Item -Path "Env:$name" -Value $value
}

# Prepend the CMake and Ninja bundled with Visual Studio.
$toolRoots = @(
    (Join-Path $vs.installationPath 'Common7\IDE\CommonExtensions\Microsoft\CMake'),
    (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake')
) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }

foreach ($toolRoot in $toolRoots) {
    foreach ($sub in 'CMake\bin', 'Ninja') {
        $dir = Join-Path $toolRoot $sub
        if (Test-Path -LiteralPath $dir) {
            if (-not ($env:PATH -split ';' | Where-Object { $_ -ieq $dir })) {
                $env:PATH = "$dir;$env:PATH"
            }
        }
    }
}

$cmake = Get-Command cmake -ErrorAction SilentlyContinue
$ninja = Get-Command ninja -ErrorAction SilentlyContinue
$cl = Get-Command cl -ErrorAction SilentlyContinue

if (-not $Quiet) {
    Write-Host "Visual Studio : $($vs.displayName) $($vs.installationVersion)"
    Write-Host "Install path  : $($vs.installationPath)"
    Write-Host "CMake         : $(if ($cmake) { "$( & cmake --version | Select-Object -First 1 ) @ $($cmake.Source)" } else { 'MISSING' })"
    Write-Host "Ninja         : $(if ($ninja) { "$( & ninja --version ) @ $($ninja.Source)" } else { 'MISSING' })"
    Write-Host "cl.exe        : $(if ($cl) { $cl.Source } else { 'MISSING' })"
}

if (-not $cmake) { throw 'cmake is still unavailable after loading the Visual Studio environment.' }

if ($PassThru) {
    [pscustomobject]@{
        VisualStudio = $vs.displayName
        Version      = $vs.installationVersion
        InstallPath  = $vs.installationPath
        CMake        = $cmake.Source
        Ninja        = if ($ninja) { $ninja.Source } else { $null }
        Cl           = if ($cl) { $cl.Source } else { $null }
    }
}
