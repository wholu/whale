# Same-scene benchmark matrix and regression gate.
#
# Runs whale_pbr --bench --scene neutral at 1280x720 and 1920x1080 for low/medium/high/ultra,
# parses the JSON summary, writes docs/bench/same-scene.json, and prints a table.
# With -Check the current GPU p95 (CPU p95 when timestamps are unavailable) is compared
# against the checked-in baseline; a value more than -ThresholdPercent above it fails.
#
# Dependency-free PowerShell (5.1+). Validation stays on for these runs, matching the
# documented same-scene qualification command.
#
# Usage:
#   .\scripts\bench-same-scene.ps1 -Runs 3                 # write the baseline
#   .\scripts\bench-same-scene.ps1 -Check                  # gate the current build
#   .\scripts\bench-same-scene.ps1 -Capture                # also capture the comparison PNG

[CmdletBinding()]
param(
    [string]$Executable = '',
    [string[]]$Presets = @('low', 'medium', 'high', 'ultra'),
    [string[]]$Resolutions = @('1280x720', '1920x1080'),
    [int]$Frames = 240,
    [int]$Warmup = 60,
    [int]$Runs = 1,
    [string]$OutFile = 'docs/bench/same-scene.json',
    [string]$ResultsDir = 'build/same-scene',
    [switch]$Check,
    [switch]$Capture,
    [double]$ThresholdPercent = 15.0,
    [string]$Label = 'same-scene'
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

function Invoke-SceneRun {
    param(
        [string]$Exe,
        [string]$Preset,
        [int]$Width,
        [int]$Height,
        [string]$JsonPath
    )
    $arguments = @(
        '--bench',
        '--scene', 'neutral',
        '--preset', $Preset,
        '--width', ([string]$Width),
        '--height', ([string]$Height),
        '--frames', ([string]$Frames),
        '--warmup', ([string]$Warmup),
        '--label', $Label,
        '--json', $JsonPath,
        '--validation'
    )
    $log = & $Exe @arguments 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) {
        $tail = ($log -split "`r?`n" | Select-Object -Last 30) -join "`n"
        throw "whale_pbr failed for preset '$Preset' at ${Width}x${Height} (exit $LASTEXITCODE):`n$tail"
    }
    if (-not (Test-Path -LiteralPath $JsonPath)) {
        throw "whale_pbr did not write $JsonPath"
    }
    return (Get-Content -LiteralPath $JsonPath -Raw | ConvertFrom-Json)
}

function New-Entry {
    param([string]$Preset, [int]$Width, [int]$Height, $Report)
    $summary = $Report.summary
    $gpuFrames = Get-Number $summary 'gpu_frames'
    $gpuP95 = Get-Number $summary.gpu_ms 'p95'
    $gpuValid = ($null -ne $gpuFrames -and $gpuFrames -gt 0 -and $null -ne $gpuP95 -and $gpuP95 -gt 0)
    $source = if ($gpuValid) { 'gpu' } else { 'cpu' }
    $p95 = if ($gpuValid) { $gpuP95 } else { Get-Number $summary.cpu_ms 'p95' }
    return [ordered]@{
        preset = $Preset
        width = $Width
        height = $Height
        frames = [int]$summary.frames
        warmup_frames = [int]$summary.warmup_frames
        cpu_p50_ms = Get-Number $summary.cpu_ms 'p50'
        cpu_p95_ms = Get-Number $summary.cpu_ms 'p95'
        gpu_p50_ms = Get-Number $summary.gpu_ms 'p50'
        gpu_p95_ms = Get-Number $summary.gpu_ms 'p95'
        p95_ms = $p95
        p95_source = $source
        gpu_timing = $gpuValid
        vram_peak_mb = Get-Number $summary 'vram_peak_mb'
        vram_steady_mb = Get-Number $summary 'vram_steady_mb'
        load_ms = Get-Number $summary 'load_ms'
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
    $gpuP95 = Get-Median @($RunEntries | ForEach-Object { $_.gpu_p95_ms })
    $cpuP95 = Get-Median @($RunEntries | ForEach-Object { $_.cpu_p95_ms })
    $p95 = if ($gpuValid) { $gpuP95 } else { $cpuP95 }
    return [ordered]@{
        preset = $first.preset
        width = $first.width
        height = $first.height
        frames = $first.frames
        warmup_frames = $first.warmup_frames
        runs = $RunEntries.Count
        cpu_p50_ms = Get-Median @($RunEntries | ForEach-Object { $_.cpu_p50_ms })
        cpu_p95_ms = $cpuP95
        gpu_p50_ms = Get-Median @($RunEntries | ForEach-Object { $_.gpu_p50_ms })
        gpu_p95_ms = $gpuP95
        p95_ms = $p95
        p95_source = $source
        gpu_timing = $gpuValid
        vram_peak_mb = Get-Median @($RunEntries | ForEach-Object { $_.vram_peak_mb })
        vram_steady_mb = Get-Median @($RunEntries | ForEach-Object { $_.vram_steady_mb })
        load_ms = Get-Median @($RunEntries | ForEach-Object { $_.load_ms })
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
            $jsonPath = Join-Path $resultsPath ("neutral-{0}-{1}x{2}-run{3}.json" -f $preset, $width, $height, $run)
            $report = Invoke-SceneRun -Exe $exe -Preset $preset -Width $width -Height $height -JsonPath $jsonPath
            if ($null -eq $metadata) { $metadata = $report.meta }
            $runEntry = New-Entry -Preset $preset -Width $width -Height $height -Report $report
            if ($null -eq $runEntry.p95_ms) { throw "no p95 timing in $jsonPath" }
            $runEntries.Add($runEntry) | Out-Null
        }
        $entries.Add((Merge-Entries -RunEntries $runEntries)) | Out-Null
    }
}

$commandTemplate = ('{0} --bench --scene neutral --preset <preset> --width <W> --height <H> ' +
    '--frames {1} --warmup {2} --validation --json <out.json>' -f $exe, $Frames, $Warmup)

$sourceCommit = ''
try {
    $sourceCommit = (& git -C $Root rev-parse HEAD 2>$null).Trim()
} catch {
    $sourceCommit = 'unknown'
}

$document = [ordered]@{
    schema = 1
    scene = 'neutral'
    generated_at_utc = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    # Source commit of the checkout that produced the matrix. The binary also embeds the commit
    # that was HEAD at CMake configure time; keep both so a stale build is visible.
    git_commit = $sourceCommit
    binary_git_commit = $metadata.git_commit
    build_type = $metadata.build_type
    compiler = $metadata.compiler
    adapter = $metadata.adapter
    driver = $metadata.driver
    driver_info = $metadata.driver_info
    api_version = $metadata.api_version
    os = $metadata.os
    power_plan = $metadata.power_plan
    validation = $true
    frames = $Frames
    warmup_frames = $Warmup
    runs = $Runs
    threshold_percent = $ThresholdPercent
    executable = $exe
    command_template = $commandTemplate
    entries = $entries
}

Write-Host ''
Write-Host ("{0,-8} {1,-10} {2,9} {3,9} {4,9} {5,9} {6,9} {7,7} {8,8}" -f 'preset', 'resolution', 'cpu p50', 'cpu p95', 'gpu p50', 'gpu p95', 'vram MB', 'source', 'runs')
Write-Host ('-' * 92)
foreach ($entry in $entries) {
    Write-Host ("{0,-8} {1,-10} {2} {3} {4} {5} {6,9:F1} {7,7} {8,8}" -f `
        $entry.preset, ("{0}x{1}" -f $entry.width, $entry.height), `
        (Format-Ms $entry.cpu_p50_ms), (Format-Ms $entry.cpu_p95_ms), `
        (Format-Ms $entry.gpu_p50_ms), (Format-Ms $entry.gpu_p95_ms), `
        $entry.vram_peak_mb, $entry.p95_source, $entry.runs)
}

$exitCode = 0
if ($Check) {
    $baselinePath = if ([System.IO.Path]::IsPathRooted($OutFile)) { $OutFile } else { Join-Path $Root $OutFile }
    if (-not (Test-Path -LiteralPath $baselinePath)) {
        Write-Error "baseline not found: $baselinePath. Run without -Check first and commit the matrix."
        exit 2
    }
    $baseline = Get-Content -LiteralPath $baselinePath -Raw | ConvertFrom-Json
    if ([int]$baseline.frames -ne $Frames -or [int]$baseline.warmup_frames -ne $Warmup) {
        Write-Error ("baseline frame window is {0}+{1}, current run is {2}+{3}; rerun with the baseline settings" -f `
            $baseline.frames, $baseline.warmup_frames, $Frames, $Warmup)
        exit 2
    }
    if ($baseline.adapter -ne $metadata.adapter -or $baseline.driver -ne $metadata.driver) {
        Write-Error ("baseline was recorded on {0} / driver {1}; current run is {2} / driver {3}. Nothing is compared across GPUs." -f `
            $baseline.adapter, $baseline.driver, $metadata.adapter, $metadata.driver)
        exit 2
    }
    $baselineEntries = @{}
    foreach ($entry in $baseline.entries) {
        $baselineEntries[(Get-Key $entry)] = $entry
    }

    Write-Host ''
    Write-Host ("gate: p95 regression > {0:F1}% fails" -f $ThresholdPercent)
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
        $delta = ([double]$entry.p95_ms - [double]$reference.p95_ms) / [double]$reference.p95_ms * 100.0
        if ([double]$entry.p95_ms -gt $limit) {
            Write-Host ("FAIL {0}: p95 {1:F2} ms vs {2:F2} ms ({3:+0.0;-0.0;0.0}%, limit +{4:F0}%)" -f $key, $entry.p95_ms, $reference.p95_ms, $delta, $ThresholdPercent) -ForegroundColor Red
            $failures++
        } else {
            Write-Host ("pass {0}: p95 {1:F2} ms vs {2:F2} ms ({3:+0.0;-0.0;0.0}%)" -f $key, $entry.p95_ms, $reference.p95_ms, $delta)
        }
    }
    $checkPath = Join-Path $resultsPath 'same-scene-check.json'
    $document | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $checkPath -Encoding utf8
    Write-Host ("wrote {0}" -f $checkPath)
    if ($failures -gt 0) {
        Write-Host ("{0} same-scene regression(s)" -f $failures) -ForegroundColor Red
        $exitCode = 1
    } else {
        Write-Host 'same-scene matrix within threshold'
    }
} else {
    $outPath = if ([System.IO.Path]::IsPathRooted($OutFile)) { $OutFile } else { Join-Path $Root $OutFile }
    $outDir = Split-Path -Parent $outPath
    if ($outDir -ne '') { New-Item -ItemType Directory -Force -Path $outDir | Out-Null }
    $document | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $outPath -Encoding utf8
    Write-Host ("wrote {0}" -f $outPath)
}

if ($Capture) {
    $capture = Join-Path $resultsPath 'whale-neutral-1280x720.png'
    $captureArgs = @(
        '--scene', 'neutral',
        '--headless',
        '--width', '1280',
        '--height', '720',
        '--frames', '60',
        '--deterministic',
        '--no-bloom',
        '--no-volumetric-fog',
        '--no-fog',
        '--dump-frame', $capture
    )
    & $exe @captureArgs 2>&1 | Out-String | Write-Host
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $capture)) {
        Write-Host "capture failed" -ForegroundColor Red
        $exitCode = 1
    } else {
        Write-Host ("wrote {0}" -f $capture)
    }
}

exit $exitCode
