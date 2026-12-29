# Shared discovery for PowerShell 5.1 and 7. Explicit paths take precedence.
function Get-BsiSteamRoots {
    $perUser = Get-ItemProperty -LiteralPath 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue
    $machine = Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam' -ErrorAction SilentlyContinue
    $roots = @($perUser.SteamPath, $machine.InstallPath, "$([Environment]::GetFolderPath('ProgramFilesX86'))\Steam", 'D:\Steam')
    $roots | Where-Object { $_ } | ForEach-Object { $_.Replace('/', '\').TrimEnd('\') } |
        Select-Object -Unique | Where-Object { Test-Path -LiteralPath $_ -PathType Container }
}

function Get-BsiSteamLibraries {
    $libraries = foreach ($root in Get-BsiSteamRoots) {
        $root
        $vdf = Join-Path $root 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf -PathType Leaf) {
            foreach ($line in Get-Content -LiteralPath $vdf -Encoding UTF8) {
                if ($line -match '^\s*"path"\s+"([^"]+)"') {
                    $Matches[1].Replace('\\', '\')
                }
            }
        }
    }
    (@($libraries) + @('D:\SteamLibrary','E:\SteamLibrary','F:\SteamLibrary')) |
        Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Container) } | Select-Object -Unique
}

function Resolve-BsiGameBinDir {
    param([string]$Hint)
    if ($Hint) {
        $candidates = @($Hint)
    } else {
        $candidates = foreach ($library in Get-BsiSteamLibraries) {
            Join-Path $library 'steamapps\common\BioShock Infinite\Binaries\Win32'
        }
    }
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath (Join-Path $candidate 'BioShockInfinite.exe') -PathType Leaf) {
            return (Resolve-Path -LiteralPath $candidate).ProviderPath
        }
    }
    throw "BioShockInfinite.exe not found. Set -GameBinDir to the game's Binaries\Win32 folder."
}

function Find-BsiDsxExecutable {
    foreach ($library in Get-BsiSteamLibraries) {
        foreach ($rel in 'steamapps\common\DSX\Main_v3_Beta\DSX.exe','steamapps\common\DSX\DSX.exe') {
            $path = Join-Path $library $rel
            if (Test-Path -LiteralPath $path -PathType Leaf) { return $path }
        }
    }
}

function Get-BsiUserConfigDirectory {
    $documents = [Environment]::GetFolderPath('MyDocuments')
    if ($documents) { return Join-Path $documents 'My Games\BioShock Infinite\XGame\Config' }
}

function Test-BsiProxy {
    param([string]$Path)
    # Recognize this project's exports without loading the DLL into PowerShell.
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $false }
    $image = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($Path))
    return $image.Contains('BSIDS_SetPostGetStateHook') -and $image.Contains('BSIDS_SetPreSetStateHook')
}
