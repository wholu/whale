param(
    [string]$Preset = 'windows-x64',
    [switch]$Configure,
    [int]$Parallel = 2,
    [ValidateSet('high', 'normal', 'low')]
    [string]$Priority = 'normal',
    [string]$Lane = 'unnamed',
    [int]$TimeoutMinutes = 120,
    [string]$Target = '',
    # Extra -D arguments applied during -Configure, e.g.
    # -Define 'WHALE_TEST_SUBSET=unit/renderer/test_rivet.cpp;unit/renderer/test_deferred.cpp'
    [string[]]$Define = @()
)

# Serializes CMake builds across worktrees: at most three run at once.
# Lanes queue by priority (high, normal, low), then by arrival time.
# Usage: scripts/build-with-lock.ps1 -Lane m13-gizmo-pie -Priority high -Configure

$ErrorActionPreference = 'Stop'

# ccache is shared by every worktree on this machine. Two settings make the
# cache key worktree-independent:
#   * CCACHE_DIR lives outside any checkout (a per-worktree .ccache silently
#     turns every lane into a cold build);
#   * CCACHE_BASEDIR is a stable parent for every worktree, so absolute paths
#     under the user profile are rewritten consistently. NOHASHDIR removes the
#     current directory from the key.
# Override either variable before invoking the script if needed.
function Initialize-CcacheEnvironment {
    if (-not $env:CCACHE_DIR) {
        $env:CCACHE_DIR = Join-Path $env:LOCALAPPDATA 'whale\ccache'
    }
    New-Item -ItemType Directory -Force -Path $env:CCACHE_DIR | Out-Null

    if (-not $env:CCACHE_BASEDIR) {
        $env:CCACHE_BASEDIR = $env:USERPROFILE
    }
    $env:CCACHE_NOHASHDIR = '1'
    if (-not $env:CCACHE_SLOPPINESS) {
        $env:CCACHE_SLOPPINESS = 'file_stat_matches,include_file_mtime,time_macros'
    }
}

$root = Split-Path -Parent $PSScriptRoot
# The lock pool is machine-wide, not per worktree. Lanes live in separate git
# worktrees, so a lock under $root would give every lane its own slot pool and
# let six lanes compile at once. WHALE_BUILD_LOCK_ROOT can point the pool elsewhere.
$lockRoot = if ($env:WHALE_BUILD_LOCK_ROOT) {
    $env:WHALE_BUILD_LOCK_ROOT
} else {
    Join-Path ([System.IO.Path]::GetTempPath()) 'whale-build-locks'
}
$queueRoot = Join-Path $lockRoot 'queue'
New-Item -ItemType Directory -Force -Path $lockRoot, $queueRoot | Out-Null

$rank = @{ high = 0; normal = 1; low = 2 }[$Priority]
$safeLane = $Lane -replace '[^A-Za-z0-9_.-]', '_'
$ticket = Join-Path $queueRoot ("{0}-{1}-{2}-{3}.ticket" -f $rank, [DateTime]::UtcNow.Ticks, $PID, $safeLane)
Set-Content -Path $ticket -Value "$Priority $safeLane $PID" -Encoding ascii

function Test-Alive([string]$id) {
    try {
        Get-Process -Id ([int]$id) -ErrorAction Stop | Out-Null
        return $true
    } catch {
        return $false
    }
}

$slot = $null
$deadline = (Get-Date).AddMinutes($TimeoutMinutes)

try {
    while (-not $slot) {
        if ((Get-Date) -gt $deadline) {
            throw "build slot timeout after $TimeoutMinutes minute(s) (lane=$Lane priority=$Priority)"
        }

        # Reclaim stale slots left by crashed lanes. A slot whose recorded owner
        # process is gone is reclaimed after a short grace period; otherwise it is
        # reclaimed only after four hours.
        Get-ChildItem $lockRoot -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match '^slot[0-9]+$' } |
            ForEach-Object {
                $age = ((Get-Date) - $_.LastWriteTime).TotalMinutes
                $ownerFile = Join-Path $_.FullName 'owner.txt'
                $owner = [string](Get-Content $ownerFile -ErrorAction SilentlyContinue)
                $ownerPid = [regex]::Match($owner, 'pid=(\d+)')
                $ownerDead = $false
                if ($ownerPid.Success) {
                    try {
                        Get-Process -Id ([int]$ownerPid.Groups[1].Value) -ErrorAction Stop | Out-Null
                    } catch {
                        $ownerDead = $true
                    }
                }
                if ((($ownerPid.Success) -and $ownerDead -and ($age -gt 5)) -or ($age -gt 240)) {
                    Remove-Item $_.FullName -Recurse -Force -ErrorAction SilentlyContinue
                }
            }

        # Drop tickets whose process is gone.
        Get-ChildItem $queueRoot -Filter '*.ticket' -ErrorAction SilentlyContinue | ForEach-Object {
            $parts = (Get-Content $_.FullName -ErrorAction SilentlyContinue | Select-Object -First 1) -split ' '
            if ($parts.Count -lt 3 -or -not (Test-Alive $parts[2])) {
                Remove-Item $_.FullName -Force -ErrorAction SilentlyContinue
            }
        }

        $tickets = @(Get-ChildItem $queueRoot -Filter '*.ticket' -ErrorAction SilentlyContinue | Sort-Object Name)
        $paths = @($tickets | ForEach-Object { $_.FullName })
        $index = [array]::IndexOf($paths, $ticket)

        # Three machine-wide slots: at -Parallel 2 that is six compiler jobs, which
        # leaves headroom for linkers, shader compilation, tests and the desktop.
        if ($index -ge 0 -and $index -lt 3) {
            foreach ($n in 1..3) {
                $candidate = Join-Path $lockRoot "slot$n"
                try {
                    New-Item -ItemType Directory -Path $candidate -ErrorAction Stop | Out-Null
                    Set-Content -Path (Join-Path $candidate 'owner.txt') `
                        -Value ("lane=$safeLane priority=$Priority pid=$PID since=" + (Get-Date -Format o)) `
                        -Encoding ascii
                    $slot = $candidate
                    break
                } catch {
                    # Slot taken; try the next one.
                }
            }
        }

        if (-not $slot) {
            $sleep = switch ($Priority) { 'high' { 5 } 'normal' { 15 } default { 30 } }
            Start-Sleep -Seconds $sleep
        }
    }

    $log = Join-Path $lockRoot 'build.log'
    Add-Content -Path $log -Value ("{0} START lane={1} priority={2} slot={3}" -f (Get-Date -Format o), $safeLane, $Priority, (Split-Path -Leaf $slot))

    $env:CMAKE_BUILD_PARALLEL_LEVEL = "$Parallel"

    # ccache is optional. The cache must live OUTSIDE the checkout: a per-worktree
    # .ccache is empty for every new lane, which is how the first build stayed at
    # ~10% hits even after base_dir was configured. CCACHE_BASEDIR was set at the
    # top of the script; do not override it with a worktree-specific parent.
    $ccache = (Get-Command ccache -ErrorAction SilentlyContinue).Source
    if (-not $ccache) {
        $candidate = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Links\ccache.exe'
        if (Test-Path $candidate) { $ccache = $candidate }
    }
    if ($ccache) {
        Initialize-CcacheEnvironment
        Write-Host ("[build-lock] ccache dir={0} basedir={1}" -f $env:CCACHE_DIR, $env:CCACHE_BASEDIR)
    }

    if ($Configure) {
        $configureArgs = @('--preset', $Preset)
        if ($ccache) {
            $configureArgs += "-DCMAKE_CXX_COMPILER_LAUNCHER=$ccache"
        }
        foreach ($define in $Define) {
            if ($define) { $configureArgs += "-D$define" }
        }
        & cmake @configureArgs
        if ($LASTEXITCODE -ne 0) { throw "configure failed" }
    } elseif ($Define.Count -gt 0) {
        throw "-Define requires -Configure (cache variables must be set when CMake configures)"
    }
    if ($Target) {
        & cmake --build --preset $Preset --parallel $Parallel --target $Target
    } else {
        & cmake --build --preset $Preset --parallel $Parallel
    }
    if ($LASTEXITCODE -ne 0) { throw "build failed" }

    Add-Content -Path $log -Value ("{0} OK    lane={1} slot={2}" -f (Get-Date -Format o), $safeLane, (Split-Path -Leaf $slot))
} finally {
    if ($slot) {
        Add-Content -Path (Join-Path $lockRoot 'build.log') -Value ("{0} END   lane={1}" -f (Get-Date -Format o), $safeLane) -ErrorAction SilentlyContinue
        Remove-Item -Recurse -Force $slot -ErrorAction SilentlyContinue
    }
    Remove-Item -Force $ticket -ErrorAction SilentlyContinue
}
