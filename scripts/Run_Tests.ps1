<#
.SYNOPSIS
    Run offline checks by default. Only -Hardware enables DSX output and device probes.
#>
[CmdletBinding()]
param([switch]$Offline, [switch]$TestsOnly, [switch]$Hardware)

$ErrorActionPreference = 'Stop'
if ($Hardware -and ($Offline -or $TestsOnly)) { throw 'Select only one test mode.' }
$projectRoot = Split-Path -Parent $PSScriptRoot
$testExe = Join-Path $projectRoot 'build\bsi_dualsense_tests.exe'
$buildScript = Join-Path $PSScriptRoot 'build.ps1'
if ((Test-Path -LiteralPath $buildScript -PathType Leaf) -and
    !(Test-Path -LiteralPath (Join-Path $projectRoot 'SHA256SUMS.txt'))) {
    # Always rebuild matching sources. A failed build must never fall through to an old binary.
    & $buildScript -TestsOnly
} else {
    # Player package: no compiler required. Check the complete package before running any test.
    & (Join-Path $PSScriptRoot 'verify.ps1')
}
if ($Hardware) {
    if (Get-Process -Name BioShockInfinite -ErrorAction SilentlyContinue) {
        throw 'Close the game before hardware testing.'
    }
    Write-Warning 'Hardware mode sends trigger, lightbar, haptic and reset commands to a single DSX controller.'
    & $testExe --hardware
} else {
    & $testExe --offline
}
exit $LASTEXITCODE
