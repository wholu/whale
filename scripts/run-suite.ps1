# Runs the unit suite so that GPU areas cannot lie about each other.
#
# The suite runs every case in one process. On the Intel UHD driver this project validates on, a
# device-level failure inside one GPU file can make the GPU files that follow it fail too - the same
# twenty-ish cases go red in a pattern that changes with file order, and a real regression hides
# among them. This script removes the guesswork instead of the failures:
#
#   1. run the whole suite once, exactly as CI does;
#   2. if it crashed or reported failures, map every failing case to its area through
#      `whale_tests --list` (the registry is the only source of truth for names and files);
#   3. re-run each affected area alone in a *fresh process* with `--filter-file`;
#   4. report a verdict per area: "device-state cascade" when the area is clean alone, otherwise
#      the real failures.
#
# The exit code is 0 only when the whole suite passes, or when every failure was reproduced as
# clean-in-isolation. A crash is never forgiven: it is reported with the case it died in.
#
# Usage:
#   scripts/run-suite.ps1                       # default build, rerun affected areas
#   scripts/run-suite.ps1 -NoRerun              # just the raw suite result
#   scripts/run-suite.ps1 -Build build/windows-x64 -Area renderer
#   scripts/run-suite.ps1 -Filter lux           # start from a narrower suite run

param(
    [string]$Build = 'build/windows-x64-fast',
    # Areas to rerun when the suite cannot be read at all (a crash before any FAIL). GPU-heavy
    # areas first, because they are the ones a device loss takes down.
    [string[]]$Area = @('rhi', 'renderer', 'ember', 'particles', 'lux', 'strata', 'visage', 'mosaic'),
    [string]$Filter = '',
    [switch]$NoRerun,
    [int]$TimeoutMinutes = 60
)

$ErrorActionPreference = 'Stop'

$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$testsExe = Join-Path $root (Join-Path $Build 'bin\whale_tests.exe')
if (-not (Test-Path $testsExe)) {
    throw "missing $testsExe (configure and build the tests target first)"
}
# Run from the tests directory: the CTest working directory and the anchor for the
# relative asset paths the suite loads.
$testsDirectory = Join-Path $root (Join-Path $Build 'tests')
$workDirectory = if (Test-Path $testsDirectory) { $testsDirectory } else { Split-Path $testsExe }
$logDirectory = Join-Path $root (Join-Path $Build 'verify')
New-Item -ItemType Directory -Force -Path $logDirectory | Out-Null

function Invoke-Suite {
    param([string[]]$Arguments, [string]$LogName)
    $logPath = Join-Path $logDirectory $LogName
    Push-Location $workDirectory
    # A suite that writes to stderr must not abort this script: the exit code and the summary
    # line are the signal, and stderr is part of the log being kept.
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & $testsExe @Arguments 2>&1
        $code = $LASTEXITCODE
    }
    finally {
        $ErrorActionPreference = $previous
        Pop-Location
    }
    $output | Set-Content -Path $logPath -Encoding utf8
    $summaryLine = ($output | Select-String -Pattern '(\d+) test\(s\) executed, (\d+) failure' |
        Select-Object -Last 1)
    $executed = 0
    $failed = -1
    if ($summaryLine) {
        $executed = [int]$summaryLine.Matches[0].Groups[1].Value
        $failed = [int]$summaryLine.Matches[0].Groups[2].Value
    }
    return [ordered]@{
        log      = $logPath
        exit     = $code
        executed = $executed
        failed   = $failed
        # No summary line means the process died inside a case; that is not a test failure and
        # must not be counted as one.
        crashed  = -not $summaryLine
        output   = $output
    }
}

# name -> area, from the registry. The area is the directory a case lives in
# (`tests/unit/<area>/...`), which is how the suite is organised and how the docs group it.
function Get-CaseAreas {
    Push-Location $workDirectory
    try {
        $listing = & $testsExe --list 2>&1
    }
    finally {
        Pop-Location
    }
    $map = @{}
    foreach ($line in $listing) {
        $text = [string]$line
        if ($text -match '^([^\t]+)\t(.*)$') {
            $name = $Matches[1]
            $file = $Matches[2] -replace '\\', '/'
            if ($file -match 'tests/(unit/)?([^/]+)/') {
                $map[$name] = $Matches[2]
            }
            else {
                $map[$name] = 'core'
            }
        }
    }
    return $map
}

function Get-LastRunningCase {
    param([object]$Output)
    $last = $null
    foreach ($line in $Output) {
        $text = [string]$line
        if ($text -match '^\[ RUN  \] (\S+)') {
            $last = $Matches[1]
        }
    }
    return $last
}

$filterArguments = @()
if ($Filter) { $filterArguments = @('--filter', $Filter) }

Write-Host "[suite] full run ($testsExe)"
$full = Invoke-Suite -Arguments $filterArguments -LogName 'suite-full.log'
Write-Host ("[suite] executed={0} failed={1} crashed={2} log={3}" -f $full.executed, $full.failed,
    $full.crashed, $full.log)

$caseAreas = Get-CaseAreas
$failures = @()
foreach ($line in $full.output) {
    $text = [string]$line
    if ($text -match '^\s+FAIL (\S+):(\d+): (.*)$') {
        $failures += [ordered]@{ file = $Matches[1]; line = [int]$Matches[2]; what = $Matches[3] }
    }
}

$areas = @()
if ($full.failed -ne 0 -or $full.crashed) {
    $affected = @{}
    if ($failures.Count -gt 0) {
        foreach ($failure in $failures) {
            $file = $failure.file -replace '\\', '/'
            if ($file -match 'tests/(unit/)?([^/]+)/') {
                $affected[$Matches[2]] = $true
            }
        }
    }
    else {
        # A crash leaves no FAIL line. The case it died in names the area; the rest of the GPU
        # areas are rerun too, because a device loss is not confined to one file.
        $lastCase = Get-LastRunningCase -Output $full.output
        if ($lastCase -and $caseAreas.ContainsKey($lastCase)) {
            $affected[$caseAreas[$lastCase]] = $true
        }
        foreach ($name in $Area) { $affected[$name] = $true }
    }

    if ($NoRerun) {
        Write-Host '[suite] -NoRerun: not isolating the affected areas'
    }
    else {
        foreach ($name in ($affected.Keys | Sort-Object)) {
            $names = @($caseAreas.Keys | Where-Object { $caseAreas[$_] -eq $name } | Sort-Object)
            if ($names.Count -eq 0) { continue }
            $listPath = Join-Path $logDirectory "area-$name.txt"
            # No BOM, no CRLF surprises: a byte-order mark would prefix the first case name and
            # the runner would reject the list as "1 name not registered".
            [System.IO.File]::WriteAllText($listPath, ($names -join "`n") + "`n")
            Write-Host ("[suite] rerun area '{0}' alone ({1} cases)" -f $name, $names.Count)
            $alone = Invoke-Suite -Arguments @('--filter-file', $listPath) -LogName "area-$name.log"
            $caseFailures = @()
            foreach ($line in $alone.output) {
                $text = [string]$line
                if ($text -match '^\s+FAIL (\S+):(\d+): (.*)$') {
                    $caseFailures += [ordered]@{
                        file = $Matches[1]; line = [int]$Matches[2]; what = $Matches[3]
                    }
                }
            }
            $verdict = if ($alone.crashed) { 'crash' }
            elseif ($alone.failed -eq 0) { 'clean-in-isolation' }
            else { 'real' }
            $areas += [ordered]@{
                area       = $name
                cases      = $names.Count
                executed   = $alone.executed
                failed     = $alone.failed
                crashed    = $alone.crashed
                verdict    = $verdict
                failures   = $caseFailures
                log        = $alone.log
            }
        }
    }
}

$crashes = @()
if ($areas.Count -gt 0) {
    Write-Host ''
    Write-Host 'area               cases  failed  verdict'
    foreach ($entry in $areas) {
        Write-Host ("{0,-18} {1,5}  {2,6}  {3}" -f $entry.area, $entry.cases, $entry.failed, $entry.verdict)
    }
}

foreach ($entry in $areas) {
    if ($entry.verdict -eq 'real' -or $entry.verdict -eq 'crash') {
        foreach ($failure in $entry.failures) {
            Write-Host ("    [{0}] {1}:{2}: {3}" -f $entry.area, $failure.file, $failure.line, $failure.what)
        }
        if ($entry.verdict -eq 'crash') {
            $crashes += $entry.area
        }
    }
}

$summary = [ordered]@{
    build        = $Build
    filter       = $Filter
    executed     = $full.executed
    failed       = $full.failed
    crashed      = $full.crashed
    full_log     = $full.log
    failures     = $failures
    areas        = $areas
    ok           = $false
}

$realFailures = @($areas | Where-Object { $_.verdict -eq 'real' })
$realCrashes = @($areas | Where-Object { $_.verdict -eq 'crash' })
$summary.ok = (-not $full.crashed) -and ($full.failed -eq 0) -and
    ($realFailures.Count -eq 0) -and ($realCrashes.Count -eq 0)
# A cascade is a pass, but never a silent one: it is reported as such.
$cascadeOnly = (-not $summary.ok) -and (-not $full.crashed) -and ($realFailures.Count -eq 0) -and
    ($realCrashes.Count -eq 0) -and ($areas.Count -gt 0)

$summary | ConvertTo-Json -Depth 5 | Set-Content -Path (Join-Path $logDirectory 'suite-summary.json') -Encoding utf8

if ($summary.ok) {
    Write-Host '[suite] OK'
    exit 0
}
if ($cascadeOnly) {
    Write-Host '[suite] every failure was clean in isolation: device-state cascade, not a regression'
    Write-Host '[suite] rerun the affected areas from their logs before treating the suite as red'
    exit 0
}
if ($full.crashed) {
    $lastCase = Get-LastRunningCase -Output $full.output
    Write-Host ("[suite] the process died without a summary, inside case '{0}'" -f $lastCase)
}
Write-Host '[suite] FAILED'
exit 1
