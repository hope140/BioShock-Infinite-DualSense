<#
.SYNOPSIS
    Exercise a locally built player ZIP in isolation, without a game, installer or hardware test.
.PARAMETER ZipPath
    ZIP with a matching .zip.sha256 sibling. Defaults to this checkout's VERSION.
.PARAMETER ScenePreview
    Verify the separate preview root and the single reviewed configuration override.
.PARAMETER NoGui
    Run file, deployment-recognition and offline console checks only.
#>
[CmdletBinding()]
param([string]$ZipPath, [switch]$ScenePreview, [switch]$NoGui)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'release_files.ps1')
Add-Type -AssemblyName System.IO.Compression

$root = Split-Path -Parent $PSScriptRoot
$version = [IO.File]::ReadAllText((Join-Path $root 'VERSION')).Trim()
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid local VERSION.' }
$name = "BioShock-Infinite-DualSense-V$version"
if ($ScenePreview -or ($ZipPath -and [IO.Path]::GetFileName($ZipPath) -ceq "$name-ScenePreview-win32.zip")) {
    $ScenePreview = $true
    $name += '-ScenePreview'
}
if (!$ZipPath) { $ZipPath = Join-Path $root "dist\$name-win32.zip" }
$zip = (Resolve-Path -LiteralPath $ZipPath).ProviderPath
$digest = [IO.File]::ReadAllLines("$zip.sha256")
if ($digest.Length -ne 1 -or $digest[0] -cnotmatch '^([0-9a-fA-F]{64})  (.+)$' -or
    $Matches[2] -cne [IO.Path]::GetFileName($zip)) {
    throw 'Expected one SHA256 digest, two spaces and the exact ZIP filename.'
}
$expectedDigest = $Matches[1]

# All accepted names come from the local release recipe, never from the archive.
$files = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
$folders = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
[void]$folders.Add("$name/")
foreach ($file in (@(Get-BsiReleaseFileList) + 'SHA256SUMS.txt')) {
    if ($file -cnotmatch '^[a-zA-Z0-9_.-]+(/[a-zA-Z0-9_.-]+)*$' -or
        $file -match '\.(/|$)' -or !$files.Add($file)) {
        throw "Bad path or duplicate in local release list: $file"
    }
    $parent = $file
    while ($parent.Contains('/')) {
        $parent = $parent.Substring(0, $parent.LastIndexOf('/'))
        [void]$folders.Add("$name/$parent/")
    }
}

$build = (Resolve-Path -LiteralPath (Join-Path $root 'build')).ProviderPath
if ((Get-Item -LiteralPath $build -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw 'Refusing to extract into a redirected build directory.'
}
$leaf = "包测试 [本地] O'Brien " + [Guid]::NewGuid().ToString('N')
$work = Join-Path $build $leaf
$package = Join-Path $work $name
if (Test-Path -LiteralPath $work) { throw 'Temporary package directory already exists.' }
[void][IO.Directory]::CreateDirectory($work)
try {
    # Hold the same archive open for both hashing and extraction.
    $stream = [IO.File]::Open($zip, 'Open', 'Read', 'Read')
    try {
        if ((Get-FileHash -InputStream $stream -Algorithm SHA256).Hash -ne $expectedDigest) {
            throw 'The ZIP digest does not match its sidecar.'
        }
        $stream.Position = 0
        $archive = [IO.Compression.ZipArchive]::new($stream, [IO.Compression.ZipArchiveMode]::Read, $true)
        try {
            $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
            $entries = @{}
            $totalBytes = 0L
            foreach ($entry in $archive.Entries) {
                $path = $entry.FullName
                if (!$path.StartsWith("$name/", [StringComparison]::Ordinal) -or !$seen.Add($path)) {
                    throw "Wrong package root or duplicate entry: $path"
                }
                # Reject Unix links and Windows reparse points.
                $attr = $entry.ExternalAttributes
                $kind = ($attr -shr 16) -band 0xF000
                if (($attr -band 0x400) -or ($kind -notin 0,0x4000,0x8000)) {
                    throw "Non-regular ZIP entry: $path"
                }
                if ($folders.Contains($path)) {
                    if ($kind -eq 0x8000 -or $entry.Length) { throw "Invalid ZIP folder: $path" }
                    continue
                }
                $file = $path.Substring($name.Length + 1)
                if (!$files.Contains($file) -or $kind -eq 0x4000 -or ($attr -band 0x10)) {
                    throw "Unexpected ZIP entry: $path"
                }
                $dest = [IO.Path]::GetFullPath((Join-Path $package $file))
                if (!$dest.StartsWith("$package\", [StringComparison]::OrdinalIgnoreCase)) {
                    throw "Entry escapes the package: $path"
                }
                $totalBytes += $entry.Length
                if ($entry.Length -lt 0 -or $totalBytes -gt 256MB) { throw 'Invalid or oversized player archive.' }
                $entries[$file] = $entry
            }
            if ($entries.Count -ne $files.Count) { throw 'Missing one or more required package files.' }

            $buffer = [byte[]]::new(65536)
            foreach ($file in $files) {
                $entry = $entries[$file]
                $dest = Join-Path $package $file
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($dest))
                $source = $entry.Open()
                try {
                    $output = [IO.File]::Open($dest, 'CreateNew', 'Write', 'None')
                    try {
                        while (($read = $source.Read($buffer, 0, $buffer.Length)) -gt 0) {
                            if ($output.Position + $read -gt $entry.Length) { throw "Oversized ZIP entry: $file" }
                            $output.Write($buffer, 0, $read)
                        }
                        if ($output.Position -ne $entry.Length) { throw "Truncated ZIP entry: $file" }
                    } finally { $output.Dispose() }
                } finally { $source.Dispose() }
            }
        } finally { $archive.Dispose() }
    } finally { $stream.Dispose() }

    # The ZIP and its digest alone do not establish which code will run.
    # Pin executable content to the checkout and its current local build.
    $listed = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($line in [IO.File]::ReadAllLines((Join-Path $package 'SHA256SUMS.txt'))) {
        if ($line -cnotmatch '^([0-9a-fA-F]{64})  ([a-zA-Z0-9_./-]+)$') { throw 'Invalid manifest line.' }
        $file = $Matches[2]
        $hash = $Matches[1]
        if (!$files.Contains($file) -or $file -eq 'SHA256SUMS.txt' -or !$listed.Add($file)) {
            throw "Unexpected manifest entry: $file"
        }
        if ((Get-FileHash -LiteralPath (Join-Path $package $file) -Algorithm SHA256).Hash -ne $hash) {
            throw "Bad package hash: $file"
        }
        if ($file -match '\.(ps1|exe|dll)$') {
            $local = if ($file -eq 'BSIDualSenseControl.exe') { Join-Path $build $file } else { Join-Path $root $file }
            if ((Get-FileHash -LiteralPath $local -Algorithm SHA256).Hash -ne $hash) {
                throw "Refusing to execute a package different from the local build: $file"
            }
        }
    }
    if ($listed.Count -ne ($files.Count - 1) -or
        [IO.File]::ReadAllText((Join-Path $package 'VERSION')).Trim() -cne $version) {
        throw 'Incomplete package manifest or wrong version.'
    }
    Write-Host "[PASS] ZIP digest, single root and $($files.Count) expected entries."

    # Keep the player-facing reference in sync with the exact shipped template.
    $defaults = @{}
    foreach ($line in [IO.File]::ReadAllLines((Join-Path $package 'config\bsi_dualsense.ini'))) {
        if ($line -cmatch '^(\w+)\s*=\s*(\S+)\s*$') {
            $defaults.Add($Matches[1], $Matches[2])
        }
    }
    $documented = @{}
    foreach ($line in [IO.File]::ReadAllLines((Join-Path $package 'docs\CONFIGURATION.md'))) {
        if ($line -cmatch '^\| `(\w+)` \| `([^`]+)` \|') {
            $documented.Add($Matches[1], $Matches[2])
        }
    }
    if (!$defaults.Count -or $defaults.Count -ne $documented.Count) { throw 'Documented configuration key count mismatch.' }
    if ($ScenePreview) {
        if ($documented['enable_scene_haptics'] -cne '0' -or $defaults['enable_scene_haptics'] -cne '1') {
            throw 'Expected only the reviewed preview scene opt-in.'
        }
        $documented['enable_scene_haptics'] = '1'
    }
    $expectedConfig = [IO.File]::ReadAllText((Join-Path $root 'config\bsi_dualsense.ini'))
    if ($ScenePreview) {
        $expectedConfig = $expectedConfig -replace '(?m)^enable_scene_haptics = 0(?=\r?$)', 'enable_scene_haptics = 1'
    }
    if ([IO.File]::ReadAllText((Join-Path $package 'config\bsi_dualsense.ini')) -cne $expectedConfig) {
        throw 'Packaged settings differ from the selected template.'
    }
    foreach ($key in $defaults.Keys) {
        if ($defaults[$key] -cne $documented[$key]) { throw "Wrong documented default for $key." }
    }
    Write-Host "[PASS] All $($defaults.Count) documented defaults match the package."

    $verify = Join-Path $package 'scripts\verify.ps1'
    & $verify
    . (Join-Path $package 'scripts\steam_paths.ps1')
    . (Join-Path $package 'scripts\deployment.ps1')
    $payload = Get-BsiPackage $package
    if ($payload.version -cne $version) { throw 'Deployment script rejected this build.' }
    Write-Host '[PASS] Installer recognized the packaged core, proxy, watchdog, INI and version.'
    & (Join-Path $package 'scripts\Run_Tests.ps1')
    if ($LASTEXITCODE -ne 0) { throw "Packaged offline tests exited with code $LASTEXITCODE." }

    if (!$NoGui) {
        $control = Join-Path $package 'BSIDualSenseControl.exe'
        # Windows PowerShell treats brackets in Start-Process -WorkingDirectory as wildcards.
        foreach ($mode in '--smoke-test', '--smoke-test --compact') {
            $start = [Diagnostics.ProcessStartInfo]::new($control, $mode)
            $start.UseShellExecute = $false
            $start.WorkingDirectory = $package
            $start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
            $start.CreateNoWindow = $true
            $process = [Diagnostics.Process]::Start($start)
            try {
                [void]$process.Handle
                if (!$process.WaitForExit(30000)) {
                    if (!$process.HasExited) { $process.Kill(); [void]$process.WaitForExit(3000) }
                    throw 'Packaged GUI smoke test exceeded 30 seconds.'
                }
                if ($process.ExitCode -ne 0) { throw "Packaged GUI smoke test exited with code $($process.ExitCode)." }
            } finally { $process.Dispose() }
        }
        Write-Host '[PASS] Hidden GUI, compact scrolling and fixed save bar.'
    } else { Write-Host '[SKIP] GUI smoke checks (-NoGui).' }

    # Only the disposable copy changes. A missing path or unrelated exception
    # cannot pass the negative check.
    [IO.File]::AppendAllText((Join-Path $package 'config\bsi_dualsense.ini'), [Environment]::NewLine + '; package checksum test')
    $rejected = $false
    try { & $verify } catch {
        if (!$_.Exception.Message.StartsWith('Checksum mismatch: config/bsi_dualsense.ini')) { throw }
        $rejected = $true
    }
    if (!$rejected) { throw 'Verifier accepted the modified INI.' }
    Write-Host '[PASS] Packaged verifier rejected the modified INI.'
} finally {
    $resolved = Get-Item -LiteralPath $work -Force
    if ($resolved.FullName -ne [IO.Path]::GetFullPath($work) -or $resolved.Parent.FullName -ne $build -or
        $resolved.Name -cne $leaf -or ($resolved.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Unexpected test directory. Cleanup cancelled.'
    }
    Remove-Item -LiteralPath $resolved.FullName -Recurse -Force
}
