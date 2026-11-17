<#
.SYNOPSIS
    Run one CTest filter N times and report every failure.

.DESCRIPTION
    Diagnostics for load-sensitive tests. Each iteration is an independent
    ctest invocation, so no state is reused and the exit code is the number of
    failed runs. This is not a retry wrapper: a failure is never hidden, it is
    reported with the run index and the CTest log.

    With -BuildWorktree, a build of another lane is started in the background
    for the duration of the loop. That reproduces the load that used to make
    wall-clock assertions flake. Use a different worktree so the running test
    binary is not replaced mid-suite.

.EXAMPLE
    scripts/test-repeat.ps1 -Filter '^whale_tests$' -Repeat 3

.EXAMPLE
    scripts/test-repeat.ps1 -Filter '^whale_tests$' -Repeat 5 `
        -BuildWorktree C:\worktrees\other-lane
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$Filter,

    [ValidateRange(1, 1000)]
    [int]$Repeat = 5,

    # Build directory that holds the CTest cache. Defaults to build/<Preset>.
    [string]$TestDir = '',

    [string]$Preset = 'windows-x64',

    # Optional lane worktree. Its build-with-lock.ps1 runs in the background.
    [string]$BuildWorktree = '',

    # Explicitly enable wall-clock perf assertions for the loop. Off by default:
    # this script exists to prove the default (load-independent) run is stable.
    [switch]$Perf
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
if (-not $TestDir) {
    $TestDir = Join-Path $root (Join-Path 'build' $Preset)
}
$TestDir = (Resolve-Path $TestDir).Path

$cache = Join-Path $TestDir 'CMakeCache.txt'
if (-not (Test-Path $cache)) {
    throw "no CMakeCache.txt in $TestDir; configure the preset first"
}

# Prefer the ctest that configured this tree. A different CMake on PATH can
# disagree about the test file format.
$ctest = $null
$ctestLine = Select-String -Path $cache -Pattern '^CMAKE_CTEST_COMMAND:INTERNAL=(.+)$' |
    Select-Object -First 1
if ($ctestLine) {
    $candidate = $ctestLine.Matches[0].Groups[1].Value.Trim()
    if (Test-Path $candidate) {
        $ctest = $candidate
    }
}
if (-not $ctest) {
    $ctest = (Get-Command ctest -ErrorAction Stop).Source
}

$previousPerf = $env:WHALE_PERF_TESTS
if ($Perf) {
    $env:WHALE_PERF_TESTS = '1'
}

$load = $null
if ($BuildWorktree) {
    $BuildWorktree = (Resolve-Path $BuildWorktree).Path
    if ($BuildWorktree -eq $root) {
        throw "-BuildWorktree must be a different worktree: a build would replace the binary under test"
    }
    $buildScript = Join-Path $BuildWorktree 'scripts/build-with-lock.ps1'
    if (-not (Test-Path $buildScript)) {
        throw "missing $buildScript"
    }
    $hostExe = (Get-Command pwsh -ErrorAction SilentlyContinue).Source
    if (-not $hostExe) {
        $hostExe = (Get-Command powershell -ErrorAction Stop).Source
    }
    Write-Host "[test-repeat] starting background build in $BuildWorktree"
    $load = Start-Process -FilePath $hostExe `
        -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$buildScript`"",
                        '-Lane', 'test-repeat-load', '-Priority', 'low', '-Preset', $Preset,
                        '-Parallel', '2') `
        -PassThru -NoNewWindow
}

$failures = 0
$elapsed = @()
try {
    for ($run = 1; $run -le $Repeat; ++$run) {
        Write-Host ("[test-repeat] run {0}/{1}: ctest -R '{2}'" -f $run, $Repeat, $Filter)
        $watch = [System.Diagnostics.Stopwatch]::StartNew()
        & $ctest --test-dir $TestDir -R $Filter --output-on-failure --no-tests=error
        $code = $LASTEXITCODE
        $watch.Stop()
        $seconds = [math]::Round($watch.Elapsed.TotalSeconds, 2)
        $elapsed += $seconds
        if ($code -ne 0) {
            ++$failures
            Write-Host "[test-repeat] run $run FAILED after ${seconds}s"
        } else {
            Write-Host "[test-repeat] run $run passed in ${seconds}s"
        }
    }
} finally {
    if ($load) {
        Write-Host "[test-repeat] waiting for the background build to finish"
        $load.WaitForExit()
        if ($load.ExitCode -eq 0) {
            Write-Host "[test-repeat] background build passed"
        } else {
            Write-Host "[test-repeat] background build exited $($load.ExitCode); the load run still counts"
        }
    }
    if ($null -eq $previousPerf) {
        Remove-Item Env:WHALE_PERF_TESTS -ErrorAction SilentlyContinue
    } else {
        $env:WHALE_PERF_TESTS = $previousPerf
    }
}

$totalSeconds = ($elapsed | Measure-Object -Sum).Sum
Write-Host ("[test-repeat] {0} run(s), {1} failure(s), {2} s total" -f
    $Repeat, $failures, [math]::Round($totalSeconds, 1))
if ($failures -ne 0) {
    exit 1
}
