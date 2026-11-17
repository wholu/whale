# Local fallback build, for machines without CMake/Ninja.
# Compiles the core library and unit tests directly with clang++.
# Usage: ./scripts/dev-build.ps1

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot

$clang = (Get-Command clang++ -ErrorAction SilentlyContinue).Source
if (-not $clang) {
    $fallback = 'C:\Program Files\LLVM\bin\clang++.exe'
    if (Test-Path $fallback) { $clang = $fallback } else { throw 'clang++ not found in PATH.' }
}

$sources = @(
    Get-ChildItem (Join-Path $root 'engine\core\src') -Filter '*.cpp' -File | ForEach-Object { $_.FullName }
    Get-ChildItem (Join-Path $root 'tests') -Filter '*.cpp' -File | ForEach-Object { $_.FullName }
)

$outDir = Join-Path $root 'build\dev'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$outExe = Join-Path $outDir 'whale_tests.exe'

$args = @(
    '-std=c++26'
    '-O0'
    '-g'
    '-Wall'
    '-Wextra'
    '-Wpedantic'
    '-Werror'
    '-I', (Join-Path $root 'engine\core\include')
    '-o', $outExe
) + $sources

Write-Host "Compiling $($sources.Count) source files with $clang"
& $clang @args
if ($LASTEXITCODE -ne 0) { throw "Compilation failed with exit code $LASTEXITCODE" }

Write-Host "Running $outExe"
& $outExe
if ($LASTEXITCODE -ne 0) { throw "Tests failed with exit code $LASTEXITCODE" }

