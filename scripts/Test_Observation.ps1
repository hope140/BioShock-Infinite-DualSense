# Validate and summarize observer CSVs. Offline only. No game, device or SDK required.
[CmdletBinding()]
param([Parameter(Mandatory)][string[]]$Path)

$ErrorActionPreference = 'Stop'
foreach ($trace in $Path) {
    $rows = @(Import-Csv -LiteralPath $trace)
    if (!$rows.Count -or ($rows[0].PSObject.Properties.Name -join ',') -ne 'us,event,a,b,c,d,x,y,z,label') {
        throw 'Expected an observer trace with a microsecond event timeline.'
    }
    $byEvent = @{}
    foreach ($r in $rows) {
        if ($r.us -notmatch '^\d+$' -or !$r.event -or $null -eq $r.label) { throw 'Incomplete event record.' }
        if (!$byEvent.ContainsKey($r.event)) {
            $byEvent[$r.event] = [Collections.Generic.List[object]]::new()
        }
        $byEvent[$r.event].Add($r)
    }
    $attached = @($byEvent.attach | Where-Object { $_.a -eq '0' } | Select-Object -ExpandProperty label -Unique)
    if ($byEvent.ready.Count -ne 1 -or $byEvent.ready[0].a -ne '0' -or $attached.Count -ne 15 -or
        !$byEvent.counts.Count) { throw 'Observer not ready, or at least one event source was unavailable.' }

    # A paired action is evidence of one playback instance, not necessarily a stop.
    $playing = @{}
    foreach ($r in $byEvent.post) { if ($r.c -ne '0') { $playing[$r.c] = $r } }
    $linked = 0
    foreach ($r in $byEvent.action) {
        $source = $playing[$r.c]
        if ($source -and $source.a -eq $r.a -and $source.b -eq $r.b -and [long]$source.us -le [long]$r.us) { $linked++ }
    }

    $hasIndex = $byEvent.indexAvailable.Count -gt 0 -and $byEvent.indexAvailable[0].a -eq '1'
    $moves = foreach ($r in $byEvent.OnListChangedCallbackFromFlash) {
        if ($hasIndex -and [double]$r.x -ge 0 -and [double]$r.y -ge 0 -and [double]$r.x -ne [double]$r.y) {
            "$([int][double]$r.x)>$([int][double]$r.y)"
        }
    }
    # XCore.EFootStepType. A launch/landing pair is not two walking steps.
    $launches = @($byEvent.foot | Where-Object { $_.a -in '1','9' })
    $landings = @($byEvent.foot | Where-Object { $_.a -in '2','10' })
    $steps = @($byEvent.foot | Where-Object { $_.a -in '0','3','4','5','6','7','8' })
    # Static resource associations only. Counts are not proof of exposure
    # to wind or rail motion. Never interpret a missing sample as zero wind.
    $wind = @($byEvent.rtpc | Where-Object {
        $_.a -in '2084992206','2252768280','2013850633','2068227505','4244623852'
    })
    $rail = @($byEvent.rtpc | Where-Object { $_.a -eq '228912521' })
    $water = @($byEvent.switch | Where-Object {
        $_.a -in '927898722','1988162719' -and $_.b -eq '2654748154'
    })
    [pscustomobject]@{
        File = Split-Path -Leaf $trace
        LastRecordedSeconds = [math]::Round(([long]$rows[-1].us / 1000000), 3)
        ReportedDrops = [int]$byEvent.counts[-1].c
        IndexAvailable = $hasIndex
        ListCallbacks = $byEvent.OnListChangedCallbackFromFlash.Count
        ValidMoves = if ($hasIndex) { $moves -join ' ' } else { 'n/a' }
        Selections = $byEvent.selection.Count
        LocalFootEvents = $byEvent.foot.Count
        GroundSteps = $steps.Count
        Launches = $launches.Count
        Landings = $landings.Count
        WaterSwitches = $water.Count
        WindSamples = $wind.Count
        RailThrottleSamples = $rail.Count
        Posts = $byEvent.post.Count
        LinkedActions = $linked
        Actions = $byEvent.action.Count
        StopPlaying = $byEvent.stop.Count
        RumbleNonzero = $byEvent.rumble.Count
        PositionSamples = $byEvent.pos.Count
        ListenerVectors = $byEvent.listener3.Count
        CameraSamples = $byEvent.camera.Count
    }
}
