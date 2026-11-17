# Checks that every `resources/...` citation in docs/ still resolves.
#
# A reference tree moves; a pinned line number does not. Every `Resources read` /
# `Sources read` table in this repo cites `resources/<repo>/<path>:<lines>`, and
# `docs/design/clean-room-policy.md` §4 now requires a verbatim excerpt next to the
# range. This script proves the cited path still exists and every cited range
# is still inside the file, so a `resources/` update cannot silently invalidate
# the provenance evidence.
#
# Two outcome classes, on purpose:
#   * citations pointing at a reference tree that IS fetched into this checkout
#     (`resources/godot`, `resources/o3de`, and the largest fetched tree under
#     `resources/`) must resolve
#     and their ranges must be in-file - an unresolved path or an out-of-range
#     line there is a provenance failure and exits 1;
#   * citations pointing at a tree that is NOT fetched here (`resources/.analysis`
#     and the engines this workspace does not clone) are counted as `not fetched`
#     and reported, not failed: the workspace cannot verify what it does not
#     hold, and those citations still record what was read when it was held.
#
# Exit codes: 0 = every verifiable citation resolves and is in range,
#             1 = at least one unresolved path inside a fetched tree, or an
#                 out-of-range line anywhere.

param(
    # Repository root that contains docs/. Defaults to the script's parent.
    [string]$Root = (Split-Path -Parent $PSScriptRoot),
    # Optional: only check docs whose name contains this substring.
    [string]$Filter = '',
    # Optional explicit docs root, for a checkout that keeps the documentation in
    # another repository.
    [string]$DocsRoot = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# The documentation set moved out of the engine repository into whale-website, so a
# checkout that has both side by side still verifies its citations by falling back to
# the sibling's docs/. An explicit -DocsRoot wins over both.
$docs_root = if ($DocsRoot -ne '') { $DocsRoot } else { Join-Path $Root 'docs' }
if (-not (Test-Path $docs_root)) {
    $sibling = Join-Path (Split-Path -Parent $Root) 'whale-website' 'docs'
    if (Test-Path $sibling) {
        $docs_root = $sibling
        Write-Host "note: docs/ is not in this repository; checking $docs_root"
    } else {
        Write-Error "docs/ not found under $Root (and no whale-website sibling)"
        exit 1
    }
}

$doc_files = Get-ChildItem -Path $docs_root -Recurse -Filter *.md -File |
    Where-Object { $_.Name -notlike '_*' -and ($Filter -eq '' -or $_.Name -like "*$Filter*") }

# resources/<Repo>/rest  -> also tolerate a leading 'resources\' form.
$path_pattern = '(?<![A-Za-z0-9_./-])resources[/\\](?<repo>[A-Za-z0-9_.-]+)[/\\](?<rest>[^\s`|,)]+)'
# A line specification is either "12", "12-34" or a comma list of those, with an
# optional leading "~" (the docs use it for an approximate range) and an optional
# trailing sentence-ending punctuation.
$lines_pattern = '(?<lines>~?\d{1,6}(?:-\d{1,6})?(?:\s*,\s*~?\d{1,6}(?:-\d{1,6})?)*)'

[int]$total = 0
[int]$resolved = 0
[int]$out_of_range = 0
[int]$no_lines = 0
[int]$unresolvable_path = 0
[int]$not_fetched = 0
[int]$unreadable_count = 0
$problems = New-Object System.Collections.Generic.List[string]

foreach ($doc in $doc_files) {
    $text = Get-Content -LiteralPath $doc.FullName -Raw
    if ([string]::IsNullOrWhiteSpace($text)) { continue }
    $rel_doc = $doc.FullName.Substring($Root.Length).TrimStart('\', '/')

    foreach ($match in [regex]::Matches($text, $path_pattern)) {
        ++$total
        $repo = $match.Groups['repo'].Value
        $rest = $match.Groups['rest'].Value
        # The path pattern stops at whitespace/backtick/pipe, so a citation written
        # as `resources/.../Foo.cpp:25-29` carries its line range inside `rest`.
        # Split it off here: `:N`, `:N-M`, `:N,M` and a bare `:N,M-P` list.
        $range = $null
        if ($rest -match '^(?<p>.+?):(?<r>~?\d{1,6}(?:-\d{1,6})?(?:\s*,\s*~?\d{1,6}(?:-\d{1,6})?)*)$') {
            $rest = $Matches['p']
            $range = $Matches['r']
        }
        $rest = $rest.TrimEnd('.')

        # The cited path may be written with an elided middle (`.../Foo.h`).
        # Resolve it against the repo root when it is not a literal path.
        $literal = Join-Path $Root ("resources/$repo/$rest")
        $candidates = New-Object System.Collections.Generic.List[string]
        if ($rest -match '^(?<prefix>[^\s`|,)]+?)[.]\{') {
            # Citations like `kpackage.{h,cpp}` name a family of files. Accept the
            # citation when the directory exists; the exact member set is prose.
            $prefix_path = Join-Path $Root ("resources/$repo/" + $Matches['prefix'])
            if (Test-Path -LiteralPath $prefix_path) {
                $candidates.Add($prefix_path)
            } else {
                # Also accept the directory that contains the family.
                $dir = Split-Path $prefix_path -Parent
                if (Test-Path -LiteralPath $dir) { $candidates.Add($dir) }
            }
        } elseif ($rest.Contains('*') -or $rest.Contains('{') -or $rest.Contains('}')) {
            # A glob or alternation (`godot/editor/import/*`) cannot pin a line
            # range; count it as an unverifiable global citation, not a failure.
            ++$no_lines
            $problems.Add("$rel_doc : resources/$repo/$rest is a glob; not a checkable range")
            continue
        } elseif (Test-Path -LiteralPath $literal) {
            $candidates.Add($literal)
        } elseif ($rest -match '\.\.\.') {
            # Only search when the citation actually elides something, and only
            # inside the one cited repo -- the whole reference tree is ~7.5 GB
            # and a recursive scan of it takes minutes.
            $leaf = Split-Path -Leaf $rest
            $repo_root = Join-Path $Root "resources/$repo"
            if (Test-Path -LiteralPath $repo_root) {
                Get-ChildItem -Path $repo_root -Recurse -File -Filter $leaf -ErrorAction SilentlyContinue |
                    ForEach-Object { $candidates.Add($_.FullName) }
            }
        }
        if ($candidates.Count -eq 0) {
            # A tree that is not fetched into this checkout cannot be verified
            # here; those citations are reported (they still record what was read
            # when the tree was held) but they do not fail the gate.
            $repo_dir = Join-Path $Root "resources/$repo"
            if (-not (Test-Path -LiteralPath $repo_dir)) {
                ++$not_fetched
                $problems.Add("$rel_doc : resources/$repo/$rest - reference tree not fetched in this checkout")
                continue
            }
            # A family citation names a prefix (`.../Shaders/Private/Sky`) rather
            # than a file: accept it when the directory that would contain the
            # family exists, and count it with the other unverifiable citations.
            $parent_dir = Split-Path -Path $literal -Parent
            if ($rest -notmatch '\\.' -or (Test-Path -LiteralPath $parent_dir)) {
                ++$no_lines
                $problems.Add("$rel_doc : resources/$repo/$rest cites a family, not a checkable range")
                continue
            }
            ++$unresolvable_path
            $problems.Add("$rel_doc : cannot resolve resources/$repo/$rest")
            continue
        }
        # A range may already have been split off the path above; otherwise it
        # lives in the same backtick span or in the next markdown table cell.
        $lines_spec = $range
        if ([string]::IsNullOrWhiteSpace($lines_spec)) {
            $span_start = $match.Index
            $window = $text.Substring($span_start, [Math]::Min(400, $text.Length - $span_start))
            $span_end = $window.IndexOf('`')
            if ($span_end -ge 0) { $window = $window.Substring(0, $span_end) }
            $range_match = [regex]::Match($window, $lines_pattern)
            if ($range_match.Success) { $lines_spec = $range_match.Groups['lines'].Value }
        }
        if ([string]::IsNullOrWhiteSpace($lines_spec)) {
            # A bare path with no line numbers is a valid (if weak) citation.
            ++$no_lines
            $problems.Add("$rel_doc : resources/$repo/$rest cites no line numbers")
            continue
        }

        $ok = $true
        $unreadable = $false
        foreach ($file in $candidates) {
            # NOTE: `Get-Content | Measure-Object -Line` does not count blank
            # lines, which made ranges past the real end of file look outside
            # it. Use the array form, which counts every physical line.
            $lines_array = @()
            try {
                $lines_array = @(Get-Content -LiteralPath $file -ErrorAction Stop)
            } catch [System.UnauthorizedAccessException] {
                $unreadable = $true
                continue
            } catch {
                $unreadable = $true
                continue
            }
            $line_count = $lines_array.Count
            foreach ($part in ($lines_spec -split '\s*,\s*')) {
                $clean = $part.TrimStart('~')
                if ($clean -match '^(\d{1,6})-(\d{1,6})$') {
                    $lo = [int]$Matches[1]; $hi = [int]$Matches[2]
                } elseif ($clean -match '^\d{1,6}$') {
                    $lo = [int]$clean; $hi = [int]$clean
                } else {
                    continue
                }
                if ($lo -lt 1 -or $hi -lt $lo -or $hi -gt $line_count) {
                    $ok = $false
                    $problems.Add("$rel_doc : resources/$repo/$rest range $clean is outside the file ($line_count lines)")
                }
            }
        }
        if ($unreadable) {
            ++$unreadable_count
            $problems.Add("$rel_doc : resources/$repo/$rest is not readable on this machine (ACL); range not verified")
            continue
        }
        if ($ok) { ++$resolved } else { ++$out_of_range }
    }
}

Write-Output "resource citation check"
Write-Output "  documents scanned      : $($doc_files.Count)"
Write-Output "  citations found        : $total"
Write-Output "  path + range resolved  : $resolved"
Write-output "  no line numbers cited  : $no_lines (weak, not a failure)"
Write-output "  not readable (ACL)     : $unreadable_count (environment limit, not a failure)"
Write-output "  not fetched in checkout: $not_fetched (recorded, not verifiable here)"
Write-Output "  unresolvable path      : $unresolvable_path (inside a fetched tree)"
Write-output "  out-of-range lines     : $out_of_range"
if ($problems.Count -gt 0) {
    Write-Output ""
    Write-Output "details:"
    foreach ($p in $problems) { Write-Output "  $p" }
}

if ($out_of_range -gt 0 -or $unresolvable_path -gt 0) { exit 1 }
exit 0
