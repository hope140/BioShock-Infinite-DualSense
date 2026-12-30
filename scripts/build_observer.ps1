# Standalone x86 diagnostics, no deployment and no changes to the normal player build.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$CompilerBin)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$cc = Get-ChildItem -LiteralPath $CompilerBin -File -Filter 'clang*.exe' |
    Where-Object { $_.Name -match '^clang(-\d+)?\.exe$' } | Sort-Object Name | Select-Object -First 1
$cxx = Join-Path $CompilerBin 'clang++.exe'
if (!$cc -or !(Test-Path -LiteralPath $cxx -PathType Leaf)) { throw 'Expected an LLVM-MinGW bin folder with clang and clang++.' }

function Invoke-ObserverCompiler([string]$Compiler, [string[]]$Options) {
    & $Compiler @Options
    if ($LASTEXITCODE) { throw "Observer compilation failed ($LASTEXITCODE)" }
}

Push-Location -LiteralPath $root
try {
    $out = Join-Path $root 'build\observe'
    [void][IO.Directory]::CreateDirectory($out)
    $flags = @('--target=i686-w64-windows-gnu', '-O2', '-static', '-DNOMINMAX', '-fms-extensions',
               '-Isrc', '-Ithird_party/minhook/include', '-Ithird_party/minhook/src')
    $objects = foreach ($unit in 'buffer','trampoline','hook','hde/hde32') {
        $obj = Join-Path $out ((Split-Path $unit -Leaf) + '.obj')
        Invoke-ObserverCompiler $cc.FullName ($flags + @('-c', "third_party/minhook/src/$unit.c", '-o', $obj)) | Out-Host
        $obj
    }
    $flags += @('-std=c++20', '-Wall', '-Wextra')
    $proxy = Join-Path $out 'xinput1_3.dll'
    $plugin = Join-Path $out 'BSIDualSense.dll'
    Invoke-ObserverCompiler $cxx ($flags + @('-shared','src/proxy/xinput_proxy.cpp','src/proxy/xinput_proxy.def','-o',$proxy))
    Invoke-ObserverCompiler $cxx ($flags + @('-shared','src/game/module_id.cpp','src/observe/observe.cpp') + $objects + @('-o',$plugin))
    Get-Item -LiteralPath $proxy,$plugin | Select-Object Name,Length
} finally {
    Pop-Location
}
