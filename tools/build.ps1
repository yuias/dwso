<#
.SYNOPSIS
  Configures, builds and tests one CMake preset.

.DESCRIPTION
  clang takes the Windows SDK and the MSVC standard library from the environment
  of the Visual Studio developer shell. This script enters that shell when it
  does not run inside one already.

.PARAMETER Preset
  Name of the preset in CMakePresets.json.

.PARAMETER Target
  Build targets. All targets when omitted.

.PARAMETER SkipTests
  Build only.

.EXAMPLE
  pwsh -NoProfile -File tools/build.ps1 -Preset release
#>
[CmdletBinding()]
param(
    [ValidateSet('debug', 'release', 'asan')]
    [string]$Preset = 'debug',
    [string[]]$Target = @(),
    [switch]$SkipTests
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

if (-not $env:VSCMD_VER) {
    if (-not (Get-Module -ListAvailable -Name VSSetup)) {
        throw 'The VSSetup module is missing. Install it with: Install-Module VSSetup -Scope CurrentUser'
    }
    Import-Module VSSetup
    $vsInstance = Get-VSSetupInstance | Select-VSSetupInstance -Version '[18.0,19.0)' -Latest
    if ($null -eq $vsInstance) {
        throw 'Visual Studio 18.x (VS 2026) with the Windows SDK was not found.'
    }
    Import-Module (Join-Path $vsInstance.InstallationPath 'Common7/Tools/Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell $vsInstance.InstanceId -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
}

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
    if (-not $SkipTests) { Invoke-Native ctest @('--preset', $Preset) }
} finally {
    Pop-Location
}
