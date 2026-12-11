#Requires -Version 5.1
<#
.SYNOPSIS
  Verifies a packaged delivery. Thin wrapper over tools/verify_package.py so the
  documented entry point `tools/verify-package.ps1` exists.

.DESCRIPTION
  The checks live in tools/verify_package.py because PE parsing and hash comparison are
  clearer in Python.  This wrapper forwards the arguments and returns the same exit code,
  so a caller can gate a release on it.

  ASCII-only for the reason given in package.ps1.

.PARAMETER Delivery
  Delivery directory to verify.  Defaults to the sibling 03-交付 path.

.PARAMETER SkipLaunch
  Skip the launch smoke test (useful on a headless build agent).
#>
[CmdletBinding()]
param(
    [string]$Delivery,
    [switch]$SkipLaunch
)

$ErrorActionPreference = 'Stop'

$scriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
$verifier = Join-Path $scriptDir 'verify_package.py'
if (-not (Test-Path -LiteralPath $verifier)) {
    Write-Host "ERROR: $verifier not found" -ForegroundColor Red
    exit 1
}

$arguments = @('-X', 'utf8', $verifier)
if ($Delivery) { $arguments += @('--delivery', $Delivery) }
if ($SkipLaunch) { $arguments += '--skip-launch' }

& python @arguments
exit $LASTEXITCODE
