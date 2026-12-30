<#
.SYNOPSIS
    Compare synthetic 8 ms feedback traces from two trusted local source trees.
    Both builds use the current test driver. No install, game, DSX or controller.
.PARAMETER ReferenceRoot
    Trusted local reference tree containing src/ and config/. Defaults to backups/feedback-reference.
.PARAMETER AllowAmbientPcmChange
    Accept only PCM deltas in the environment scene when deliberately revising ambient synthesis.
    Always verify trigger, event, DSX, USB and Bluetooth columns for every tick.
.PARAMETER ReportChanges
    For intentional tuning: compare event identity and report per-scenario
    output differences in changes.csv. This mode never certifies parity.
#>
[CmdletBinding()]
param([string]$ReferenceRoot, [switch]$AllowAmbientPcmChange, [switch]$ReportChanges)

$ErrorActionPreference = 'Stop'
if ($ReportChanges -and $AllowAmbientPcmChange) { throw 'Select only one comparison mode.' }
$root = Split-Path -Parent $PSScriptRoot
if (!$ReferenceRoot) { $ReferenceRoot = Join-Path $root 'backups\feedback-reference' }
if (!(Test-Path -LiteralPath (Join-Path $ReferenceRoot 'src\common\feedback_engine.cpp') -PathType Leaf)) {
    throw 'Missing baseline. Use -ReferenceRoot with a trusted reference source tree.'
}
$ReferenceRoot = (Resolve-Path -LiteralPath $ReferenceRoot).ProviderPath
if ($ReferenceRoot -eq $root) { throw 'The reference root must differ from the current workspace.' }
$work = Join-Path $root 'build\feedback-parity'
$driver = Join-Path $root 'src\tests\feel_reference.cpp'
[void][IO.Directory]::CreateDirectory($work)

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
call "%BSI_PARITY_VCVARS%" >nul
if errorlevel 1 exit /b 1
cd /d "%~dp0" || exit /b 1
if defined BSI_PARITY_INC set "INCLUDE=%INCLUDE%;%BSI_PARITY_INC%"
if defined BSI_PARITY_LIB set "LIB=%LIB%;%BSI_PARITY_LIB%"
cl /nologo /MT /O2 /W4 /EHsc /std:c++20 /utf-8 /DWIN32 /DNOMINMAX /DNDEBUG /I"%BSI_PARITY_SRC%" ^
  /Fe:feel_reference.exe "%BSI_PARITY_DRIVER%" ^
  "%BSI_PARITY_SRC%\common\config.cpp" ^
  "%BSI_PARITY_SRC%\common\logger.cpp" ^
  "%BSI_PARITY_SRC%\common\feedback_engine.cpp" ^
  "%BSI_PARITY_SRC%\common\weapon_catalog.cpp" ^
  "%BSI_PARITY_SRC%\transport\device_identity.cpp" ^
  "%BSI_PARITY_SRC%\transport\dsx_protocol.cpp" ^
  "%BSI_PARITY_SRC%\transport\dualsense_hid_backend.cpp" ^
  "%BSI_PARITY_SRC%\transport\dualsense_audio_haptics.cpp" ^
  /link /OPT:REF /OPT:ICF bcrypt.lib hid.lib setupapi.lib cfgmgr32.lib advapi32.lib user32.lib ole32.lib
exit /b %errorlevel%
'@

function Invoke-BsiTrace([string]$Tree, [string]$Name) {
    $env:BSI_PARITY_SRC = Join-Path $Tree 'src'
    $config = Join-Path $Tree 'config\bsi_dualsense.ini'
    if (!(Test-Path -LiteralPath $config -PathType Leaf)) { throw "Missing $config" }
    $dir = Join-Path $work $Name
    [void][IO.Directory]::CreateDirectory($dir)
    Set-Content -LiteralPath (Join-Path $dir 'compile.cmd') -Value $buildCommand -Encoding ASCII
    Push-Location -LiteralPath $dir
    try {
        Write-Host "[parity] $Name x86"
        & cmd.exe /d /v:off /c compile.cmd
        if ($LASTEXITCODE -ne 0) { throw "Parity build failed for $Name." }
        & (Join-Path $dir 'feel_reference.exe') $config
        if ($LASTEXITCODE -ne 0) { throw "Parity capture failed for $Name." }
    } finally {
        Pop-Location
    }
}

function Compare-BsiTrace([string]$Reference, [string]$Current) {
    $reports = @{}
    $report = Join-Path $work 'changes.csv'
    if ($ReportChanges) { [IO.File]::WriteAllText($report,'') }
    $expected = (Get-FileHash -LiteralPath $Reference -Algorithm SHA256).Hash
    $actual = (Get-FileHash -LiteralPath $Current -Algorithm SHA256).Hash
    Write-Host "[parity] Reference SHA256 $expected"
    Write-Host "[parity] Current   SHA256 $actual"
    if ($expected -eq $actual) {
        Write-Host "[PASS] Identical per-tick triggers, pulses, DSX, USB, Bluetooth and four-channel PCM."
        return
    }
    $a = [IO.File]::OpenText($Reference)
    $b = [IO.File]::OpenText($Current)
    try {
        $changedAmbient = 0
        $head = $a.ReadLine()
        if ($head -cne $b.ReadLine()) { throw 'Trace columns differ.' }
        $columns = $head.Split([char]9)
        while (!$a.EndOfStream -and !$b.EndOfStream) {
            $left = $a.ReadLine()
            $right = $b.ReadLine()
            if ($left -ceq $right) { continue }
            $x = $left.Split([char]9)
            $y = $right.Split([char]9)
            if ($x.Count -ne $columns.Count -or $y.Count -ne $columns.Count) { throw 'Invalid trace row.' }
            if ($ReportChanges) {
                for ($i=0; $i -lt 4; ++$i) {
                    if ($x[$i] -cne $y[$i]) { throw "Input trace changed at $($x[1]) / $($x[2])" }
                }
                $key = $x[0] + '/' + $x[1]
                if (!$reports.ContainsKey($key)) {
                    $item = [ordered]@{profile=$x[0];scenario=$x[1];changedTicks=0}
                    foreach ($column in $columns[4..($columns.Count-1)]) { $item[$column] = 0 }
                    $reports[$key] = $item
                }
                $row = $reports[$key]
                ++$row.changedTicks
                for ($i=4; $i -lt $columns.Count; ++$i) {
                    if ($x[$i] -cne $y[$i]) { $row[$columns[$i]] += 1 }
                }
                continue
            }
            $differences = for ($i = 0; $i -lt $columns.Count; ++$i) {
                if ($x[$i] -cne $y[$i]) { $columns[$i] }
            }
            if ($AllowAmbientPcmChange -and $x[1] -ceq 'environment' -and
                $x.Count -eq $columns.Count -and $y.Count -eq $columns.Count -and
                @($differences).Count -eq 1 -and $differences -ceq 'pcm48k4ch') {
                ++$changedAmbient
                continue
            }
            throw "Feedback difference in $($x[0]) / $($x[1]) at $($x[2]) ms ($($differences -join ', ')). See $work."
        }
        if ($a.EndOfStream -and $b.EndOfStream -and $ReportChanges -and $reports.Count) {
            $options = @{}
            if ($PSVersionTable.PSVersion.Major -lt 6) { $options.NoTypeInformation = $true }
            $reports.Values | ForEach-Object { [pscustomobject]$_ } | Sort-Object profile,scenario |
                Export-Csv -LiteralPath $report -Encoding UTF8 @options
            Write-Host "[REPORT] $($reports.Count) scenarios changed. Inspect $report. No parity claim."
            return
        }
        if ($a.EndOfStream -and $b.EndOfStream -and $changedAmbient -gt 0) {
            Write-Host "[PASS] Only the environment PCM changed ($changedAmbient ticks). All trigger, pulse, protocol and non-environment PCM columns match."
            return
        }
        throw "Trace lengths or encodings differ. See $work."
    } finally {
        $a.Dispose()
        $b.Dispose()
    }
}

$lock = [IO.FileStream]::new((Join-Path $work '.lock'), [IO.FileMode]::CreateNew,
    [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 1, [IO.FileOptions]::DeleteOnClose)
$variables = @('BSI_PARITY_SRC','BSI_PARITY_DRIVER','BSI_PARITY_VCVARS','BSI_PARITY_INC','BSI_PARITY_LIB')
$saved = @{}
foreach ($key in $variables) { $saved[$key] = [Environment]::GetEnvironmentVariable($key) }
try {
    $env:BSI_PARITY_VCVARS = $vcvars
    $env:BSI_PARITY_DRIVER = $driver
    $env:BSI_PARITY_INC = $extraInclude
    $env:BSI_PARITY_LIB = $extraLib
    Invoke-BsiTrace $ReferenceRoot 'reference'
    Invoke-BsiTrace $root 'current'
    Compare-BsiTrace (Join-Path $work 'reference\trace.tsv') (Join-Path $work 'current\trace.tsv')
} finally {
    foreach ($key in $variables) { [Environment]::SetEnvironmentVariable($key, $saved[$key]) }
    $lock.Dispose()
}
