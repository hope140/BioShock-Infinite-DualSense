# Mock host, actual 32-bit DLL and watchdog, loopback UDP only. Never open the game or real DSX.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$build = Join-Path (Split-Path -Parent $PSScriptRoot) 'build'
if (Get-Process -Name 'BioShockInfinite' -ErrorAction SilentlyContinue) { throw 'Telemetry is in use by the game.' }
$dir = Join-Path $build ('BSI-Test-' + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($dir)
try {
    foreach ($file in 'bsi_dualsense_tests.exe','BSIDualSenseWatchdog.exe','BSIDualSense.dll') {
        Copy-Item -LiteralPath (Join-Path $build $file) -Destination $dir
    }
    $test = Join-Path $dir 'bsi_dualsense_tests.exe'
    $marker = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($test))
    if (!$marker.Contains('--offline-process')) { throw 'Rebuild the current test binary first.' }
    $core = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes((Join-Path $dir 'BSIDualSense.dll')))
    if (!$core.Contains('BSIDS_Shutdown')) { throw 'Rebuild the current DLL first.' }
    & $test --offline-process
    if ($LASTEXITCODE -ne 0) { throw 'Process stability tests failed.' }
} finally {
    $resolved = (Resolve-Path -LiteralPath $dir).ProviderPath
    if ((Split-Path -Parent $resolved) -eq (Resolve-Path -LiteralPath $build).ProviderPath -and
        (Split-Path -Leaf $resolved) -match '^BSI-Test-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
