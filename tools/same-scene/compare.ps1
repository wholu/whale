# Capture the neutral scene in whale and Godot 4 and compare the two PNGs.
#
# This is the cross-engine image step, not the timing matrix. It writes:
#   build/same-scene/whale-neutral-1280x720.png
#   build/same-scene/godot-neutral-1280x720.png
#   build/same-scene/whale-vs-godot-diff.png
#   build/same-scene/whale-vs-godot.json
#
# The whale capture uses the same scene geometry/material definitions as the glTF exporter
# (`--scene neutral`), with bloom, fog, TAA and automatic exposure disabled so the comparison
# isolates geometry, materials, shadows and the sky/tonemap.

[CmdletBinding()]
param(
    [string]$WhalePbr = '',
    [string]$VisualDiff = '',
    [string]$Godot = '',
    [string]$OutDir = 'build/same-scene',
    [switch]$NoCapture
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

function Resolve-Tool {
    param([string]$Requested, [string[]]$Candidates, [string]$Hint)
    if ($Requested -ne '') {
        $path = if ([System.IO.Path]::IsPathRooted($Requested)) { $Requested } else { Join-Path $Root $Requested }
        if (Test-Path -LiteralPath $path) { return (Resolve-Path -LiteralPath $path).Path }
        throw "not found: $path"
    }
    foreach ($relative in $Candidates) {
        $path = Join-Path $Root $relative
        if (Test-Path -LiteralPath $path) { return (Resolve-Path -LiteralPath $path).Path }
    }
    throw "$Hint not found under build/. Build it or pass an explicit path."
}

$whale = Resolve-Tool -Requested $WhalePbr -Candidates @(
    'build/windows-x64-release/bin/whale_pbr.exe',
    'build/windows-x64/bin/whale_pbr.exe'
) -Hint 'whale_pbr'
$diff = Resolve-Tool -Requested $VisualDiff -Candidates @(
    'build/windows-x64-release/bin/whale_visual_diff.exe',
    'build/windows-x64/bin/whale_visual_diff.exe'
) -Hint 'whale_visual_diff'

$outPath = if ([System.IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $Root $OutDir }
New-Item -ItemType Directory -Force -Path $outPath | Out-Null
$WHALEPng = Join-Path $outPath 'whale-neutral-1280x720.png'
$godotPng = Join-Path $outPath 'godot-neutral-1280x720.png'
$diffPng = Join-Path $outPath 'whale-vs-godot-diff.png'
$jsonPath = Join-Path $outPath 'whale-vs-godot.json'

if (-not $NoCapture) {
    Write-Host 'capturing whale_pbr neutral scene ...'
    $arguments = @(
        '--scene', 'neutral',
        '--headless',
        '--width', '1280',
        '--height', '720',
        '--frames', '60',
        '--deterministic',
        '--no-bloom',
        '--no-volumetric-fog',
        '--no-fog',
        '--dump-frame', $WHALEPng
    )
    & $whale @arguments 2>&1 | Out-String | Write-Host
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $WHALEPng)) {
        throw "whale_pbr capture failed (exit $LASTEXITCODE)"
    }
    & (Join-Path $PSScriptRoot 'run-godot.ps1') -Godot $Godot -OutFile $godotPng -NoExport | Write-Host
}

if (-not (Test-Path -LiteralPath $WHALEPng)) { throw "missing $WHALEPng" }
if (-not (Test-Path -LiteralPath $godotPng)) { throw "missing $godotPng" }

& $diff $WHALEPng $godotPng --json $jsonPath --diff $diffPng --max-mae 1.0 --min-ssim 0.000001 --max-ghost 1.0 --channel-tolerance 255
$code = $LASTEXITCODE
Write-Host ("visual diff exit {0}; metrics {1}" -f $code, $jsonPath)
if (Test-Path -LiteralPath $jsonPath) {
    Get-Content -LiteralPath $jsonPath -Raw | Write-Host
}
exit $code
