# Regenerate the neutral glTF and capture it with Godot 4.
#
# The Godot binary is never committed. Point -Godot at a local build or let the script find
# build/tools/godot/Godot_v*-stable_win64_console.exe. The binary is downloaded by the lane
# operator; see docs/same-scene.md for the exact release URL.
#
# Godot's `--headless` selects the headless display driver, which does not render (see
# resources/godot/main/main.cpp:570,1464 in a local reference checkout), so this script runs a
# normal Vulkan window at 1280x720, waits 60 frames, saves the viewport and quits.

[CmdletBinding()]
param(
    [string]$Godot = '',
    [string]$OutFile = 'build/same-scene/godot-neutral-1280x720.png',
    [int]$Width = 1280,
    [int]$Height = 720,
    [int]$Frames = 60,
    [switch]$NoExport
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$SceneDir = Join-Path $Root 'tools/same-scene'

if (-not $NoExport) {
    python (Join-Path $SceneDir 'export_scene.py') | Write-Host
}

if ($Godot -eq '') {
    $candidates = @(Get-ChildItem (Join-Path $Root 'build/tools/godot') -Filter 'Godot_v*-stable_win64_console.exe' -ErrorAction SilentlyContinue)
    if ($candidates.Count -eq 0) {
        $candidates = @(Get-ChildItem (Join-Path $Root 'build/tools/godot') -Filter 'Godot_v*-stable_win64.exe' -ErrorAction SilentlyContinue)
    }
    if ($candidates.Count -eq 0) {
        throw "Godot not found under build/tools/godot. Pass -Godot or download the official build."
    }
    $Godot = $candidates[0].FullName
}
if (-not (Test-Path -LiteralPath $Godot)) { throw "Godot binary not found: $Godot" }

$outPath = if ([System.IO.Path]::IsPathRooted($OutFile)) { $OutFile } else { Join-Path $Root $OutFile }
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $outPath) | Out-Null

Write-Host (& $Godot --version)
$arguments = @(
    '--path', $SceneDir,
    '--resolution', ("{0}x{1}" -f $Width, $Height),
    '--rendering-driver', 'vulkan',
    '--fixed-fps', '60',
    '--script', 'res://godot/main.gd',
    '--',
    '--out', $outPath,
    '--width', ([string]$Width),
    '--height', ([string]$Height),
    '--frames', ([string]$Frames)
)
$log = & $Godot @arguments 2>&1 | Out-String
if ($LASTEXITCODE -ne 0) {
    $tail = ($log -split "`r?`n" | Select-Object -Last 30) -join "`n"
    throw "Godot capture failed (exit $LASTEXITCODE):`n$tail"
}
if (-not (Test-Path -LiteralPath $outPath)) { throw "Godot did not write $outPath" }
$log -split "`r?`n" | Where-Object { $_ -match 'same-scene:|Vulkan|Godot Engine' } | ForEach-Object { Write-Host $_ }
Get-Item -LiteralPath $outPath | Select-Object FullName, Length
