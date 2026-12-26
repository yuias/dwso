<#
.SYNOPSIS
  Enters the Visual Studio developer shell unless the process is inside one already.

.DESCRIPTION
  clang takes the Windows SDK and the MSVC standard library from the environment
  of the Visual Studio developer shell. Dot-source this script from scripts that
  run clang.
#>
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
