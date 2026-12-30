<#
.SYNOPSIS
    Compiles and runs the standalone 48 kHz offline haptic waveform benchmark (bsi_haptic_bench.exe).
#>
[CmdletBinding()]
param([string]$ReferenceRoot)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'build'
$objDir = Join-Path $buildDir 'obj\bench'
[void][IO.Directory]::CreateDirectory($objDir)
if ($ReferenceRoot) {
    # Same driver, built twice. Keep all generated files out of the reference tree.
    $source = (Resolve-Path -LiteralPath (Join-Path $ReferenceRoot 'src')).ProviderPath
    if ($source -eq (Join-Path $root 'src')) { throw 'Select a separate trusted reference tree.' }
    $ref = Join-Path $objDir 'reference'
    [void][IO.Directory]::CreateDirectory($ref)
    foreach ($folder in 'common','transport','game') {
        $dst = Join-Path $ref $folder
        [void][IO.Directory]::CreateDirectory($dst)
        Get-ChildItem -LiteralPath (Join-Path $source $folder) -File | ForEach-Object {
            Copy-Item -LiteralPath $_.FullName -Destination $dst -Force
        }
    }
}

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
if ($ReferenceRoot) {
    $cmdRef = Join-Path $objDir 'reference_bench.cmd'
    $refBody = $cmdBody.Replace('/Isrc ', '/DBSI_BENCH_REFERENCE /Ibuild\obj\bench\reference ').
        Replace('src\common\','build\obj\bench\reference\common\').
        Replace('src\transport\','build\obj\bench\reference\transport\').
        Replace('bsi_haptic_bench.exe','reference_bench.exe')
    Set-Content -LiteralPath $cmdRef -Value $refBody -Encoding ASCII
    Write-Host '[A] Reference source, current measurement driver'
    & cmd.exe /d /c $cmdRef
    if ($LASTEXITCODE -ne 0) { throw 'Reference bench build failed.' }
    & (Join-Path $buildDir 'reference_bench.exe')
    if ($LASTEXITCODE -ne 0) { throw 'Reference bench failed.' }
    Write-Host '[B] Current source'
}
& cmd.exe /d /c $cmdFile
if ($LASTEXITCODE -ne 0) { throw "Haptic benchmark build failed ($LASTEXITCODE)." }

& (Join-Path $buildDir 'bsi_haptic_bench.exe')
exit $LASTEXITCODE
