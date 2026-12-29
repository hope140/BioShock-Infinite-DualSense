[CmdletBinding()]
param([string]$GameBinDir, [switch]$NoDsx, [switch]$VerifyOnly)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'steam_paths.ps1')
. (Join-Path $PSScriptRoot 'deployment.ps1')
$target = Resolve-BsiGameBinDir -Hint $GameBinDir

function Get-BsiLaunchState {
    if ((Test-Path -LiteralPath (Join-Path $target '.BSIDualSense.lock')) -or
        (Test-Path -LiteralPath (Join-Path $target '.BSIDualSense.pending'))) {
        throw 'Deployment in progress or interrupted. Complete installation, rollback or removal before launch.'
    }
    $state = Get-BsiInstalledState $target (Get-BsiDeploymentSnapshot $target)
    if ($state.foreignProxy) { throw 'Another XInput proxy is present. Use the installer to review and back it up first.' }
    return $state
}

$state = Get-BsiLaunchState
if (!$VerifyOnly -and (!$state.complete -or !$state.files.ContainsKey($BsiConfigName))) {
    & (Join-Path $PSScriptRoot 'install.ps1') -GameBinDir $target -PreserveConfig -NoProxyTakeover
    $state = Get-BsiLaunchState
}
if (!$state.complete -or !$state.files.ContainsKey($BsiConfigName)) { throw 'The installation is incomplete.' }
if ($VerifyOnly) {
    Write-Host "[verify] Verified $($state.version) in $target"
    return
}
if (-not $NoDsx -and -not (Get-Process -Name DSX -ErrorAction SilentlyContinue)) {
    $dsx = Find-BsiDsxExecutable
    if ($dsx) {
        # Avoid wildcard expansion of brackets in a Steam library path.
        $start = [Diagnostics.ProcessStartInfo]::new($dsx)
        $start.WorkingDirectory = [IO.Path]::GetDirectoryName($dsx)
        $start.UseShellExecute = $false
        $start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
        [Diagnostics.Process]::Start($start).Dispose()
        Start-Sleep -Seconds 2
    }
}
# DSX startup can take seconds. Do not launch through a concurrent update.
$state = Get-BsiLaunchState
if (!$state.complete -or !$state.files.ContainsKey($BsiConfigName)) { throw 'The installation changed during startup.' }
Start-Process -FilePath 'steam://rungameid/8870'
