<#
.SYNOPSIS
    Build a local Win32 package from an explicit file list. No deployment or network step.
#>
[CmdletBinding()]
param([switch]$SkipBuild, [switch]$ScenePreview)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release_files.ps1')
Add-Type -AssemblyName System.IO.Compression
$root = Split-Path -Parent $PSScriptRoot
$version = [IO.File]::ReadAllText((Join-Path $root 'VERSION')).Trim()
if ($version -notmatch '^[0-9]{1,4}\.[0-9]{1,4}\.[0-9]{1,4}$') { throw 'Invalid VERSION.' }
$name = "BioShock-Infinite-DualSense-V$version"
if ($ScenePreview) { $name += '-ScenePreview' }
$dist = Join-Path $root 'dist'
[void][IO.Directory]::CreateDirectory($dist)
if ((Get-Item -LiteralPath $dist -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw 'Refusing to write to a redirected dist directory.'
}
$zip = Join-Path $dist "$name-win32.zip"
$build = Join-Path $PSScriptRoot 'build.ps1'
if (!$SkipBuild) { & $build }
$inputs = @(Get-Item -LiteralPath $build,(Join-Path $root 'VERSION'))
$inputs += @(Get-ChildItem -LiteralPath (Join-Path $root 'src'),(Join-Path $root 'third_party') -File -Recurse)
$latest = ($inputs | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1)
$files = @(Get-BsiReleaseFileList | Sort-Object)
$payload = [ordered]@{}
$sha = [Security.Cryptography.SHA256]::Create()
try {
    $lines = foreach ($file in $files) {
        $source = switch ($file) {
            'README.md' { 'PLAYER.md' }
            'BSIDualSenseControl.exe' { 'build/BSIDualSenseControl.exe' }
            default { $file }
        }
        $path = $root
        foreach ($part in $source.Split('/')) {
            $path = Join-Path $path $part
            $item = Get-Item -LiteralPath $path -Force
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Redirected path: $source" }
        }
        if ($file -match '\.(dll|exe)$') {
            if ($item.VersionInfo.ProductVersion -cne $version) { throw "Version mismatch: $file" }
            if ($item.LastWriteTimeUtc -lt $latest.LastWriteTimeUtc) {
                throw "Rebuild before packaging: $file is older than $($latest.Name)"
            }
        }
        $data = [IO.File]::ReadAllBytes($path)
        if (!$data.Length) { throw "Empty release file: $file" }
        if ($file -eq 'config/bsi_dualsense.ini') {
            # Pin the reviewed defaults, including the absence of user device IDs and local comments.
            # Ignore only Git's LF/CRLF conversion. Review and update this pin for intentional changes.
            $normalized = [Text.Encoding]::UTF8.GetString($data).Replace([string][char]13 + [char]10, [string][char]10)
            $pin = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($normalized))).Replace('-','')
            if ($pin -ne '11dfbd303c036c9976074722467aff39ebae934c9d5b2751f77670cf0a09e42b') {
                throw 'The installation template differs from the reviewed defaults. Do not ship personal settings.'
            }
            if ($ScenePreview) {
                # Enable only the scene layer in the separate local trial package.
                # Validate the normal template first and leave it untouched on disk.
                $template = [Text.Encoding]::UTF8.GetString($data)
                $setting = '(?m)^enable_scene_haptics = 0(?=\r?$)'
                if ([regex]::Matches($template, $setting).Count -ne 1) { throw 'Missing scene setting.' }
                $data = [Text.Encoding]::UTF8.GetBytes(($template -replace $setting, 'enable_scene_haptics = 1'))
            }
        }
        $payload[$file] = $data
        [BitConverter]::ToString($sha.ComputeHash($data)).Replace('-','').ToLowerInvariant() + '  ' + $file
    }
    $payload['SHA256SUMS.txt'] = [Text.Encoding]::ASCII.GetBytes(($lines -join [Environment]::NewLine) + [Environment]::NewLine)
} finally { $sha.Dispose() }

$temp = Join-Path $dist ([Guid]::NewGuid().ToString('N') + '.zip.tmp')
try {
    $stream = [IO.File]::Open($temp, 'CreateNew', 'Write', 'None')
    try {
        $archive = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Create, $true)
        try {
            foreach ($file in $payload.Keys) {
                $entry = $archive.CreateEntry("$name/$file", [IO.Compression.CompressionLevel]::Optimal)
                # Identical build inputs should yield the same archive on the same toolchain.
                $entry.LastWriteTime = [DateTimeOffset]::new(2000,1,1,0,0,0,[TimeSpan]::Zero)
                $output = $entry.Open()
                try {
                    $data = $payload[$file]
                    $output.Write($data, 0, $data.Length)
                } finally { $output.Dispose() }
            }
        } finally { $archive.Dispose() }
    } finally { $stream.Dispose() }
    $digest = (Get-FileHash -LiteralPath $temp -Algorithm SHA256).Hash.ToLowerInvariant()
    $line = "$digest  $([IO.Path]::GetFileName($zip))"
    [IO.File]::WriteAllText("$temp.sha256", $line + [Environment]::NewLine, [Text.Encoding]::ASCII)
    foreach ($suffix in '', '.sha256') {
        $dest = $zip + $suffix
        if ([IO.File]::Exists($dest)) {
            if ((Get-Item -LiteralPath $dest -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "Refusing to replace a redirected output: $dest"
            }
            [IO.File]::Replace($temp + $suffix, $dest, [System.Management.Automation.Language.NullString]::Value)
        } else {
            [IO.File]::Move($temp + $suffix, $dest)
        }
    }
    Write-Host "[package] $zip ($($payload.Count) files)"
    Write-Host $line
} finally {
    foreach ($path in $temp, "$temp.sha256") {
        if ([IO.File]::Exists($path)) { Remove-Item -LiteralPath $path -Force }
    }
}
