<#
.SYNOPSIS
    Remove BSI DualSense files and restore a previous XInput proxy when present.
#>
[CmdletBinding()]
param([string]$GameBinDir)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'steam_paths.ps1')
. (Join-Path $PSScriptRoot 'deployment.ps1')
$targetDir = Resolve-BsiGameBinDir -Hint $GameBinDir
if (Get-Process -Name 'BioShockInfinite' -ErrorAction SilentlyContinue) {
    throw 'Exit BioShock Infinite before uninstalling the mod.'
}

Invoke-BsiDeployment $targetDir {
    param($initial)
    $proxy = Join-Path $targetDir 'xinput1_3.dll'
    $state = Get-BsiInstalledState $targetDir $initial
    if (!$state.installed) {
        Write-Host '[uninstall] No verified BSI DualSense installation found.'
        return
    }
    $hash = $state.backup
    $changes = [ordered]@{}
    if ($hash -ne '-') {
        $changes['xinput1_3.dll'] = "$proxy.bak"
        $changes['xinput1_3.dll.bak'] = $null
    } else {
        $changes['xinput1_3.dll'] = $null
        if (Test-Path -LiteralPath "$proxy.bak") {
            Write-Warning 'Unverified previous proxy left untouched as xinput1_3.dll.bak.'
        }
    }
    # No device I/O on uninstall. Only the owning game session can identify its reset target.
    foreach ($file in 'BSIDualSense.dll','BSIDualSenseWatchdog.exe','bsi_dualsense.ini',$BsiReceiptName) {
        $changes[$file] = $null
    }
    foreach ($name in $state.previousFiles.Keys) { $changes[".BSIDualSense.previous.$name.bin"] = $null }
    Write-BsiDeployment $targetDir $changes $initial
    Write-Host '[uninstall] Done.' -ForegroundColor Green
}
