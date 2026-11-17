# Benchmark matrix for quality presets.
#
# Runs whale_pbr --bench at 1280x720 and 1920x1080 for each preset, parses the existing JSON
# summary, writes docs/bench/preset-matrix.json and prints a table. With -Check the run is
# compared against the checked-in baseline and a p95 regression above -ThresholdPercent fails.
#
# Dependency-free PowerShell (5.1+). No modules, no external JSON tools.

[CmdletBinding()]
param(
    [string]$Executable = '',
    [string[]]$Presets = @('low', 'medium', 'high', 'ultra'),
    [string[]]$Resolutions = @('1280x720', '1920x1080'),
    [int]$Frames = 60,
    [int]$Warmup = 10,
    [int]$Runs = 1,
    [string]$OutFile = 'docs/bench/preset-matrix.json',
    [string]$ResultsDir = 'build/bench-matrix',
    [switch]$Check,
    [double]$ThresholdPercent = 15.0,
    [double]$AbsoluteToleranceMs = 2.0
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
if ($Runs -lt 1) { throw "-Runs must be >= 1" }

function Resolve-Executable {
    param([string]$Requested)
    if ($Requested -ne '') {
        $candidate = if ([System.IO.Path]::IsPathRooted($Requested)) {
            $Requested
        } else {
            Join-Path $Root $Requested
        }
        if (Test-Path -LiteralPath $candidate) { return (Resolve-Path -LiteralPath $candidate).Path }
        throw "benchmark executable not found: $candidate"
    }
    $candidates = @(
        'build/windows-x64-release/bin/whale_pbr.exe',
        'build/windows-x64/bin/whale_pbr.exe',
        'build/windows-x64-release/bin/whale_pbr',
        'build/windows-x64/bin/whale_pbr'
    )
    foreach ($relative in $candidates) {
        $candidate = Join-Path $Root $relative
        if (Test-Path -LiteralPath $candidate) { return (Resolve-Path -LiteralPath $candidate).Path }
    }
    throw "whale_pbr not found under build/. Build the sample first or pass -Executable."
}

function Get-Number {
    param($Object, [string]$Name)
    if ($null -eq $Object) { return $null }
    $property = $Object.PSObject.Properties[$Name]
    if ($null -eq $property -or $null -eq $property.Value) { return $null }
    return [double]$property.Value
}

function Invoke-PresetRun {
    param(
        [string]$Exe,
        [string]$Preset,
        [int]$Width,
        [int]$Height,
        [string]$JsonPath
    )
    $arguments = @(
        '--bench',
        '--scene', 'pbr',
        '--preset', $Preset,
        '--width', ([string]$Width),
        '--height', ([string]$Height),
        '--frames', ([string]$Frames),
        '--warmup', ([string]$Warmup),
        '--json', $JsonPath,
        '--no-validation'
    )
    $log = & $Exe @arguments 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) {
        $tail = ($log -split "`r?`n" | Select-Object -Last 25) -join "`n"
        throw "whale_pbr failed for preset '$Preset' at ${Width}x${Height} (exit $LASTEXITCODE):`n$tail"
    }
    if (-not (Test-Path -LiteralPath $JsonPath)) {
        throw "whale_pbr did not write $JsonPath"
    }
    return (Get-Content -LiteralPath $JsonPath -Raw | ConvertFrom-Json)
}

function New-Entry {
    param(
        [string]$Preset,
        [int]$Width,
        [int]$Height,
        $Report
    )
    $summary = $Report.summary
    $cpuP50 = Get-Number $summary.cpu_ms 'p50'
    $cpuP95 = Get-Number $summary.cpu_ms 'p95'
    $gpuP50 = Get-Number $summary.gpu_ms 'p50'
    $gpuP95 = Get-Number $summary.gpu_ms 'p95'
    $gpuFrames = Get-Number $summary 'gpu_frames'
    $gpuValid = $false
    if ($null -ne $gpuFrames -and $gpuFrames -gt 0 -and $null -ne $gpuP95 -and $gpuP95 -gt 0) {
        $gpuValid = $true
    }
    $p95 = if ($gpuValid) { $gpuP95 } else { $cpuP95 }
    $source = if ($gpuValid) { 'gpu' } else { 'cpu' }
    return [ordered]@{
        preset = $Preset
        width = $Width
        height = $Height
        frames = [int]$summary.frames
        warmup_frames = [int]$summary.warmup_frames
        cpu_p50_ms = $cpuP50
        cpu_p95_ms = $cpuP95
        gpu_p50_ms = $gpuP50
        gpu_p95_ms = $gpuP95
        p95_ms = $p95
        p95_source = $source
        gpu_timing = $gpuValid
    }
}

function Get-Median {
    param([double[]]$Values)
    $present = @($Values | Where-Object { $null -ne $_ } | Sort-Object)
    if ($present.Count -eq 0) { return $null }
    $middle = [int][Math]::Floor($present.Count / 2)
    if ($present.Count % 2 -eq 1) { return [double]$present[$middle] }
    return ([double]$present[$middle - 1] + [double]$present[$middle]) / 2.0
}

function Merge-Entries {
    param($RunEntries)
    $first = $RunEntries[0]
    $gpuValid = $true
    foreach ($entry in $RunEntries) {
        if (-not $entry.gpu_timing) { $gpuValid = $false }
    }
    $source = if ($gpuValid) { 'gpu' } else { 'cpu' }
    $gpuP50 = Get-Median @($RunEntries | ForEach-Object { $_.gpu_p50_ms })
    $gpuP95 = Get-Median @($RunEntries | ForEach-Object { $_.gpu_p95_ms })
    $cpuP50 = Get-Median @($RunEntries | ForEach-Object { $_.cpu_p50_ms })
    $cpuP95 = Get-Median @($RunEntries | ForEach-Object { $_.cpu_p95_ms })
    $p95 = if ($gpuValid) { $gpuP95 } else { $cpuP95 }
    return [ordered]@{
        preset = $first.preset
        width = $first.width
        height = $first.height
        frames = $first.frames
        warmup_frames = $first.warmup_frames
        runs = $RunEntries.Count
        cpu_p50_ms = $cpuP50
        cpu_p95_ms = $cpuP95
        gpu_p50_ms = $gpuP50
        gpu_p95_ms = $gpuP95
        p95_ms = $p95
        p95_source = $source
        gpu_timing = $gpuValid
    }
}

function Format-Ms {
    param($Value)
    if ($null -eq $Value) { return '-' }
    return ('{0,8:F2}' -f $Value)
}

function Get-Key {
    param($Entry)
    return ('{0}@{1}x{2}' -f $Entry.preset, $Entry.width, $Entry.height)
}

$exe = Resolve-Executable -Requested $Executable
$resultsPath = if ([System.IO.Path]::IsPathRooted($ResultsDir)) { $ResultsDir } else { Join-Path $Root $ResultsDir }
New-Item -ItemType Directory -Force -Path $resultsPath | Out-Null

$entries = New-Object System.Collections.Generic.List[object]
$metadata = $null

foreach ($preset in $Presets) {
    foreach ($resolution in $Resolutions) {
        $parts = $resolution -split 'x'
        if ($parts.Count -ne 2) { throw "resolution must be WIDTHxHEIGHT: $resolution" }
        $width = [int]$parts[0]
        $height = [int]$parts[1]
        Write-Host ("running {0,-7} {1}x{2} ..." -f $preset, $width, $height)
        $runEntries = New-Object System.Collections.Generic.List[object]
        for ($run = 1; $run -le $Runs; $run++) {
            $jsonPath = Join-Path $resultsPath ("{0}-{1}x{2}-run{3}.json" -f $preset, $width, $height, $run)
            $report = Invoke-PresetRun -Exe $exe -Preset $preset -Width $width -Height $height -JsonPath $jsonPath
            if ($null -eq $metadata) { $metadata = $report.meta }
            $runEntry = New-Entry -Preset $preset -Width $width -Height $height -Report $report
            if ($null -eq $runEntry.p95_ms) {
                throw "no p95 timing in $jsonPath"
            }
            $runEntries.Add($runEntry) | Out-Null
        }
        $entry = Merge-Entries -RunEntries $runEntries
        $entries.Add($entry) | Out-Null
    }
}

$document = [ordered]@{
    schema = 1
    generated_at_utc = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    build_type = $metadata.build_type
    adapter = $metadata.adapter
    driver = $metadata.driver
    frames = $Frames
    warmup_frames = $Warmup
    runs = $Runs
    entries = $entries
}

Write-Host ''
Write-Host ("{0,-8} {1,-10} {2,9} {3,9} {4,9} {5,9} {6,7}" -f 'preset', 'resolution', 'cpu p50', 'cpu p95', 'gpu p50', 'gpu p95', 'source')
Write-Host ('-' * 78)
foreach ($entry in $entries) {
    Write-Host ("{0,-8} {1,-10} {2} {3} {4} {5} {6,7}" -f `
        $entry.preset, ("{0}x{1}" -f $entry.width, $entry.height), `
        (Format-Ms $entry.cpu_p50_ms), (Format-Ms $entry.cpu_p95_ms), `
        (Format-Ms $entry.gpu_p50_ms), (Format-Ms $entry.gpu_p95_ms), $entry.p95_source)
}

$exitCode = 0
if ($Check) {
    $baselinePath = if ([System.IO.Path]::IsPathRooted($OutFile)) { $OutFile } else { Join-Path $Root $OutFile }
    if (-not (Test-Path -LiteralPath $baselinePath)) {
        Write-Error "baseline not found: $baselinePath. Run without -Check first and commit the matrix."
        exit 2
    }
    $baseline = Get-Content -LiteralPath $baselinePath -Raw | ConvertFrom-Json
    $baselineEntries = @{}
    foreach ($entry in $baseline.entries) {
        $baselineEntries[(Get-Key $entry)] = $entry
    }

    Write-Host ''
    Write-Host ("threshold: p95 regression > {0:F1}% and > {1:F1} ms fails" -f $ThresholdPercent, $AbsoluteToleranceMs)
    $failures = 0
    foreach ($entry in $entries) {
        $key = Get-Key $entry
        if (-not $baselineEntries.ContainsKey($key)) {
            Write-Host ("FAIL {0}: no baseline entry" -f $key) -ForegroundColor Red
            $failures++
            continue
        }
        $reference = $baselineEntries[$key]
        if ($reference.p95_source -ne $entry.p95_source) {
            Write-Host ("FAIL {0}: timing source changed ({1} -> {2})" -f $key, $reference.p95_source, $entry.p95_source) -ForegroundColor Red
            $failures++
            continue
        }
        $limit = [double]$reference.p95_ms * (1.0 + $ThresholdPercent / 100.0)
        $deltaMs = [double]$entry.p95_ms - [double]$reference.p95_ms
        $delta = $deltaMs / [double]$reference.p95_ms * 100.0
        if (($entry.p95_ms -gt $limit) -and ($deltaMs -gt $AbsoluteToleranceMs)) {
            Write-Host ("FAIL {0}: p95 {1:F2} ms vs {2:F2} ms (+{3:F1}%, +{4:F2} ms)" -f $key, $entry.p95_ms, $reference.p95_ms, $delta, $deltaMs) -ForegroundColor Red
            $failures++
        } else {
            Write-Host ("pass {0}: p95 {1:F2} ms vs {2:F2} ms ({3:+0.0;-0.0;0.0}%, {4:+0.00;-0.00;0.00} ms)" -f $key, $entry.p95_ms, $reference.p95_ms, $delta, $deltaMs)
        }
    }
    $checkPath = Join-Path $resultsPath 'preset-matrix-check.json'
    $document | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $checkPath -Encoding utf8
    Write-Host ("wrote {0}" -f $checkPath)
    if ($failures -gt 0) {
        Write-Host ("{0} preset matrix regression(s)" -f $failures) -ForegroundColor Red
        $exitCode = 1
    } else {
        Write-Host 'preset matrix within threshold'
    }
} else {
    $outPath = if ([System.IO.Path]::IsPathRooted($OutFile)) { $OutFile } else { Join-Path $Root $OutFile }
    $outDir = Split-Path -Parent $outPath
    if ($outDir -ne '') { New-Item -ItemType Directory -Force -Path $outDir | Out-Null }
    $document | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $outPath -Encoding utf8
    Write-Host ("wrote {0}" -f $outPath)
}

exit $exitCode
