<#
.SYNOPSIS
    Local endurance checks. A real ControllerIo thread drives only injected
    memory mocks. The other phase advances a deterministic 8ms simulation clock.
#>
[CmdletBinding()]
param(
    [ValidateRange(0,86400)][int]$Seconds = 300,
    [ValidateRange(0,72)][int]$Hours = 8
)
$ErrorActionPreference = 'Stop'
if (!$Seconds -and !$Hours) { throw 'Select a non-zero duration.' }
$root = Split-Path -Parent $PSScriptRoot
$work = Join-Path $root 'build\soak'
$lane = if ($Seconds) { 'wall' } else { 'simulation' }
$dir = Join-Path $work $lane
[void][IO.Directory]::CreateDirectory($dir)

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere)) { throw 'Install MSVC and the Visual Studio Installer first.' }
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'No MSVC x86 toolchain found.' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars32.bat'
if (!(Test-Path -LiteralPath $vcvars -PathType Leaf)) { throw 'Missing vcvars32.bat.' }

# Match the normal build's local SDK fallback, selecting a matching x86 package.
$extraInclude = ''
$extraLib = ''
if (!(Test-Path -LiteralPath (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\Include'))) {
    $packages = Join-Path $env:USERPROFILE '.nuget\packages'
    $cpp = Join-Path $packages 'microsoft.windows.sdk.cpp'
    foreach ($pkg in Get-ChildItem -LiteralPath $cpp -Directory | Sort-Object Name -Descending) {
        $libs = Join-Path $packages ('microsoft.windows.sdk.cpp.x86\' + $pkg.Name + '\c')
        if (!(Test-Path -LiteralPath (Join-Path $libs 'um\x86\kernel32.lib'))) { continue }
        $inc = Get-ChildItem -LiteralPath (Join-Path $pkg.FullName 'c\Include') -Directory |
            Sort-Object Name -Descending | Select-Object -First 1 -ExpandProperty FullName
        if (!$inc) { continue }
        $extraInclude = "$inc\ucrt;$inc\um;$inc\shared;$inc\winrt"
        $extraLib = "$libs\ucrt\x86;$libs\um\x86"
        break
    }
}

# Keep every absolute path in a Unicode environment variable. cmd sees ASCII
# source, and runs in a dedicated folder so none of the normal objects are reused.
$buildCommand = @'
@echo off
setlocal DisableDelayedExpansion
call "%BSI_SOAK_VCVARS%" >nul
if errorlevel 1 exit /b 1
cd /d "%~dp0" || exit /b 1
if defined BSI_SOAK_INC set "INCLUDE=%INCLUDE%;%BSI_SOAK_INC%"
if defined BSI_SOAK_LIB set "LIB=%LIB%;%BSI_SOAK_LIB%"
cl /nologo /MT /O2 /W4 /EHsc /std:c++20 /utf-8 /DWIN32 /DNOMINMAX /DNDEBUG /I"%BSI_SOAK_SRC%" ^
  /Fe:soak.exe "%BSI_SOAK_SRC%\tests\soak.cpp" ^
  "%BSI_SOAK_SRC%\common\config.cpp" ^
  "%BSI_SOAK_SRC%\common\logger.cpp" ^
  "%BSI_SOAK_SRC%\common\feedback_engine.cpp" ^
  "%BSI_SOAK_SRC%\common\weapon_catalog.cpp" ^
  "%BSI_SOAK_SRC%\transport\device_identity.cpp" ^
  "%BSI_SOAK_SRC%\transport\dsx_protocol.cpp" ^
  "%BSI_SOAK_SRC%\transport\dualsense_hid_backend.cpp" ^
  "%BSI_SOAK_SRC%\transport\dualsense_audio_haptics.cpp" ^
  "%BSI_SOAK_SRC%\transport\dsx_udp_backend.cpp" ^
  "%BSI_SOAK_SRC%\transport\dsx_pipe_backend.cpp" ^
  "%BSI_SOAK_SRC%\transport\transport_manager.cpp" ^
  "%BSI_SOAK_SRC%\transport\controller_io.cpp" ^
  /link /OPT:REF /OPT:ICF psapi.lib ws2_32.lib wintrust.lib crypt32.lib shell32.lib hid.lib setupapi.lib cfgmgr32.lib advapi32.lib user32.lib ole32.lib
exit /b %errorlevel%
'@

$lock = [IO.FileStream]::new((Join-Path $dir '.lock'), [IO.FileMode]::CreateNew,
    [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 1, [IO.FileOptions]::DeleteOnClose)
$variables = @('BSI_SOAK_SRC','BSI_SOAK_VCVARS','BSI_SOAK_INC','BSI_SOAK_LIB')
$saved = @{}
foreach ($key in $variables) { $saved[$key] = [Environment]::GetEnvironmentVariable($key) }
try {
    $env:BSI_SOAK_SRC = Join-Path $root 'src'
    $env:BSI_SOAK_VCVARS = $vcvars
    $env:BSI_SOAK_INC = $extraInclude
    $env:BSI_SOAK_LIB = $extraLib
    Set-Content -LiteralPath (Join-Path $dir 'compile.cmd') -Value $buildCommand -Encoding ASCII
    Push-Location -LiteralPath $dir
    try {
        & cmd.exe /d /v:off /c compile.cmd
        if ($LASTEXITCODE -ne 0) { throw 'MSVC soak build failed.' }
        $log = Join-Path $dir ('soak-' + (Get-Date -Format yyyyMMdd-HHmmss) + '.log')
        Write-Host "[soak] $log"
        & (Join-Path $dir 'soak.exe') $Seconds $Hours | Tee-Object -FilePath $log
        if ($LASTEXITCODE -ne 0) { throw 'Soak failed.' }
    } finally {
        Pop-Location
    }
} finally {
    foreach ($key in $variables) { [Environment]::SetEnvironmentVariable($key, $saved[$key]) }
    $lock.Dispose()
}
