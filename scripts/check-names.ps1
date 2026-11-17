#!/usr/bin/env pwsh
# Naming gate: reject reference-engine feature marks in flags, filenames, document
# titles and identifiers. The clean-room policy permits them only on explicit
# reference citation lines (a resources/... path, or a shader/source filename with a
# line number) and inside the naming policy itself.
#
# Exits 0 when clean, 1 when a violation is found. Output is "file:line: ...".
$ErrorActionPreference = 'Stop'

$scriptRoot = Split-Path -Parent $PSScriptRoot
$repo = (& git -C $scriptRoot rev-parse --show-toplevel 2>$null)
if (-not $repo) {
    Write-Output "check-names: not a git checkout: $scriptRoot"
    exit 2
}
$repo = $repo.Trim()
Set-Location $repo

$forbidden = [ordered]@{
    'Nanite'          = '\bNanite\b'
    'Lumen'           = '\bLumen\b'
    'Niagara'         = '\bNiagara\b'
    'Substrate'       = '\bSubstrate\b'
    'MetaHuman'       = '\bMetaHuman\b'
    'MetaSounds'      = '\bMetaSounds\b'
    'MegaLights'      = '\bMegaLights\b'
    'WorldPartition'  = '\bWorldPartition\b'
    'World Partition' = '\bWorld\s+Partition\b'
    'UMG'             = '\bUMG\b'
    'TSR'             = '\bTSR\b'
    'VSM'             = '\bVSM\b'
    'Chaos'           = '\bChaos\b'
    'Verse'           = '\bVerse\b'
    'PCG'             = '\bPCG\b'
}

$excludedFile = @(
    'docs/design/naming.md',
    'scripts/check-names.ps1',
    'THIRD_PARTY_NOTICES.txt'
)

function Test-ExcludedPath([string]$path) {
    if ($path -like 'resources/*') { return $true }
    if ($excludedFile -contains $path) { return $true }
    if ($path -match '^docs/design/.*-notes\.md$') { return $true }
    return $false
}

function Test-CitationLine([string]$text) {
    if ($text -match 'resources/') { return $true }
    if ($text -match '\.(ush|usf|uc|verse):\d') { return $true }
    return $false
}

$violations = New-Object System.Collections.Generic.List[string]

# 1. Filenames (tracked paths, basename only).
$tracked = & git ls-files
foreach ($path in $tracked) {
    if (Test-ExcludedPath $path) { continue }
    $name = Split-Path -Leaf $path
    foreach ($entry in $forbidden.GetEnumerator()) {
        if ($name -match $entry.Value) {
            $violations.Add(("{0}:0: forbidden feature name '{1}' in filename" -f $path, $entry.Key))
        }
    }
}

# 2. Text contents. git grep skips binary files and is fast on the whole tree.
$pathspec = @(
    '.',
    ':(exclude)resources/**',
    ':(exclude)docs/design/naming.md',
    ':(exclude)docs/design/*-notes.md',
    ':(exclude)THIRD_PARTY_NOTICES.txt'
)

foreach ($entry in $forbidden.GetEnumerator()) {
    $matches = & git grep -n -I -i -E --no-color $entry.Value -- @pathspec 2>$null
    if (-not $matches) { continue }
    foreach ($match in $matches) {
        # git grep output: "path:line:text"; split only on the first two colons so
        # Windows drive letters and URLs inside the text stay intact.
        $first = $match.IndexOf(':')
        if ($first -lt 0) { continue }
        $second = $match.IndexOf(':', $first + 1)
        if ($second -lt 0) { continue }
        $path = $match.Substring(0, $first)
        $line = $match.Substring($first + 1, $second - $first - 1)
        $text = $match.Substring($second + 1)
        if (Test-ExcludedPath $path) { continue }
        if (Test-CitationLine $text) { continue }
        $violations.Add(("{0}:{1}: forbidden feature name '{2}': {3}" -f $path, $line, $entry.Key, $text.Trim()))
    }
}

if ($violations.Count -eq 0) {
    Write-Output "check-names: OK (no forbidden feature names outside citations)"
    exit 0
}

foreach ($violation in $violations) {
    Write-Output $violation
}
Write-Output ("check-names: {0} violation(s)" -f $violations.Count)
exit 1
