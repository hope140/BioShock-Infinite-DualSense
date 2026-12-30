<#
.SYNOPSIS
    Aggregate only structured SourceProof records from explicitly named local
    log files. No game, controller, raw input, device IDs or network access.
.DESCRIPTION
    Counts are evidence records after rate limiting, not haptic output counts.
    File and world indices are local to an individual capture.
#>
[CmdletBinding(DefaultParameterSetName='Read')]
param(
    [Parameter(Mandatory,ParameterSetName='Read')][string[]]$Path,
    [Parameter(Mandatory,ParameterSetName='Self')][switch]$SelfTest
)
$ErrorActionPreference = 'Stop'

function Read-BsiEvidence([System.Collections.IEnumerable]$Lines, [int]$Capture) {
    $pattern = 'SourceProof: ms=(\d+) world=(\d+) family=(unknown|main|dlc2|dlcc) topic=(session|menu|wave|sample|support|wind|rain) state=([a-z-]+) owner=([a-z-]+) reason=([a-z-]+) data=(-?\d+(?:,-?\d+){5})$'
    $rows = @{}
    $lost = 0L
    $lineNumber = 0
    foreach ($line in $Lines) {
        $lineNumber++
        if ($line -cmatch 'ProofDrops: records=(\d+)$') {
            $lost += [long]$Matches[1]
            continue
        }
        if (!$line.Contains('SourceProof:')) { continue }
        if ($line -cnotmatch $pattern) { throw "Invalid SourceProof record in capture $Capture line $lineNumber." }
        $time = [uint64]$Matches[1]
        $world = [uint32]$Matches[2]
        $key = $Matches[2..7] -join '/'
        if (!$rows.ContainsKey($key)) {
            $rows[$key] = [pscustomobject]@{
                Capture=$Capture; World=$world; Family=$Matches[3]; Topic=$Matches[4]
                State=$Matches[5]; Owner=$Matches[6]; Reason=$Matches[7]
                Records=0; FirstMs=$time; LastMs=$time; LastValues=''; CaptureDrops=0L
            }
        }
        $row = $rows[$key]
        $row.Records++
        if ($time -lt $row.FirstMs) { $row.FirstMs = $time }
        if ($time -ge $row.LastMs) { $row.LastMs = $time; $row.LastValues = $Matches[8] }
    }
    if (!$rows.Count) { throw "No SourceProof records in capture $Capture. Check diagnostics and log level." }
    foreach ($row in $rows.Values) { $row.CaptureDrops = $lost }
    $rows.Values | Sort-Object World,Family,FirstMs,Topic,State
}

if ($SelfTest) {
    $item = 'SourceProof: ms=225 world=7 family=main topic=menu state=unchanged owner=player reason=ready data=1,-1,1,0,0,0'
    $lines = @('unrelated', $item, $item.Replace('225','230'), $item.Replace('main','dlcc'),
        $item.Replace('world=7','world=8'), 'ProofDrops: records=2')
    $check = @(Read-BsiEvidence $lines 1)
    $main = @($check | Where-Object { $_.Family -eq 'main' -and $_.World -eq 7 })
    if ($check.Count -ne 3 -or $main.Count -ne 1 -or $main[0].Records -ne 2 -or
        $main[0].FirstMs -ne 225 -or $main[0].LastMs -ne 230 -or $main[0].CaptureDrops -ne 2) {
        throw 'SourceProof grouping failed.'
    }
    foreach ($invalid in @('unrelated','SourceProof: truncated', $item.Replace('1,-1','1'))) {
        $rejected = $false
        try { Read-BsiEvidence @($invalid) 2 | Out-Null } catch { $rejected = $true }
        if (!$rejected) { throw 'Invalid capture accepted.' }
    }
    Write-Output '[PASS] SourceProof grouping, time range, drops, malformed and empty captures.'
    return
}
$number = 0
foreach ($file in $Path) {
    $resolved = (Resolve-Path -LiteralPath $file).ProviderPath
    $number++
    Read-BsiEvidence ([IO.File]::ReadLines($resolved)) $number
}
