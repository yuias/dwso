<#
.SYNOPSIS
  Configures, builds and tests one CMake preset.

.DESCRIPTION
  Runs inside the Visual Studio developer shell, which tools/devshell.ps1 enters
  when necessary.

.PARAMETER Preset
  Name of the preset in CMakePresets.json.

.PARAMETER Target
  Build targets. All targets when omitted.

.PARAMETER SkipTests
  Build only.

.PARAMETER Programs
  Also runs the tests that start a program, among them dwso.exe. Without it they are left out.

.EXAMPLE
  pwsh -NoProfile -File tools/build.ps1 -Preset release
#>
[CmdletBinding()]
param(
    [ValidateSet('debug', 'release', 'asan')]
    [string]$Preset = 'debug',
    [string[]]$Target = @(),
    [switch]$SkipTests,
    [switch]$Programs
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'devshell.ps1')

function Invoke-Native {
    param([string]$Command, [string[]]$Arguments)
    & $Command @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Command failed (exit code $LASTEXITCODE)" }
}

Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    if ($Preset -eq 'asan') {
        # A program built with the sanitizer loads its runtime DLL, which is not on the search path. Visual
        # Studio's DLL of the same name is, but it does not fit clang's.
        $env:PATH = "$(Split-Path -Parent (clang++ '-print-file-name=clang_rt.asan_dynamic-x86_64.dll'));$env:PATH"
    }
    Invoke-Native cmake @('--preset', $Preset)
    $buildArguments = @('--build', '--preset', $Preset)
    if ($Target.Count -gt 0) { $buildArguments += @('--target') + $Target }
    Invoke-Native cmake $buildArguments
    if (-not $SkipTests) {
        $testArguments = @('--preset', $Preset)
        # The label is given in tests/CMakeLists.txt.
        if (-not $Programs) { $testArguments += @('--label-exclude', '^programs$') }
        Invoke-Native ctest $testArguments
    }
} finally {
    Pop-Location
}
