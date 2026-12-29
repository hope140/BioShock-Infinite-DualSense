<#
.SYNOPSIS
    Validate every listed file of a local player package. No files are executed.
#>
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$manifest = Join-Path $root 'SHA256SUMS.txt'
if (-not [IO.File]::Exists($manifest)) { throw 'Package checksum manifest missing. Extract the complete ZIP.' }
. (Join-Path $PSScriptRoot 'release_files.ps1')
$required = @(Get-BsiReleaseFileList)
$seen = @{}
foreach ($line in [IO.File]::ReadAllLines($manifest)) {
    if ($line -notmatch '^([0-9a-fA-F]{64})  ([a-zA-Z0-9_./-]+)$') { throw 'Invalid checksum entry.' }
    $name = $Matches[2]
    $expected = $Matches[1]
    if ($name -cnotin $required -or $seen.ContainsKey($name) -or $name.StartsWith('/') -or $name -match '(^|/)\.{1,2}(/|$)|//') {
        throw "Invalid or duplicate file name: $name"
    }
    $seen[$name] = $true
    $path = $root
    foreach ($part in $name.Split('/')) {
        $path = Join-Path $path $part
        if (!(Test-Path -LiteralPath $path) -or
            ((Get-Item -LiteralPath $path -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Missing or redirected package entry: $name"
        }
    }
    if (!(Test-Path -LiteralPath $path -PathType Leaf) -or
        (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $expected) {
        throw "Checksum mismatch: $name. Extract the ZIP again into an empty folder."
    }
}
foreach ($name in $required) {
    if (!$seen.ContainsKey($name)) { throw "Missing manifest entry: $name" }
}
Write-Host "[PASS] $($seen.Count) files checked against SHA256SUMS.txt"
