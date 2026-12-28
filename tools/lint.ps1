<#
.SYNOPSIS
  Checks the format and the names of the C++ files.

.DESCRIPTION
  Runs clang-format and clang-tidy, with warnings as errors, over the C++ files
  that git tracks and the new ones it does not ignore. clang-tidy takes the
  compile commands from build/debug, so configure that preset first.

.EXAMPLE
  pwsh -NoProfile -File tools/lint.ps1
#>
[CmdletBinding()]
param()

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'devshell.ps1')

$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    if (-not (Test-Path 'build/debug/compile_commands.json')) {
        throw 'build/debug is not configured. Run tools/build.ps1 first.'
    }

    # Untracked files are included so that a new file is checked before it is committed.
    $files = @(git ls-files --cached --others --exclude-standard -- '*.c' '*.h' '*.cpp' '*.hpp')
    if ($LASTEXITCODE -ne 0) { throw "git ls-files failed (exit code $LASTEXITCODE)" }
    $files = @($files | Where-Object { Test-Path -LiteralPath $_ })
    if ($files.Count -eq 0) { throw 'No C++ files were found.' }

    # For a header clang-tidy takes the flags of a source file with a similar name. Libraries have files with the same
    # names as ours, so it is given the compile commands of this repository only.
    $database = Get-Content 'build/debug/compile_commands.json' -Raw | ConvertFrom-Json
    $ownCommands = @($database | Where-Object { $_.file -notlike '*/externals/*' })
    New-Item -ItemType Directory -Force 'build/lint' | Out-Null
    ConvertTo-Json -InputObject $ownCommands | Set-Content 'build/lint/compile_commands.json'

    $failed = @()

    clang-format --dry-run -Werror @files
    if ($LASTEXITCODE -ne 0) { $failed += 'clang-format' }

    # Headers are passed too: one that no source file includes would otherwise not be checked.
    $results = @($files | ForEach-Object -ThrottleLimit ([Environment]::ProcessorCount) -Parallel {
            Set-Location -LiteralPath $using:root
            $output = clang-tidy -p build/lint --quiet '--warnings-as-errors=*' $_ 2>&1
            [pscustomobject]@{ ExitCode = $LASTEXITCODE; Output = $output }
        })
    # clang-tidy reports the number of suppressed warnings even for a clean file, so only failures are shown.
    $tidyFailures = @($results | Where-Object { $_.ExitCode -ne 0 })
    foreach ($result in $tidyFailures) { $result.Output | ForEach-Object { Write-Host "$_" } }
    if ($tidyFailures.Count -gt 0) { $failed += 'clang-tidy' }

    if ($failed.Count -gt 0) { throw "Lint failed: $($failed -join ', ')" }
    Write-Host "Lint clean: $($files.Count) files."
} finally {
    Pop-Location
}
