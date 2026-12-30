<#
.SYNOPSIS
    Compiles and runs the standalone 48 kHz offline haptic waveform benchmark (bsi_haptic_bench.exe).
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'build'
$objDir = Join-Path $buildDir 'obj\bench'
[void][IO.Directory]::CreateDirectory($objDir)

$vcvars = $null
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path -LiteralPath $vswhere) {
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
    if ($vs) {
        $cand = Join-Path $vs 'VC\Auxiliary\Build\vcvars32.bat'
        if (Test-Path -LiteralPath $cand) { $vcvars = $cand }
    }
}
if (-not $vcvars) {
    $cand = 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat'
    if (Test-Path -LiteralPath $cand) { $vcvars = $cand }
}
if (-not $vcvars) { throw 'Could not locate MSVC vcvars32.bat.' }

$extraInclude = ''
$extraLib = ''
$winKitsInc = 'C:\Program Files (x86)\Windows Kits\10\Include'
if (-not (Test-Path -LiteralPath $winKitsInc)) {
    $nugetRoot = Join-Path $env:USERPROFILE '.nuget\packages'
    $cppPkgRoot = Join-Path $nugetRoot 'microsoft.windows.sdk.cpp'
    $x86PkgRoot = Join-Path $nugetRoot 'microsoft.windows.sdk.cpp.x86'
    if ((Test-Path -LiteralPath $cppPkgRoot) -and (Test-Path -LiteralPath $x86PkgRoot)) {
        $verDir = Get-ChildItem -Path $cppPkgRoot -Directory | Sort-Object Name -Descending | Select-Object -First 1
        if ($verDir) {
            $incBase = Join-Path $verDir.FullName 'c\Include'
            $sdkVerDir = Get-ChildItem -Path $incBase -Directory | Sort-Object Name -Descending | Select-Object -First 1
            $x86VerDir = Join-Path $x86PkgRoot $verDir.Name
            if ($sdkVerDir -and (Test-Path -LiteralPath $x86VerDir)) {
                $incRoot = $sdkVerDir.FullName
                $extraInclude = "$incRoot\ucrt;$incRoot\um;$incRoot\shared;$incRoot\winrt"
                $extraLib = "$x86VerDir\c\ucrt\x86;$x86VerDir\c\um\x86"
            }
        }
    }
}
$setSdkLines = ''
if ($extraInclude) {
    $setSdkLines = "set `"INCLUDE=%INCLUDE%;$extraInclude`"`r`nset `"LIB=%LIB%;$extraLib`""
}

$cmdFile = Join-Path $objDir 'build_bench.cmd'
$cmdBody = @"
@echo off
setlocal DisableDelayedExpansion
call "$vcvars" >nul
if errorlevel 1 exit /b 1
$setSdkLines
cd /d "%~dp0..\..\.." || exit /b 1
cl /nologo /MT /O2 /W4 /EHsc /std:c++20 /utf-8 /DWIN32 /DNOMINMAX /DNDEBUG ^
  /Isrc /Ibuild\obj ^
  /Fo"build\obj\bench\\" ^
  /Fe"build\bsi_haptic_bench.exe" ^
  src\common\config.cpp ^
  src\common\logger.cpp ^
  src\common\weapon_catalog.cpp ^
  src\common\feedback_engine.cpp ^
  src\transport\device_identity.cpp ^
  src\transport\dualsense_audio_haptics.cpp ^
  src\tests\haptic_bench.cpp ^
  /link /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF hid.lib setupapi.lib cfgmgr32.lib advapi32.lib user32.lib ole32.lib
exit /b %errorlevel%
"@
Set-Content -LiteralPath $cmdFile -Value $cmdBody -Encoding ASCII
& cmd.exe /d /c $cmdFile
if ($LASTEXITCODE -ne 0) { throw "Haptic benchmark build failed ($LASTEXITCODE)." }

& (Join-Path $buildDir 'bsi_haptic_bench.exe')
exit $LASTEXITCODE
