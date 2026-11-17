param(
    [Parameter(Mandatory = $true)]
    [string]$Path,
    [string]$Lane = 'lane',
    [switch]$Configure,
    [switch]$SkipBuild,
    [string[]]$Capture = @(),
    [int]$Frames = 30,
    [int]$TimeoutMinutes = 180
)

# Verifies one lane worktree without merging it: build, unit tests, ctest, and
# optional headless captures. Emits a JSON summary under build/verify/.
#
# Usage:
#   scripts/verify-lane.ps1 -Path C:\...\worktree\umbra -Lane umbra -Configure `
#       -Capture 'umbra:--umbra','umbra-debug:--umbra --umbra-debug'

$ErrorActionPreference = 'Stop'
$Path = (Resolve-Path $Path).Path
Push-Location $Path

$summary = [ordered]@{
    lane       = $Lane
    path       = $Path
    head       = (git rev-parse --short HEAD 2>$null)
    branch     = (git rev-parse --abbrev-ref HEAD 2>$null)
    started    = (Get-Date).ToString('o')
    build      = 'skipped'
    tests      = 'skipped'
    tests_run  = 0
    tests_fail = 0
    ctest      = 'skipped'
    captures   = @()
    ok         = $false
}

function Save-Summary {
    $dir = Join-Path $Path 'build\verify'
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $summary.finished = (Get-Date).ToString('o')
    $summary | ConvertTo-Json -Depth 4 | Set-Content -Path (Join-Path $dir "$Lane.json") -Encoding utf8
}

try {
    if (-not $env:VULKAN_SDK) {
        $env:VULKAN_SDK = 'C:\VulkanSDK\1.4.363.0'
    }

    if (-not $SkipBuild) {
        Write-Host "[verify] build $Lane"
        & (Join-Path $Path 'scripts\build-with-lock.ps1') -Lane $Lane -Priority normal `
            -Configure:$Configure -Parallel 2
        if ($LASTEXITCODE -ne 0) {
            $summary.build = "failed ($LASTEXITCODE)"
            Save-Summary
            Write-Host "[verify] BUILD FAILED"
            exit 1
        }
    }
    $summary.build = 'ok'

    $testsExe = Join-Path $Path 'build\windows-x64\bin\whale_tests.exe'
    if (-not (Test-Path $testsExe)) {
        throw "missing $testsExe"
    }
    # Run from the tests binary directory: this is the CTest working directory
    # and the anchor for WHALE_SHARED_PATHS=ON relative paths.
    $testWorkingDirectory = Join-Path $Path 'build\windows-x64\tests'
    if (Test-Path $testWorkingDirectory) {
        Push-Location $testWorkingDirectory
    }
    $testLines = & $testsExe 2>&1
    $testExit = $LASTEXITCODE
    if (Test-Path $testWorkingDirectory) {
        Pop-Location
    }
    $testLog = Join-Path $Path 'build\verify\tests.log'
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $testLog) | Out-Null
    $testLines | Set-Content -Path $testLog -Encoding utf8
    $tail = ($testLines | Select-String -Pattern '(\d+) test\(s\) executed, (\d+) failure' |
        Select-Object -Last 1)
    if ($tail) {
        $summary.tests_run = [int]$tail.Matches[0].Groups[1].Value
        $summary.tests_fail = [int]$tail.Matches[0].Groups[2].Value
    }
    $summary.tests = if ($testExit -eq 0) { 'ok' } else { "failed ($testExit)" }

    $cache = Join-Path $Path 'build\windows-x64\CMakeCache.txt'
    if (Test-Path $cache) {
        $ctestLine = Select-String -Path $cache -Pattern '^CMAKE_CTEST_COMMAND:INTERNAL=(.+)$' |
            Select-Object -First 1
        if ($ctestLine) {
            $ctestExe = $ctestLine.Matches[0].Groups[1].Value.Trim()
            if (Test-Path $ctestExe) {
                $ctestOut = & $ctestExe --test-dir (Join-Path $Path 'build\windows-x64') 2>&1
                $ctestExit = $LASTEXITCODE
                $ctestOut | Set-Content -Path (Join-Path $Path 'build\verify\ctest.log') -Encoding utf8
                $summary.ctest = if ($ctestExit -eq 0) { 'ok' } else { "failed ($ctestExit)" }
            }
        }
    }

    $pbr = Join-Path $Path 'build\windows-x64\bin\whale_pbr.exe'
    foreach ($entry in $Capture) {
        $name, $argsText = $entry -split ':', 2
        if (-not $name) { continue }
        if (-not (Test-Path $pbr)) { break }
        $png = Join-Path $Path "build\verify\$name.png"
        $argv = @()
        if ($argsText) { $argv = $argsText -split '\s+' | Where-Object { $_ } }
        $argv += @('--headless', '--frames', "$Frames", '--dump-frame', $png)
        if (Test-Path $png) { Remove-Item $png -Force }
        & $pbr @argv 2>&1 | Out-Null
        $summary.captures += [ordered]@{ name = $name; png = $png; exists = (Test-Path $png) }
    }

    $summary.ok = ($summary.build -eq 'ok') -and ($summary.tests -eq 'ok') -and
        ($summary.ctest -in @('ok', 'skipped'))
    Save-Summary
    $summary | ConvertTo-Json -Depth 4
    if (-not $summary.ok) { exit 1 }
}
catch {
    $summary.build = "error: $_"
    Save-Summary
    throw
}
finally {
    Pop-Location
}
