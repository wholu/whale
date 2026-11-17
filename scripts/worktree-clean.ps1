param(
    [string]$Root = '',
    [switch]$DryRun
)

# Removes worktrees whose HEAD is already merged into main and whose tracked
# files are clean. Unmerged or dirty worktrees are kept so no work is lost.
# Usage: scripts/worktree-clean.ps1 [-DryRun]

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($Root)) {
    $Root = Join-Path $env:USERPROFILE '.local\share\opencode\worktree'
}

Push-Location $repo
try {
    $mainHead = (git rev-parse HEAD).Trim()
    $paths = @(git worktree list --porcelain |
        Select-String '^worktree ' |
        ForEach-Object { $_.Line.Substring(9).Trim() })

    $removed = @()
    $kept = @()

    foreach ($path in $paths) {
        $full = $path -replace '/', '\'
        if ($full.TrimEnd('\') -eq $repo.TrimEnd('\')) { continue }
        if (-not $full.StartsWith($Root, [System.StringComparison]::OrdinalIgnoreCase)) { continue }

        $name = Split-Path -Leaf $full
        if (-not (Test-Path $full)) {
            $kept += "$name (missing)"
            continue
        }

        $head = (git -C $full rev-parse HEAD 2>$null)
        if (-not $head) {
            $kept += "$name (no HEAD)"
            continue
        }

        git merge-base --is-ancestor $head $mainHead 2>$null
        $merged = ($LASTEXITCODE -eq 0)
        $dirty = @(git -C $full status --porcelain 2>$null |
            Where-Object { $_ -notmatch '^\?\?' }).Count

        if (-not $merged) {
            $kept += "$name (unmerged)"
            continue
        }
        if ($dirty -gt 0) {
            $kept += "$name (dirty: $dirty tracked file(s))"
            continue
        }

        if ($DryRun) {
            $removed += "$name (would remove)"
            continue
        }

        git worktree remove --force $full 2>$null
        if ($LASTEXITCODE -eq 0) {
            $removed += $name
        } else {
            $kept += "$name (remove failed)"
        }
    }

    if (-not $DryRun) { git worktree prune }

    "removed: $($removed.Count)"
    $removed | Sort-Object | ForEach-Object { "  - $_" }
    "kept: $($kept.Count)"
    $kept | Sort-Object | ForEach-Object { "  = $_" }
} finally {
    Pop-Location
}
