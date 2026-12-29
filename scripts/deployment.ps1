# All paths in a deployment transaction are fixed siblings of the verified game executable.
$BsiReceiptName = '.BSIDualSense.install.json'
$BsiBinaries = @('BSIDualSenseWatchdog.exe','BSIDualSense.dll','xinput1_3.dll')
$BsiConfigName = 'bsi_dualsense.ini'
$BsiPayload = $BsiBinaries + $BsiConfigName
$BsiFiles = $BsiPayload + @('xinput1_3.dll.bak',$BsiReceiptName)
foreach ($payloadFile in $BsiPayload) { $BsiFiles += ".BSIDualSense.previous.$payloadFile.bin" }
$BsiVersionPattern = '^\d+\.\d+\.\d+$'

function Get-BsiFileDigest([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return '-' }
    $file = Get-Item -LiteralPath $Path -Force
    if ($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Expected a regular file: $Path"
    }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256 -ErrorAction Stop).Hash
}

function Get-BsiDeploymentSnapshot([string]$Target) {
    $snapshot = @{}
    foreach ($name in $BsiFiles) {
        $snapshot[$name] = Get-BsiFileDigest (Join-Path $Target $name)
    }
    return $snapshot
}

# Inspect bytes only. This is an ownership check for older installs without a
# receipt, not a signature check. The proxy alone never authorizes unrelated DLLs.
function Test-BsiComponent([string]$File, [string]$Name, [string]$Version = '') {
    if ($Name -eq 'xinput1_3.dll') { return Test-BsiProxy $File }
    $bytes = [IO.File]::ReadAllBytes($File)
    if ($bytes.Length -lt 64 -or [BitConverter]::ToUInt16($bytes, 0) -ne 0x5A4D) { return $false }
    $offset = [BitConverter]::ToUInt32($bytes, 60)
    if ($offset -gt ($bytes.Length - 6) -or [BitConverter]::ToUInt32($bytes, $offset) -ne 0x4550 -or
        [BitConverter]::ToUInt16($bytes, $offset + 4) -ne 0x14C) { return $false }
    $text = [Text.Encoding]::ASCII.GetString($bytes)
    if ($Name -eq 'BSIDualSense.dll') {
        # Preserve recognition of pre-release installs during update and rollback.
        $suffix = if ($Version -and $Version -ne 'legacy') { "$Version starting" } else { '' }
        return ($text.Contains("BSI-DualSense V$suffix") -or $text.Contains("BSI-DualSense v$suffix")) -and
            $text.Contains('Host build VERIFIED')
    }
    return $Name -eq 'BSIDualSenseWatchdog.exe' -and $text.Contains('bsi-dualsense') -and
        $text.Contains('DSX-UDP') -and !$text.Contains('BSI-DualSense v') -and !$text.Contains('BSI-DualSense V')
}

function Get-BsiPackage([string]$Root) {
    $versionPath = Join-Path $Root 'VERSION'
    $versionHash = Get-BsiFileDigest $versionPath
    if ($versionHash -eq '-') { throw 'Missing VERSION in the package root.' }
    $version = [IO.File]::ReadAllText($versionPath).Trim()
    if ($version -notmatch $BsiVersionPattern) { throw 'Invalid VERSION in the package root.' }
    $hashes = @{}
    $required = @{VERSION=$versionHash}
    foreach ($name in $BsiBinaries) {
        $file = Join-Path $Root "build\$name"
        $hashes[$name] = Get-BsiFileDigest $file
        if ($hashes[$name] -eq '-' -or !(Test-BsiComponent $file $name $version)) {
            throw "Missing, unrecognized or mismatched $name in package $version."
        }
        $required["build/$name"] = $hashes[$name]
    }
    $hashes[$BsiConfigName] = Get-BsiFileDigest (Join-Path $Root "config\$BsiConfigName")
    if ($hashes[$BsiConfigName] -eq '-') { throw "Missing config\$BsiConfigName." }
    $required["config/$BsiConfigName"] = $hashes[$BsiConfigName]

    # Local source builds do not require a release manifest. Never use paths
    # from a manifest for file I/O. Only look up the five expected entries.
    $manifest = Join-Path $Root 'SHA256SUMS.txt'
    $hasManifest = (Get-BsiFileDigest $manifest) -ne '-'
    if (!$hasManifest -and [IO.File]::Exists((Join-Path $Root 'scripts\verify.ps1')) -and
        ![IO.File]::Exists((Join-Path $Root 'scripts\build.ps1'))) {
        throw 'Missing release checksums. Extract the complete package.'
    }
    if ($hasManifest) {
        $checked = @{}
        foreach ($line in [IO.File]::ReadAllLines($manifest)) {
            if (!$line.Trim()) { continue }
            if ($line -notmatch '^([0-9a-f]{64})\s+\*?(.+)$') { throw 'Invalid SHA256SUMS.txt entry.' }
            $id = $Matches[2].Replace('\','/')
            if (!$required.ContainsKey($id)) { continue }
            if ($checked.ContainsKey($id) -or $Matches[1] -ne $required[$id]) {
                throw "Release checksum mismatch or duplicate entry: $id"
            }
            $checked[$id] = $true
        }
        if ($checked.Count -ne $required.Count) { throw 'Incomplete SHA256SUMS.txt.' }
    }
    return @{version=$version; files=$hashes}
}

function Get-BsiInstalledState([string]$Target, [hashtable]$Initial) {
    $state = @{
        installed=$false; complete=$false; backup='-'; version='legacy'
        previousVersion=''; previousFiles=@{}; files=@{}
    }
    $proxyPresent = $Initial['xinput1_3.dll'] -ne '-'
    $ownProxy = $proxyPresent -and (Test-BsiProxy (Join-Path $Target 'xinput1_3.dll'))
    $registered = $Initial[$BsiReceiptName] -ne '-'
    $state.installed = $registered -or $ownProxy
    $state.foreignProxy = $proxyPresent -and !$ownProxy
    $v2 = $false
    if ($registered) {
        $info = [IO.File]::ReadAllText((Join-Path $Target $BsiReceiptName)) | ConvertFrom-Json
        if ($info.format -notin 'BSIDualSense-1','BSIDualSense-2' -or
            $info.backup -notmatch '^(-|[a-f0-9]{64})$') { throw 'Invalid installation receipt.' }
        if ($state.foreignProxy) { throw 'The installed proxy was replaced by another XInput proxy.' }
        $state.backup = $info.backup
        if ($info.backup -ne '-' -and $Initial['xinput1_3.dll.bak'] -ne $info.backup) {
            throw 'The previous XInput proxy backup is missing or changed.'
        }
        $v2 = $info.format -eq 'BSIDualSense-2'
        if ($v2) {
            if (($info.version -ne 'legacy' -and $info.version -notmatch $BsiVersionPattern) -or
                ($info.previousVersion -and $info.previousVersion -ne 'legacy' -and
                 $info.previousVersion -notmatch $BsiVersionPattern)) { throw 'Invalid installed version.' }
            $state.version = $info.version
            $state.previousVersion = [string]$info.previousVersion
        }
    }
    $state.complete = $state.installed
    foreach ($name in $BsiBinaries) {
        $actual = $Initial[$name]
        if ($v2 -and $info.files.$name -notmatch '^[a-f0-9]{64}$') {
            throw "Invalid receipt for $name."
        }
        if ($actual -eq '-') {
            $state.complete = $false
            continue # Missing components may be repaired, changed ones may not be overwritten.
        }
        if ($name -eq 'xinput1_3.dll' -and $state.foreignProxy) { continue }
        if (!$state.installed -or ($v2 -and $actual -ne $info.files.$name) -or
            !(Test-BsiComponent (Join-Path $Target $name) $name $state.version)) {
            throw "Changed or unowned component: $name. No files were modified."
        }
        $state.files[$name] = $actual
    }
    # User edits to the INI are expected and should be preserved by default.
    if ($Initial[$BsiConfigName] -ne '-') { $state.files[$BsiConfigName] = $Initial[$BsiConfigName] }
    foreach ($name in $BsiPayload) {
        $stored = $Initial[".BSIDualSense.previous.$name.bin"]
        $expected = if ($state.previousVersion) { $info.previousFiles.$name } else { $null }
        if ($null -eq $expected) {
            if (($state.previousVersion -and $name -ne $BsiConfigName) -or $stored -ne '-') {
                throw "Missing or unowned rollback record for $name."
            }
        } elseif ($expected -notmatch '^[a-f0-9]{64}$' -or $stored -ne $expected) {
            throw "Missing or changed rollback file: $name"
        } else {
            $state.previousFiles[$name] = $expected
        }
    }
    return $state
}

function New-BsiReceipt([hashtable]$State, [string]$Operation) {
    return [ordered]@{
        format='BSIDualSense-2'
        version=$State.version
        previousVersion=$State.previousVersion
        installedUtc=[DateTime]::UtcNow.ToString('o')
        operation=$Operation
        backup=$State.backup
        files=$State.files
        previousFiles=$State.previousFiles
    } | ConvertTo-Json -Depth 4
}

function Complete-BsiTransaction([string]$Target, [string]$Pending) {
    # Rename first so an interruption during cleanup cannot roll a completed update back.
    $done = Join-Path $Target ('.BSIDualSense.done.' + [Guid]::NewGuid().ToString('N'))
    [IO.Directory]::Move($Pending, $done)
    try {
        foreach ($name in $BsiFiles) {
            foreach ($prefix in 'old-','new-') { [IO.File]::Delete((Join-Path $done ($prefix + $name))) }
        }
        [IO.File]::Delete((Join-Path $done 'plan.json'))
        [IO.Directory]::Delete($done)
    } catch {
        Write-Warning "Deployment finished. Left temporary files in $done"
    }
}

function Undo-BsiTransaction([string]$Target) {
    $pending = Join-Path $Target '.BSIDualSense.pending'
    if (-not (Test-Path -LiteralPath $pending)) { return }
    if ((Get-Item -LiteralPath $pending -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Refusing redirected transaction folder: $pending"
    }
    $journal = Join-Path $pending 'plan.json'
    if ((Get-BsiFileDigest $journal) -eq '-') { throw 'Missing deployment journal.' }
    $plan = [IO.File]::ReadAllText($journal) | ConvertFrom-Json
    if ($plan.format -ne 'BSI-transaction-1' -or !$plan.files) { throw 'Invalid deployment journal.' }
    $entries = @($plan.files)
    $seen = @{}
    foreach ($item in $entries) {
        if ($item.name -isnot [string] -or $item.name -notin $BsiFiles -or $seen.ContainsKey($item.name) -or
            $item.before -isnot [string] -or $item.after -isnot [string] -or $item.before -eq $item.after -or
            $item.before -notmatch '^(-|[A-Fa-f0-9]{64})$' -or $item.after -notmatch '^(-|[A-Fa-f0-9]{64})$') {
            throw 'Invalid deployment entry.'
        }
        $seen[$item.name] = $true
    }
    [array]::Reverse($entries)
    foreach ($item in $entries) {
        $path = Join-Path $Target $item.name
        $old = Join-Path $pending ('old-' + $item.name)
        $fresh = Join-Path $pending ('new-' + $item.name)
        # An untouched or already restored entry needs no I/O, including a locked file.
        if (-not [IO.File]::Exists($old) -and ($item.before -ne '-' -or [IO.File]::Exists($fresh))) { continue }
        if ($item.before -ne '-' -and (Get-BsiFileDigest $old) -ne $item.before) { throw "Bad rollback file: $old" }
        $current = Get-BsiFileDigest $path
        if ($current -ne '-') {
            if ($current -ne $item.after) { throw "Concurrent change. Preserved $path and $pending" }
            [IO.File]::Move($path, $fresh)
        }
        if ($item.before -ne '-') { [IO.File]::Move($old, $path) }
    }
    Complete-BsiTransaction $Target $pending
    Write-Host '[deployment] Previous state restored.'
}

function Invoke-BsiDeployment([string]$Target, [scriptblock]$Action) {
    # An exclusive, auto-deleted lock also covers validation, backups and interrupted installs.
    $lock = [IO.FileStream]::new((Join-Path $Target '.BSIDualSense.lock'), [IO.FileMode]::CreateNew,
        [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 1, [IO.FileOptions]::DeleteOnClose)
    try {
        Undo-BsiTransaction $Target
        $initial = Get-BsiDeploymentSnapshot $Target
        & $Action $initial
    } finally {
        $lock.Dispose()
    }
}

function Write-BsiDeployment([string]$Target, [System.Collections.IDictionary]$Changes,
                             [hashtable]$Initial, [hashtable]$Expected = @{}) {
    $staging = Join-Path $Target ('.BSIDualSense.stage.' + [Guid]::NewGuid().ToString('N'))
    $pending = Join-Path $Target '.BSIDualSense.pending'
    [void][IO.Directory]::CreateDirectory($staging)
    try {
        $entries = foreach ($name in $Changes.Keys) {
            if ($name -notin $BsiFiles) { throw "Unknown deployment file: $name" }
            $fresh = Join-Path $staging ('new-' + $name)
            $source = $Changes[$name]
            if ($null -ne $source) {
                if ($name -eq $BsiReceiptName) {
                    [IO.File]::WriteAllText($fresh, $source)
                } else {
                    [IO.File]::Copy($source, $fresh, $false)
                }
            }
            $before = $Initial[$name]
            $after = Get-BsiFileDigest $fresh
            if ($Expected.ContainsKey($name) -and $Expected[$name] -ne $after) {
                throw "Staged file changed or mismatched: $name."
            }
            if ($before -ne $after) { @{name=$name; before=$before; after=$after} }
        }
        # Backups can take time. Do not silently adopt changes made since validation.
        foreach ($name in $BsiFiles) {
            if ((Get-BsiFileDigest (Join-Path $Target $name)) -ne $Initial[$name]) {
                throw "Concurrent change during deployment: $name"
            }
        }
        foreach ($item in $entries) {
            if ($item.name -eq 'xinput1_3.dll.bak' -and $item.after -ne '-' -and
                $item.after -ne $Initial['xinput1_3.dll']) { throw 'Unexpected proxy backup contents.' }
            if ($item.name -eq 'xinput1_3.dll' -and $Changes[$item.name] -eq (Join-Path $Target 'xinput1_3.dll.bak') -and
                $item.after -ne $Initial['xinput1_3.dll.bak']) { throw 'Backup changed during restore.' }
        }
        if (!$entries) { return }
        $json = @{format='BSI-transaction-1'; files=@($entries)} | ConvertTo-Json -Depth 4
        [IO.File]::WriteAllText((Join-Path $staging 'plan.json'), $json)
        [IO.Directory]::Move($staging, $pending)
        try {
            foreach ($item in $entries) {
                $path = Join-Path $Target $item.name
                if ((Get-BsiFileDigest $path) -ne $item.before) { throw "Concurrent change: $path" }
                if ($item.before -ne '-') { [IO.File]::Move($path, (Join-Path $pending ('old-' + $item.name))) }
                if ($item.after -ne '-') {
                    $copy = Join-Path $pending ('new-' + $item.name)
                    if ((Get-BsiFileDigest $copy) -ne $item.after) { throw "Staged file changed: $copy" }
                    [IO.File]::Move($copy, $path)
                }
            }
            Complete-BsiTransaction $Target $pending
        } catch {
            Undo-BsiTransaction $Target
            throw
        }
    } finally {
        if ([IO.Directory]::Exists($staging)) { Complete-BsiTransaction $Target $staging }
    }
}
