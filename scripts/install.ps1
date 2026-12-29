<#
.SYNOPSIS
    Deploy the four mod files. Use -PreserveConfig when updating an existing installation.
#>
[CmdletBinding()]
param([string]$GameBinDir, [switch]$PreserveConfig, [switch]$NoProxyTakeover)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'steam_paths.ps1')
. (Join-Path $PSScriptRoot 'deployment.ps1')
$projectRoot = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $projectRoot 'build'
$configSrc = Join-Path $projectRoot 'config\bsi_dualsense.ini'
$targetDir = Resolve-BsiGameBinDir -Hint $GameBinDir
$exePath = Join-Path $targetDir 'BioShockInfinite.exe'
$destIni = Join-Path $targetDir 'bsi_dualsense.ini'
$proxy = Join-Path $targetDir 'xinput1_3.dll'

if (Get-Process -Name 'BioShockInfinite' -ErrorAction SilentlyContinue) {
    throw 'Exit BioShock Infinite before installing or updating the mod.'
}
Invoke-BsiDeployment $targetDir {
    param($initial)
    $state = Get-BsiInstalledState $targetDir $initial
    if ($NoProxyTakeover -and $state.foreignProxy) {
        throw 'Another XInput proxy is present. Automatic deployment stopped.'
    }
    if ($state.foreignProxy -and $initial['xinput1_3.dll.bak'] -ne '-') {
        throw 'Another XInput proxy and its backup both exist. Resolve the conflict before installation.'
    }
    $package = Get-BsiPackage $projectRoot
    $writeConfig = -not ($PreserveConfig -and $initial[$BsiConfigName] -ne '-')
    $changed = $BsiBinaries | Where-Object { $initial[$_] -ne $package.files[$_] }

    # Only the installer writes these local backups. They are never part of the source tree.
    $stamp = Get-Date -Format 'yyyyMMdd_HHmmss_fff'
    $backupDir = Join-Path $projectRoot "backups\pre_install_$stamp"
    [void][IO.Directory]::CreateDirectory($backupDir)
    $docsConfig = Get-BsiUserConfigDirectory
    if ($docsConfig -and (Test-Path -LiteralPath $docsConfig -PathType Container)) {
        Copy-Item -LiteralPath $docsConfig -Destination (Join-Path $backupDir 'XGame_Config') -Recurse
    }
    foreach ($steam in Get-BsiSteamRoots) {
        $userdata = Join-Path $steam 'userdata'
        if (-not (Test-Path -LiteralPath $userdata -PathType Container)) { continue }
        foreach ($account in Get-ChildItem -LiteralPath $userdata -Directory) {
            $remote = Join-Path $account.FullName '8870\remote'
            if (Test-Path -LiteralPath $remote -PathType Container) {
                $dest = Join-Path $backupDir ("SteamUser_" + $account.Name + "_8870_remote")
                if (-not (Test-Path -LiteralPath $dest)) {
                    Copy-Item -LiteralPath $remote -Destination $dest -Recurse
                }
            }
        }
    }
    if (Test-Path -LiteralPath $destIni -PathType Leaf) {
        Copy-Item -LiteralPath $destIni -Destination $backupDir
    }
    $exeHash = (Get-FileHash -LiteralPath $exePath -Algorithm SHA256).Hash
    @(
        "InstalledAt: $(Get-Date -Format o)"
        "TargetDir: $targetDir"
        "BioShockInfinite.exe SHA256: $exeHash"
        "BioShockInfinite.exe Bytes: $((Get-Item -LiteralPath $exePath).Length)"
    ) | Set-Content -LiteralPath (Join-Path $backupDir 'install_manifest.txt') -Encoding UTF8
    Write-Host "[backup] $backupDir"

    $changes = [ordered]@{}
    $expected = @{}
    if ($state.foreignProxy) {
        $state.backup = $initial['xinput1_3.dll']
        $changes['xinput1_3.dll.bak'] = $proxy
    }

    # Keep one previous coherent installation next to the game. Reinstalling
    # identical binaries or repairing a missing component must not replace it.
    if ($state.complete -and $changed) {
        $state.previousVersion = $state.version
        $state.previousFiles = $state.files
        foreach ($name in $BsiPayload) {
            $slot = ".BSIDualSense.previous.$name.bin"
            if ($state.files.ContainsKey($name)) {
                $changes[$slot] = Join-Path $targetDir $name
                $expected[$slot] = $state.files[$name]
            } else {
                $changes[$slot] = $null
            }
        }
    }
    $state.version = $package.version
    $state.files = $package.files
    if ($writeConfig) {
        $changes[$BsiConfigName] = $configSrc
        $expected[$BsiConfigName] = $package.files[$BsiConfigName]
    } else {
        $state.files[$BsiConfigName] = $initial[$BsiConfigName]
    }

    $operation = if (!$state.installed) { 'install' } elseif ($state.complete -and $changed) { 'update' } else { 'repair' }
    $changes[$BsiReceiptName] = New-BsiReceipt $state $operation
    # Activate the proxy last. Never claim a pre-existing orphan .bak.
    foreach ($file in $BsiBinaries) {
        $changes[$file] = Join-Path $buildDir $file
        $expected[$file] = $package.files[$file]
    }
    Write-BsiDeployment $targetDir $changes $initial $expected
    Write-Host "[install] $operation $($state.version) in $targetDir" -ForegroundColor Green
    if ($state.previousVersion) { Write-Host "[install] Rollback available: $($state.previousVersion)" }
}
