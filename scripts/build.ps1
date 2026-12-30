<#
.SYNOPSIS
    Builds all 32-bit (x86) binaries for the BioShock Infinite: Legacy Edition DualSense Mod.
.DESCRIPTION
    Compiles MinHook (x86), xinput1_3.dll (proxy), BSIDualSense.dll (mod engine),
    BSIDualSenseWatchdog.exe, bsi_dualsense_tests.exe and BSIDualSenseControl.exe.
#>
[CmdletBinding()]
param(
    [switch]$Clean,
    [switch]$TestsOnly
)

$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$BuildDir    = Join-Path $ProjectRoot 'build'
$ObjDir      = Join-Path $BuildDir 'obj'

if ($Clean -and $TestsOnly) { throw 'Use -Clean only with a full build.' }
if ($Clean -and (Test-Path -LiteralPath $BuildDir)) {
    $actual = Get-Item -LiteralPath $BuildDir -Force
    if ($actual.FullName -ne [IO.Path]::GetFullPath($BuildDir) -or
        $actual.Parent.FullName -ne $ProjectRoot -or ($actual.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Refusing to clean a redirected build directory.'
    }
    Remove-Item -Recurse -Force -LiteralPath $actual.FullName
}
New-Item -ItemType Directory -Force -Path $BuildDir, $ObjDir, (Join-Path $ObjDir 'wd'), (Join-Path $ObjDir 'tst'), (Join-Path $ObjDir 'imgui'), (Join-Path $ObjDir 'gui') | Out-Null

# Locate vcvars32.bat (x86 target required for 32-bit BioShockInfinite.exe)
$vcvars = $null
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
    if ($vsPath) {
        $cand = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars32.bat'
        if (Test-Path $cand) { $vcvars = $cand }
    }
}
if (-not $vcvars) {
    $fallbacks = @(
        'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars32.bat',
        'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars32.bat',
        'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat'
    )
    foreach ($f in $fallbacks) {
        if (Test-Path $f) { $vcvars = $f; break }
    }
}
if (-not $vcvars) {
    throw "Could not locate MSVC vcvars32.bat. Install Visual Studio C++ x86/x64 build tools."
}

Write-Host "[build] Using MSVC x86 environment: $vcvars" -ForegroundColor Cyan

# Auto-detect official Microsoft Windows SDK C++ NuGet fallback when Windows Kits 10 is not globally installed
$extraInclude = ''
$extraLib = ''
$rcExe = ''
$winKitsInc = 'C:\Program Files (x86)\Windows Kits\10\Include'
if (-not (Test-Path $winKitsInc)) {
    $nugetRoot = Join-Path $env:USERPROFILE '.nuget\packages'
    $cppPkgRoot = Join-Path $nugetRoot 'microsoft.windows.sdk.cpp'
    $x86PkgRoot = Join-Path $nugetRoot 'microsoft.windows.sdk.cpp.x86'
    if ((Test-Path $cppPkgRoot) -and (Test-Path $x86PkgRoot)) {
        $verDir = Get-ChildItem -Path $cppPkgRoot -Directory | Sort-Object Name -Descending | Select-Object -First 1
        if ($verDir) {
            $incBase = Join-Path $verDir.FullName 'c\Include'
            $sdkVerDir = Get-ChildItem -Path $incBase -Directory | Sort-Object Name -Descending | Select-Object -First 1
            $x86VerDir = Join-Path $x86PkgRoot $verDir.Name
            if ($sdkVerDir -and (Test-Path $x86VerDir)) {
                $incRoot = $sdkVerDir.FullName
                $extraInclude = "$incRoot\ucrt;$incRoot\um;$incRoot\shared;$incRoot\winrt"
                $extraLib = "$x86VerDir\c\ucrt\x86;$x86VerDir\c\um\x86"
                $candRc = Join-Path $verDir.FullName ("c\bin\" + $sdkVerDir.Name + "\x86\rc.exe")
                if (Test-Path $candRc) { $rcExe = $candRc }
                Write-Host "[build] Using NuGet Windows SDK C++: $($verDir.Name)" -ForegroundColor Cyan
            }
        }
    }
}
if (-not $rcExe) {
    $rcCmd = Get-Command rc.exe -ErrorAction SilentlyContinue
    if ($rcCmd) { $rcExe = $rcCmd.Source }
    else {
        $kitRc = Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\bin' -Recurse -Filter 'rc.exe' -ErrorAction SilentlyContinue |
                 Where-Object { $_.FullName -match '\\x86\\' } | Sort-Object FullName -Descending | Select-Object -First 1
        if ($kitRc) { $rcExe = $kitRc.FullName }
    }
}
# A single source of version information for the PE resources, diagnostics and package.
$version = [IO.File]::ReadAllText((Join-Path $ProjectRoot 'VERSION')).Trim()
if ($version -notmatch '^\d{1,4}\.\d{1,4}\.\d{1,4}$') { throw 'Invalid VERSION' }
$defines = @(
    '#define BSI_VERSION "' + $version + '"'
    '#define BSI_FILE_VERSION "' + $version + '.0"'
    '#define BSI_VERSION_NUMBERS ' + $version.Replace('.', ',') + ',0'
)
Set-Content -LiteralPath (Join-Path $ObjDir 'bsi_version.h') -Encoding ASCII -Value $defines
if (-not $rcExe) { $rcExe = 'rc.exe' } # vcvars32 may provide the SDK on PATH
$rc = '"{0}" /nologo /I "build\obj"' -f $rcExe

$cmdName = if ($TestsOnly) { 'run_tests_build.cmd' } else { 'run_build.cmd' }
$cmdFile = Join-Path $ObjDir $cmdName
$setSdkLines = ''
if ($extraInclude) {
    $setSdkLines = "set `"INCLUDE=%INCLUDE%;$extraInclude`"`r`nset `"LIB=%LIB%;$extraLib`""
}
$cmdBody = @"
@echo off
setlocal DisableDelayedExpansion
call "$vcvars" >nul
if errorlevel 1 exit /b 1
$setSdkLines

cd /d "%~dp0..\.." || exit /b 1

$rc /d BSI_DLL /fo "build\obj\library.res" src\common\component.rc
if errorlevel 1 exit /b 1
$rc /fo "build\obj\program.res" src\common\component.rc
if errorlevel 1 exit /b 1

echo [1/7] Compiling MinHook (x86 static lib)...
cl /nologo /c /MT /O2 /W3 /DWIN32 /DNDEBUG ^
  /Ithird_party\minhook\include /Ithird_party\minhook\src ^
  /Fo"$ObjDir\\" ^
  third_party\minhook\src\buffer.c ^
  third_party\minhook\src\hook.c ^
  third_party\minhook\src\trampoline.c ^
  third_party\minhook\src\hde\hde32.c
if errorlevel 1 exit /b 1

lib /nologo /OUT:"$BuildDir\minhook.lib" ^
  "$ObjDir\buffer.obj" "$ObjDir\hook.obj" "$ObjDir\trampoline.obj" "$ObjDir\hde32.obj"
if errorlevel 1 exit /b 1

if "%~1"=="tests" goto tests
echo [2/7] Compiling xinput1_3.dll (x86 ordinal proxy)...
cl /nologo /LD /MT /O2 /W4 /EHsc /std:c++20 /utf-8 /DWIN32 /DNDEBUG ^
  /Fo"$ObjDir\xinput_proxy.obj" ^
  /Fe"$BuildDir\xinput1_3.dll" ^
  src\proxy\xinput_proxy.cpp ^
  /link "build\obj\library.res" /DEF:src\proxy\xinput_proxy.def /OPT:REF /OPT:ICF kernel32.lib
if errorlevel 1 exit /b 1

echo [3/7] Compiling BSIDualSense.dll (x86 core mod)...
cl /nologo /LD /MT /O2 /W4 /EHsc /std:c++20 /utf-8 /DWIN32 /DNOMINMAX /DNDEBUG ^
  /Isrc /Ibuild\obj /Ithird_party\minhook\include /Ithird_party\minhook\src ^
  /Fo"$ObjDir\\" ^
  /Fe"$BuildDir\BSIDualSense.dll" ^
  src\common\config.cpp ^
  src\common\logger.cpp ^
  src\common\telemetry.cpp ^
  src\common\weapon_catalog.cpp ^
  src\common\feedback_engine.cpp ^
  src\transport\dsx_protocol.cpp ^
  src\transport\dsx_udp_backend.cpp ^
  src\transport\dsx_pipe_backend.cpp ^
  src\transport\device_identity.cpp ^
  src\transport\dualsense_hid_backend.cpp ^
  src\transport\dualsense_input_bridge.cpp ^
  src\transport\dualsense_audio_haptics.cpp ^
  src\transport\game_audio_capture.cpp ^
  src\transport\transport_manager.cpp ^
  src\transport\controller_io.cpp ^
  src\game\module_id.cpp ^
  src\game\patterns.cpp ^
  src\game\ue3_reflect.cpp ^
  src\game\game_hooks.cpp ^
  src\game\watchdog_session.cpp ^
  src\game\dllmain.cpp ^
  /link "build\obj\library.res" /OPT:REF /OPT:ICF "$BuildDir\minhook.lib" ws2_32.lib hid.lib setupapi.lib cfgmgr32.lib wintrust.lib crypt32.lib advapi32.lib user32.lib shell32.lib ole32.lib
if errorlevel 1 exit /b 1

:tests
echo [4/7] Compiling BSIDualSenseWatchdog.exe (x86 silent crash-reset watchdog)...
cl /nologo /MT /O2 /W4 /EHsc /std:c++20 /utf-8 /DWIN32 /DNOMINMAX /DNDEBUG ^
  /Isrc /Ibuild\obj ^
  /Fo"$ObjDir\wd\\" ^
  /Fe"$BuildDir\BSIDualSenseWatchdog.exe" ^
  src\common\logger.cpp ^
  src\transport\dsx_protocol.cpp ^
  src\transport\dsx_udp_backend.cpp ^
  src\transport\dsx_pipe_backend.cpp ^
  src\transport\device_identity.cpp ^
  src\transport\dualsense_hid_backend.cpp ^
  src\watchdog\watchdog_main.cpp ^
  /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF "build\obj\program.res" ws2_32.lib hid.lib setupapi.lib cfgmgr32.lib wintrust.lib crypt32.lib advapi32.lib user32.lib shell32.lib
if errorlevel 1 exit /b 1

echo [5/7] Compiling bsi_dualsense_tests.exe (x86 automated test suite)...
cl /nologo /MT /O2 /W4 /EHsc /std:c++20 /utf-8 /DWIN32 /DNOMINMAX /DNDEBUG ^
  /Isrc /Ibuild\obj /Ithird_party\minhook\src ^
  /DBSI_NAME_FIXTURE /Fo"$ObjDir\tst\\" ^
  /Fe"$BuildDir\bsi_dualsense_tests.exe" ^
  src\common\config.cpp ^
  src\common\logger.cpp ^
  src\common\telemetry.cpp ^
  src\common\weapon_catalog.cpp ^
  src\common\feedback_engine.cpp ^
  src\transport\dsx_protocol.cpp ^
  src\transport\dsx_udp_backend.cpp ^
  src\transport\dsx_pipe_backend.cpp ^
  src\transport\device_identity.cpp ^
  src\transport\dualsense_hid_backend.cpp ^
  src\transport\dualsense_input_bridge.cpp ^
  src\transport\dualsense_audio_haptics.cpp ^
  src\transport\game_audio_capture.cpp ^
  src\transport\transport_manager.cpp ^
  src\transport\controller_io.cpp ^
  src\game\watchdog_session.cpp ^
  src\game\patterns.cpp ^
  src\game\ue3_reflect.cpp ^
  src\game\module_id.cpp ^
  src\gui\config_guard.cpp ^
  src\gui\live_controller_session.cpp ^
  src\tests\test_suite.cpp ^
  /link /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF "build\obj\program.res" "$BuildDir\minhook.lib" ws2_32.lib hid.lib setupapi.lib cfgmgr32.lib wintrust.lib crypt32.lib advapi32.lib user32.lib shell32.lib ole32.lib
if errorlevel 1 exit /b 1

if "%~1"=="tests" exit /b 0

echo [6/7] Compiling Dear ImGui (x86 static lib)...
cl /nologo /c /MT /O2 /W3 /EHsc /utf-8 /DWIN32 /DNOMINMAX /DNDEBUG ^
  /Ithird_party\imgui /Ithird_party\imgui\backends ^
  /Fo"$ObjDir\imgui\\" ^
  third_party\imgui\imgui.cpp ^
  third_party\imgui\imgui_draw.cpp ^
  third_party\imgui\imgui_tables.cpp ^
  third_party\imgui\imgui_widgets.cpp ^
  third_party\imgui\backends\imgui_impl_win32.cpp ^
  third_party\imgui\backends\imgui_impl_dx11.cpp
if errorlevel 1 exit /b 1

lib /nologo /OUT:"$BuildDir\imgui.lib" ^
  "$ObjDir\imgui\imgui.obj" ^
  "$ObjDir\imgui\imgui_draw.obj" ^
  "$ObjDir\imgui\imgui_tables.obj" ^
  "$ObjDir\imgui\imgui_widgets.obj" ^
  "$ObjDir\imgui\imgui_impl_win32.obj" ^
  "$ObjDir\imgui\imgui_impl_dx11.obj"
if errorlevel 1 exit /b 1

echo [7/7] Compiling BSIDualSenseControl.exe (x86 DX11 ImGui control center)...
$rc /fo "build\obj\gui\app.res" src\gui\app.rc
if errorlevel 1 exit /b 1
cl /nologo /MT /O2 /W4 /EHsc /std:c++20 /utf-8 /DWIN32 /DNOMINMAX /DNDEBUG ^
  /Isrc /Ibuild\obj /Ithird_party\imgui /Ithird_party\imgui\backends ^
  /Fo"$ObjDir\gui\\" ^
  /Fe"$BuildDir\BSIDualSenseControl.exe" ^
  src\common\config.cpp ^
  src\common\logger.cpp ^
  src\common\telemetry.cpp ^
  src\common\weapon_catalog.cpp ^
  src\common\feedback_engine.cpp ^
  src\transport\dsx_protocol.cpp ^
  src\transport\dsx_udp_backend.cpp ^
  src\transport\dsx_pipe_backend.cpp ^
  src\transport\device_identity.cpp ^
  src\transport\dualsense_hid_backend.cpp ^
  src\transport\dualsense_input_bridge.cpp ^
  src\transport\dualsense_audio_haptics.cpp ^
  src\transport\transport_manager.cpp ^
  src\transport\controller_io.cpp ^
  src\gui\config_guard.cpp ^
  src\gui\app_actions.cpp ^
  src\gui\live_controller_session.cpp ^
  src\gui\gui_main.cpp ^
  /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF "build\obj\gui\app.res" "$BuildDir\imgui.lib" d3d11.lib dxgi.lib d3dcompiler.lib dwmapi.lib ole32.lib uuid.lib shell32.lib user32.lib gdi32.lib advapi32.lib ws2_32.lib hid.lib setupapi.lib cfgmgr32.lib wintrust.lib crypt32.lib
if errorlevel 1 exit /b 1

echo [verify] Checking xinput1_3.dll exports...
dumpbin /NOLOGO /EXPORTS "$BuildDir\xinput1_3.dll"
if errorlevel 1 exit /b 1
"@

# Keep workspace paths out of batch source. cmd gets its Unicode working directory directly.
$cmdBody = $cmdBody.Replace("$ProjectRoot\", '')
Set-Content -LiteralPath $cmdFile -Value $cmdBody -Encoding ASCII
Push-Location -LiteralPath $ProjectRoot
try {
    $mode = if ($TestsOnly) { 'tests' } else { 'full' }
    & cmd.exe /d /c "build\obj\$cmdName" $mode
    if ($LASTEXITCODE -ne 0) { throw "MSVC build failed with exit code $LASTEXITCODE" }
} finally {
    Pop-Location
}
if ($TestsOnly) { return }

Copy-Item -LiteralPath (Join-Path $ProjectRoot 'config\bsi_dualsense.ini') -Destination (Join-Path $BuildDir 'bsi_dualsense.ini') -Force
try {
    Copy-Item -LiteralPath (Join-Path $BuildDir 'BSIDualSenseControl.exe') -Destination (Join-Path $ProjectRoot 'BSIDualSenseControl.exe') -Force
} catch {
    Write-Host "[build] Note: Could not overwrite root BSIDualSenseControl.exe (currently running); fresh binary is in $BuildDir\BSIDualSenseControl.exe" -ForegroundColor Yellow
}

Write-Host "`n[build] SUCCESS! Artifacts in $BuildDir :" -ForegroundColor Green
Get-ChildItem -LiteralPath $BuildDir -File | Where-Object { $_.Extension -in '.dll','.exe','.ini' } | Format-Table Name, Length, LastWriteTime -AutoSize
