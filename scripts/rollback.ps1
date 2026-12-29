# Restore the last complete installation. The current INI takes precedence.
[CmdletBinding()]
param([string]$GameBinDir)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'steam_paths.ps1')
. (Join-Path $PSScriptRoot 'deployment.ps1')
$targetDir = Resolve-BsiGameBinDir -Hint $GameBinDir
if (Get-Process -Name 'BioShockInfinite' -ErrorAction SilentlyContinue) {
    throw 'Exit BioShock Infinite before rolling back the mod.'
}

Invoke-BsiDeployment $targetDir {
    param($initial)
    $state = Get-BsiInstalledState $targetDir $initial
    if (!$state.previousVersion) { throw 'No verified previous installation is available.' }
    $changes = [ordered]@{}
    $expected = @{}
    $restored = $state.previousFiles
    foreach ($name in $restored.Keys) { $changes[".BSIDualSense.previous.$name.bin"] = $null }
    if ($initial[$BsiConfigName] -ne '-') {
        $restored[$BsiConfigName] = $initial[$BsiConfigName]
    } elseif ($restored.ContainsKey($BsiConfigName)) {
        $changes[$BsiConfigName] = Join-Path $targetDir ".BSIDualSense.previous.$BsiConfigName.bin"
        $expected[$BsiConfigName] = $restored[$BsiConfigName]
    } else {
        throw 'No current or previous user configuration is available.'
    }
    $state.version = $state.previousVersion
    $state.files = $restored
    $state.previousVersion = ''
    $state.previousFiles = @{}
    $changes[$BsiReceiptName] = New-BsiReceipt $state 'rollback'
    foreach ($name in $BsiBinaries) {
        $from = Join-Path $targetDir ".BSIDualSense.previous.$name.bin"
        if (!(Test-BsiComponent $from $name $state.version)) { throw "Unrecognized rollback component: $name." }
        $changes[$name] = $from
        $expected[$name] = $restored[$name]
    }
    # New files are staged before their sources are retired. Recovery restores
    # both the active version and its snapshot if any step fails.
    Write-BsiDeployment $targetDir $changes $initial $expected
    Write-Host "[rollback] Restored $($state.version) in $targetDir" -ForegroundColor Green
}
