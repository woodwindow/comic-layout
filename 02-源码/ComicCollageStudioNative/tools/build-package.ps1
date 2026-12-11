#Requires -Version 5.1
<#
.SYNOPSIS
  Packages the delivery. Thin wrapper over tools/package.ps1 so the documented entry
  point in the build contract exists at the path the development docs specify.

.DESCRIPTION
  The real work lives in tools/package.ps1; this file exists because 04-开发阶段与构建发布.md
  names `powershell -NoProfile -File tools/package.ps1` as the packaging entry point, and
  that is exactly this script.  Kept as a separate name so the contract path and the
  implementation path can evolve independently.

  ASCII-only for the reason given in package.ps1.
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'RelWithDebInfo', 'Debug')]
    [string]$Configuration = 'Release',
    [switch]$SkipBuild,
    [switch]$SkipReports
)

$scriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
$target = Join-Path $scriptDir 'package.ps1'
if (-not (Test-Path -LiteralPath $target)) {
    Write-Host "ERROR: $target not found" -ForegroundColor Red
    exit 1
}

& $target -Configuration $Configuration -SkipBuild:$SkipBuild -SkipReports:$SkipReports
exit $LASTEXITCODE
