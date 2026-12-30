# Exercise the installer against a disposable Steam library, without a game or controller.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build'
$currentVersion = [IO.File]::ReadAllText((Join-Path $root 'VERSION')).Trim()
$testDir = Join-Path $build ("deployment test " + [Guid]::NewGuid().ToString('N'))
$testScripts = Join-Path $testDir 'scripts'
$testBuild = Join-Path $testDir 'build'
$library = Join-Path $testDir ("Sample [A] O'Brien " + [char]0x6D4B + [char]0x8BD5)
$game = Join-Path $library 'steamapps\common\BioShock Infinite\Binaries\Win32'
$testSteam = Join-Path $testDir 'Steam'
$remote = Join-Path $testSteam 'userdata\123\8870\remote'
$testDocs = Join-Path $testDir 'Documents'
$proxy = Join-Path $game 'xinput1_3.dll'
$ini = Join-Path $game 'bsi_dualsense.ini'

function Assert-BsiDeployment([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
}

function Clear-BsiTestDirectory {
    if (![IO.Directory]::Exists($testDir)) { return }
    $resolved = (Resolve-Path -LiteralPath $testDir).ProviderPath
    if ((Split-Path -Parent $resolved) -eq (Resolve-Path -LiteralPath $build).ProviderPath -and
        (Split-Path -Leaf $resolved) -match '^deployment test [0-9a-f]{32}$') {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}

trap { Clear-BsiTestDirectory; throw }

if (-not (Test-Path -LiteralPath (Join-Path $build 'xinput1_3.dll'))) {
    throw 'Run scripts\build.ps1 before the deployment test.'
}
foreach ($folder in $testScripts,$testBuild,$game,$remote,$testDocs,(Join-Path $testSteam 'steamapps')) {
    [void][IO.Directory]::CreateDirectory($folder)
}
foreach ($file in 'deployment.ps1','install.ps1','toggle.ps1','uninstall.ps1','rollback.ps1','launch.ps1','steam_paths.ps1') {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination $testScripts
}
Copy-Item -LiteralPath (Join-Path $root 'config') -Destination $testDir -Recurse
Copy-Item -LiteralPath (Join-Path $build 'xinput1_3.dll') -Destination $testBuild
$receipt = Join-Path $game '.BSIDualSense.install.json'
$core = Join-Path $game 'BSIDualSense.dll'
$watchdog = Join-Path $game 'BSIDualSenseWatchdog.exe'
$previous = Join-Path $game '.BSIDualSense.previous.BSIDualSense.dll.bin'
$sumFile = Join-Path $testDir 'SHA256SUMS.txt'

function Set-BsiTestPackage([string]$Version) {
    # Use the current binaries for their own version. Never load them in this fixture.
    if ($Version -eq [IO.File]::ReadAllText((Join-Path $root 'VERSION')).Trim()) {
        foreach ($name in 'BSIDualSense.dll','BSIDualSenseWatchdog.exe') {
            [IO.File]::Copy((Join-Path $build $name), (Join-Path $testBuild $name), $true)
        }
        [IO.File]::WriteAllText((Join-Path $testDir 'VERSION'), $Version)
        return
    }
    # Other releases use non-executable placeholders with the identifying strings read by the installer.
    [IO.File]::WriteAllText((Join-Path $testDir 'VERSION'), $Version)
    foreach ($name in 'BSIDualSense.dll','BSIDualSenseWatchdog.exe') {
        $header = [byte[]]::new(96)
        $header[0] = 77; $header[1] = 90; $header[60] = 64
        $header[64] = 80; $header[65] = 69; $header[68] = 76; $header[69] = 1
        $identity = if ($name -eq 'BSIDualSense.dll') {
            "BSI-DualSense v$Version starting Host build VERIFIED"
        } else {
            "bsi-dualsense DSX-UDP test watchdog $Version"
        }
        [IO.File]::WriteAllBytes((Join-Path $testBuild $name), $header + [Text.Encoding]::ASCII.GetBytes($identity))
    }
}

function Write-BsiTestManifest {
    $lines = foreach ($file in 'build/xinput1_3.dll','build/BSIDualSenseWatchdog.exe','build/BSIDualSense.dll',
                               'VERSION','config/bsi_dualsense.ini') {
        $digest = (Get-FileHash -LiteralPath (Join-Path $testDir $file)).Hash
        "$digest  $file"
    }
    [IO.File]::WriteAllLines($sumFile, [string[]]$lines, [Text.UTF8Encoding]::new($false))
}

function Assert-BsiRejected([scriptblock]$Action, [string]$Reason) {
    $failed = $false
    try { & $Action } catch {
        if ($_.Exception.Message -notlike "*$Reason*") { throw }
        $failed = $true
    }
    Assert-BsiDeployment $failed "Expected rejection: $Reason"
}

Set-BsiTestPackage $currentVersion

# Override OS-facing functions only in the test copy. Any launch attempt must fail the test.
$helper = Join-Path $testScripts 'steam_paths.ps1'
# Do not fall back to the machine's real library paths in the disposable copy.
$text = [IO.File]::ReadAllText($helper).Replace("@('D:\SteamLibrary','E:\SteamLibrary','F:\SteamLibrary')",'@()')
[IO.File]::WriteAllText($helper, $text, [Text.UTF8Encoding]::new($true))
@(
    ''
    'function Get-Process { param($Name,$ErrorAction) return $null }'
    'function Get-BsiSteamRoots { return $testSteam }'
    'function Get-BsiUserConfigDirectory { return $testDocs }'
    'function Start-Process { throw "Deployment should not start a program" }'
) | Add-Content -LiteralPath $helper -Encoding ASCII
. $helper
$vdf = '"path" "' + $library.Replace('\','\\') + '"'
[IO.File]::WriteAllText((Join-Path $testSteam 'steamapps\libraryfolders.vdf'), $vdf)
[IO.File]::WriteAllText((Join-Path $remote 'profile.bin'), 'stub profile')
[IO.File]::WriteAllText((Join-Path $testDocs 'XEngine.ini'), 'stub config')
[IO.File]::WriteAllText((Join-Path $game 'BioShockInfinite.exe'), 'stub host')
[IO.File]::WriteAllText((Join-Path $game 'dinput8.dll'), 'untouched')
[IO.File]::WriteAllText($proxy, 'other proxy')
$install = Join-Path $testScripts 'install.ps1'
$uninstall = Join-Path $testScripts 'uninstall.ps1'
$rollback = Join-Path $testScripts 'rollback.ps1'
$launch = Join-Path $testScripts 'launch.ps1'

Assert-BsiDeployment ((Resolve-BsiGameBinDir) -eq $game) 'Steam VDF lookup failed'
$rejected = $false
try { Resolve-BsiGameBinDir -Hint $testDocs | Out-Null } catch { $rejected = $true }
Assert-BsiDeployment $rejected 'Invalid override was accepted'

& $install -GameBinDir $game
Assert-BsiDeployment (Test-BsiProxy $proxy) 'Missing BSI proxy'
Assert-BsiDeployment ([IO.File]::ReadAllText("$proxy.bak") -eq 'other proxy') 'Previous proxy not backed up'
$backup = Get-ChildItem -LiteralPath (Join-Path $testDir 'backups') -Directory | Select-Object -First 1
Assert-BsiDeployment (Test-Path -LiteralPath (Join-Path $backup.FullName 'XGame_Config\XEngine.ini')) 'Game config backup missing'
Assert-BsiDeployment (Test-Path -LiteralPath (Join-Path $backup.FullName 'SteamUser_123_8870_remote\profile.bin')) 'Profile backup missing'
& (Join-Path $testScripts 'toggle.ps1') -GameBinDir $game
Assert-BsiDeployment ([IO.File]::ReadAllText($ini) -match '(?m)^enabled = 0\s*$') 'Toggle failed'
$modified = (Get-FileHash -LiteralPath $ini).Hash
& $install -GameBinDir $game -PreserveConfig
Assert-BsiDeployment ((Get-FileHash -LiteralPath $ini).Hash -eq $modified) 'Update changed user config'
& $uninstall -GameBinDir $game
& $uninstall -GameBinDir $game
Assert-BsiDeployment ([IO.File]::ReadAllText($proxy) -eq 'other proxy') 'Uninstall lost the previous proxy'
foreach ($name in 'BSIDualSense.dll','BSIDualSenseWatchdog.exe','bsi_dualsense.ini','xinput1_3.dll.bak') {
    Assert-BsiDeployment (-not (Test-Path -LiteralPath (Join-Path $game $name))) "Uninstall left $name"
}
Assert-BsiDeployment ([IO.File]::ReadAllText((Join-Path $game 'BioShockInfinite.exe')) -eq 'stub host') 'Host modified'
Assert-BsiDeployment ([IO.File]::ReadAllText((Join-Path $game 'dinput8.dll')) -eq 'untouched') 'dinput8.dll modified'

[IO.File]::WriteAllText("$proxy.bak", 'earlier backup')
$rejected = $false
try { & $install -GameBinDir $game } catch { $rejected = $_.Exception.Message -like '*conflict*' }
Assert-BsiDeployment ($rejected -and [IO.File]::ReadAllText($proxy) -eq 'other proxy') 'Proxy conflict not protected'

# An unrelated backup from a previous installation must not be activated.
[IO.File]::Move($proxy, "$proxy.other")
& $install -GameBinDir $game
& $uninstall -GameBinDir $game
Assert-BsiDeployment (-not [IO.File]::Exists($proxy)) 'Orphan backup became the active proxy'
Assert-BsiDeployment ([IO.File]::ReadAllText("$proxy.bak") -eq 'earlier backup') 'Orphan backup was modified'
[IO.File]::Move("$proxy.bak", "$proxy.orphan")
[IO.File]::Move("$proxy.other", $proxy)

# Lock the last install step after staging is possible. The original proxy and INI must survive.
[IO.File]::WriteAllText($ini, "enabled = 0`r`nenabled = yes # final`r`n")
& (Join-Path $testScripts 'toggle.ps1') -GameBinDir $game
Assert-BsiDeployment ([IO.File]::ReadAllText($ini).Contains('enabled = 0 # final')) 'Duplicate enabled toggle failed'
$original = (Get-FileHash -LiteralPath $ini).Hash
$lock = [IO.File]::Open($proxy, 'Open', 'Read', 'Read')
$rejected = $false
try { & $install -GameBinDir $game } catch { $rejected = $true } finally { $lock.Dispose() }
Assert-BsiDeployment ($rejected -and [IO.File]::ReadAllText($proxy) -eq 'other proxy') 'Locked proxy bypassed'
Assert-BsiDeployment ((Get-FileHash -LiteralPath $ini).Hash -eq $original) 'Install failure lost INI'
foreach ($file in 'BSIDualSense.dll','BSIDualSenseWatchdog.exe','xinput1_3.dll.bak','.BSIDualSense.install.json','.BSIDualSense.pending') {
    Assert-BsiDeployment (-not (Test-Path -LiteralPath (Join-Path $game $file))) "Failed installation left $file"
}
& $install -GameBinDir $game -PreserveConfig
[IO.File]::WriteAllText("$proxy.bak", 'unrelated replacement')
$rejected = $false
try { & $uninstall -GameBinDir $game } catch { $rejected = $true }
Assert-BsiDeployment ($rejected -and (Test-BsiProxy $proxy)) 'Replaced backup was accepted'
[IO.File]::WriteAllText("$proxy.bak", 'other proxy')
$lock = [IO.File]::Open($ini, 'Open', 'Read', 'Read')
$rejected = $false
try { & $uninstall -GameBinDir $game } catch { $rejected = $true } finally { $lock.Dispose() }
Assert-BsiDeployment ($rejected -and (Test-BsiProxy $proxy)) 'Failed uninstall lost active proxy'
Assert-BsiDeployment ([IO.File]::ReadAllText("$proxy.bak") -eq 'other proxy') 'Failed uninstall lost backup'
Assert-BsiDeployment ([IO.File]::Exists((Join-Path $game 'BSIDualSense.dll'))) 'Failed uninstall lost core'
& $uninstall -GameBinDir $game
Assert-BsiDeployment ([IO.File]::ReadAllText($proxy) -eq 'other proxy') 'Uninstall retry failed'

# Simulate a terminated installer between moves. Next invocation rolls back first.
$journal = Join-Path $game '.BSIDualSense.pending'
[void][IO.Directory]::CreateDirectory($journal)
$before = (Get-FileHash -LiteralPath $proxy).Hash
[IO.File]::Move($proxy, (Join-Path $journal 'old-xinput1_3.dll'))
[IO.File]::WriteAllText($proxy, 'interrupted copy')
$entry = @{name='xinput1_3.dll'; before=$before; after=(Get-FileHash -LiteralPath $proxy).Hash}
[IO.File]::WriteAllText((Join-Path $journal 'plan.json'), (@{format='BSI-transaction-1'; files=@($entry)} | ConvertTo-Json -Depth 4))
$rejected = $false
try { & (Join-Path $testScripts 'toggle.ps1') -GameBinDir $game } catch { $rejected = $_.Exception.Message -like '*interrupted*' }
Assert-BsiDeployment $rejected 'Toggle allowed during a pending deployment'
& $uninstall -GameBinDir $game
Assert-BsiDeployment ([IO.File]::ReadAllText($proxy) -eq 'other proxy') 'Pending transaction not restored'
Assert-BsiDeployment (-not [IO.Directory]::Exists($journal)) 'Rollback journal left behind'

# Batch launch never claims a foreign proxy. Application starts are banned by the fixture.
Assert-BsiRejected { & $launch -GameBinDir $game -NoDsx } 'Another XInput proxy'
Assert-BsiRejected { & $install -GameBinDir $game -NoProxyTakeover } 'Automatic deployment stopped'
Assert-BsiDeployment ([IO.File]::ReadAllText($proxy) -eq 'other proxy') 'Launch replaced a foreign proxy'
[IO.File]::WriteAllText($core, 'unrelated component')
Assert-BsiRejected { & $install -GameBinDir $game } 'unowned component'
Assert-BsiRejected { & $uninstall -GameBinDir $game } 'unowned component'
Assert-BsiDeployment ([IO.File]::ReadAllText($core) -eq 'unrelated component') 'Unclaimed file deleted'
[IO.File]::Move($core, "$core.other")

# Simulate a standalone release. Stale or changed payloads must fail before touching the game.
Set-BsiTestPackage '0.9.1'
[IO.File]::WriteAllText((Join-Path $testScripts 'verify.ps1'), 'throw "Do not execute the manifest helper"')
Assert-BsiRejected { & $install -GameBinDir $game } 'Missing release checksums'
Write-BsiTestManifest
[IO.File]::AppendAllText((Join-Path $testBuild 'BSIDualSense.dll'), 'changed')
Assert-BsiRejected { & $install -GameBinDir $game } 'checksum mismatch'
Set-BsiTestPackage '0.9.1'
[IO.File]::WriteAllText((Join-Path $testDir 'VERSION'), $currentVersion)
Assert-BsiRejected { & $install -GameBinDir $game } 'mismatched'
Set-BsiTestPackage '0.9.1'
& $install -GameBinDir $game -PreserveConfig
$info = [IO.File]::ReadAllText($receipt) | ConvertFrom-Json
Assert-BsiDeployment ($info.format -eq 'BSIDualSense-2' -and $info.version -eq '0.9.1') 'Missing version receipt'
Assert-BsiDeployment ($info.files.'BSIDualSense.dll' -eq (Get-FileHash -LiteralPath $core).Hash) 'Bad digest'
Assert-BsiRejected { & $rollback -GameBinDir $game } 'No verified previous installation'
& $launch -GameBinDir $game -VerifyOnly
[IO.File]::WriteAllText($ini, 'user customized 0.9.1')
Set-BsiTestPackage '0.9.2'
Write-BsiTestManifest
& $install -GameBinDir $game -PreserveConfig
$oldCore = (Get-FileHash -LiteralPath $core).Hash
$oldWatchdog = (Get-FileHash -LiteralPath $watchdog).Hash
Set-BsiTestPackage $currentVersion
Write-BsiTestManifest
& $install -GameBinDir $game -PreserveConfig
& $install -GameBinDir $game -PreserveConfig
$info = [IO.File]::ReadAllText($receipt) | ConvertFrom-Json
Assert-BsiDeployment ($info.previousVersion -eq '0.9.2' -and $info.version -eq $currentVersion) 'Previous version lost'
Assert-BsiDeployment ((Get-FileHash -LiteralPath $previous).Hash -eq $oldCore) 'Wrong rollback payload'
Assert-BsiDeployment ([IO.File]::ReadAllText($ini) -eq 'user customized 0.9.1') 'Upgrade changed user tuning'

# A missing component can be repaired. A different one cannot be replaced silently.
[IO.File]::Move($watchdog, "$watchdog.missing")
Assert-BsiRejected { & $launch -GameBinDir $game -VerifyOnly } 'incomplete'
& $install -GameBinDir $game -PreserveConfig
Assert-BsiDeployment ((Get-FileHash -LiteralPath $previous).Hash -eq $oldCore) 'Repair displaced previous release'
$activeBytes = [IO.File]::ReadAllBytes($core)
[IO.File]::AppendAllText($core, 'modified')
Assert-BsiRejected { & $launch -GameBinDir $game -VerifyOnly } 'Changed or unowned'
Assert-BsiRejected { & $install -GameBinDir $game } 'Changed or unowned'
Assert-BsiRejected { & $rollback -GameBinDir $game } 'Changed or unowned'
Assert-BsiRejected { & $uninstall -GameBinDir $game } 'Changed or unowned'
[IO.File]::WriteAllBytes($core, $activeBytes)
$saved = [IO.File]::ReadAllBytes($previous)
[IO.File]::AppendAllText($previous, 'modified')
Assert-BsiRejected { & $rollback -GameBinDir $game } 'changed rollback file'
[IO.File]::WriteAllBytes($previous, $saved)
[IO.File]::WriteAllText($ini, 'user customized 1.5')

# Lock the active core after the rollback copies were staged. Restoring the
# interrupted transaction must also restore the rollback point and receipt.
$receiptHash = (Get-FileHash -LiteralPath $receipt).Hash
$lock = [IO.File]::Open($core, 'Open', 'Read', 'Read')
$rejected = $false
try { & $rollback -GameBinDir $game } catch { $rejected = $true } finally { $lock.Dispose() }
Assert-BsiDeployment ($rejected -and (Get-FileHash -LiteralPath $receipt).Hash -eq $receiptHash) 'Rollback was not atomic'
Assert-BsiDeployment ((Get-FileHash -LiteralPath $previous).Hash -eq $oldCore) 'Failed rollback lost snapshot'
& $rollback -GameBinDir $game
& $launch -GameBinDir $game -VerifyOnly
$info = [IO.File]::ReadAllText($receipt) | ConvertFrom-Json
Assert-BsiDeployment ($info.version -eq '0.9.2' -and !$info.previousVersion) 'Wrong version after rollback'
Assert-BsiDeployment ((Get-FileHash -LiteralPath $core).Hash -eq $oldCore) 'Rollback restored wrong core'
Assert-BsiDeployment ((Get-FileHash -LiteralPath $watchdog).Hash -eq $oldWatchdog) 'Wrong watchdog after rollback'
Assert-BsiDeployment ([IO.File]::ReadAllText($ini) -eq 'user customized 1.5') 'Rollback changed user tuning'
Assert-BsiDeployment ([IO.File]::ReadAllText("$proxy.bak") -eq 'other proxy') 'Rollback lost foreign backup'
Assert-BsiRejected { & $rollback -GameBinDir $game } 'No verified previous installation'
& $install -GameBinDir $game -PreserveConfig
[IO.File]::Move($ini, "$ini.missing")
& $rollback -GameBinDir $game
Assert-BsiDeployment ([IO.File]::ReadAllText($ini) -eq 'user customized 1.5') 'Previous INI not restored when absent'

# A v1 receipt can authorize only the original third-party backup. A completely
# unrecorded legacy BSI proxy must never pick up a pre-existing backup.
$oldReceipt = @{format='BSIDualSense-1'; backup=$info.backup} | ConvertTo-Json
[IO.File]::WriteAllText($receipt, $oldReceipt)
& $install -GameBinDir $game -PreserveConfig
$info = [IO.File]::ReadAllText($receipt) | ConvertFrom-Json
Assert-BsiDeployment ($info.previousVersion -eq 'legacy') 'Legacy v1 receipt was not adopted'
& $uninstall -GameBinDir $game
Assert-BsiDeployment ([IO.File]::ReadAllText($proxy) -eq 'other proxy') 'Legacy backup not restored'
Assert-BsiDeployment (-not [IO.File]::Exists($previous)) 'Uninstall left a rollback file'
[IO.File]::Move($proxy, "$proxy.bak")
Set-BsiTestPackage '1.2.0'
foreach ($file in 'xinput1_3.dll','BSIDualSense.dll','BSIDualSenseWatchdog.exe') {
    [IO.File]::Copy((Join-Path $testBuild $file), (Join-Path $game $file))
}
$legacyCore = (Get-FileHash -LiteralPath $core).Hash
[IO.File]::WriteAllText($ini, 'legacy tuning')
Set-BsiTestPackage $currentVersion
& $install -GameBinDir $game -PreserveConfig
& $rollback -GameBinDir $game
Assert-BsiDeployment ((Get-FileHash -LiteralPath $core).Hash -eq $legacyCore) 'Legacy payload not restored'
Assert-BsiDeployment ([IO.File]::ReadAllText($ini) -eq 'legacy tuning') 'Legacy tuning lost'
& $uninstall -GameBinDir $game
Assert-BsiDeployment (![IO.File]::Exists($proxy) -and [IO.File]::ReadAllText("$proxy.bak") -eq 'other proxy') 'Legacy orphan backup was claimed'
Assert-BsiDeployment ([IO.File]::ReadAllText((Join-Path $game 'BioShockInfinite.exe')) -eq 'stub host') 'Host modified'
Assert-BsiDeployment ([IO.File]::ReadAllText((Join-Path $game 'dinput8.dll')) -eq 'untouched') 'dinput8.dll modified'

Clear-BsiTestDirectory
Write-Host '[PASS] Deployment, special paths, retained tuning, conflicts, checksums, recovery and version rollback.'
