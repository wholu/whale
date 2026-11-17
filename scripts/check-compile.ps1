param(
    [string]$Path = (Get-Location).Path,
    [string[]]$Files = @(),
    [string]$Base = 'main'
)

# Fast no-link compile check for a lane that is not allowed to run a full build.
# Uses build/windows-x64/compile_commands.json, strips the dependency/output
# flags and runs clang with -fsyntax-only. Catches type/syntax errors in seconds
# per file; linking and tests still happen in the integrator batch.

$ErrorActionPreference = 'Stop'
$Path = (Resolve-Path $Path).Path
$compdb = Join-Path $Path 'build\windows-x64\compile_commands.json'
if (-not (Test-Path $compdb)) {
    Write-Host "[check-compile] missing $compdb; configure once with -Configure (no full build)"
    exit 2
}

if ($Files.Count -eq 0) {
    Push-Location $Path
    try {
        $Files = @(git diff --name-only "$Base..." -- '*.cpp' '*.cc' '*.c' 2>$null)
    } finally {
        Pop-Location
    }
}
if ($Files.Count -eq 0) {
    Write-Host '[check-compile] no changed C/C++ files against the base'
    exit 0
}

$entries = Get-Content $compdb -Raw | ConvertFrom-Json
$byFile = @{}
foreach ($entry in $entries) {
    $key = [IO.Path]::GetFullPath($entry.file).ToLowerInvariant()
    $byFile[$key] = $entry.command
}

$failed = 0
foreach ($file in $Files) {
    $full = if ([IO.Path]::IsPathRooted($file)) { $file } else { Join-Path $Path $file }
    $key = [IO.Path]::GetFullPath($full).ToLowerInvariant()
    if (-not $byFile.ContainsKey($key)) {
        Write-Host "[check-compile] skip (not in compile_commands): $file"
        continue
    }
    $command = $byFile[$key]

    # cmd.exe caps a command line at 8 KiB; test -D-heavy commands exceed it.
    # Fall back to compiling that single object through Ninja, which has no such
    # limit and reuses ccache. This is still a one-file check, not a full build.
    if ($command.Length -gt 7000) {
        $object = [regex]::Match($command, '(?:^|\s)-o\s+"?([^"\s]+)"?').Groups[1].Value
        $buildDir = Join-Path $Path 'build\windows-x64'
        $ninja = $null
        $cache = Join-Path $buildDir 'CMakeCache.txt'
        if (Test-Path $cache) {
            $line = Select-String -Path $cache -Pattern '^CMAKE_MAKE_PROGRAM:FILEPATH=(.+)$' |
                Select-Object -First 1
            if ($line) { $ninja = $line.Matches[0].Groups[1].Value.Trim() }
        }
        if (-not $ninja) {
            $ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source
        }
        if (-not $object -or -not $ninja) {
            Write-Host "[check-compile] FAILED: $file (long command and no Ninja/object)"
            $failed++
            continue
        }
        $object = $object -replace '\\', '/'
        Write-Host "[check-compile] $file (ninja object: $object)"
        & $ninja -C $buildDir $object
        if ($LASTEXITCODE -ne 0) {
            Write-Host "[check-compile] FAILED: $file"
            $failed++
        }
        continue
    }

    # Drop output and dependency-generation flags; keep includes/defines/warnings.
    $command = $command -replace '\s-o\s+"[^"]*"', ''
    $command = $command -replace '\s-o\s+\S+', ''
    $command = $command -replace '\s-MD\s', ' '
    $command = $command -replace '\s-MT\s+\S+', ''
    $command = $command -replace '\s-MF\s+\S+', ''
    $command = $command -replace '\s-c\s+', ' -fsyntax-only '
    Write-Host "[check-compile] $file"
    & cmd /c $command
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[check-compile] FAILED: $file"
        $failed++
    }
}
if ($failed -ne 0) {
    Write-Host "[check-compile] $failed file(s) failed"
    exit 1
}
Write-Host "[check-compile] OK ($($Files.Count) file(s))"
exit 0
