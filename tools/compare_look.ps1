<#
.SYNOPSIS
  Writes a page with the pictures of the mock and of the program side by side.

.DESCRIPTION
  Renders the states of the mock with tools/render_mock.ps1, builds
  dwso_ui_trial and lets it draw the same states into build/look/dwso, and
  writes build/look/compare.html. The page opens from the file system. It names
  the states of the mock that the program has no picture of. The pictures are
  judged by eye: only their sizes are compared.

.PARAMETER Preset
  The CMake preset that dwso_ui_trial is built with.

.PARAMETER Browser
  Passed to tools/render_mock.ps1.

.EXAMPLE
  pwsh -NoProfile -File tools/compare_look.ps1
#>
#Requires -Version 7
[CmdletBinding()]
param(
    [ValidateSet('debug', 'release')]
    [string]$Preset = 'debug',
    [string]$Browser
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$lookDir = Join-Path $root 'build/look'
$mockDir = Join-Path $lookDir 'mock'
$ourDir = Join-Path $lookDir 'dwso'

& (Join-Path $PSScriptRoot 'render_mock.ps1') -Browser $Browser
if ($LASTEXITCODE -ne 0) { throw 'The mock could not be rendered.' }

& (Join-Path $PSScriptRoot 'build.ps1') -Preset $Preset -Target dwso_ui_trial -SkipTests
New-Item -ItemType Directory -Force $ourDir | Out-Null
Remove-Item (Join-Path $ourDir '*.png')
& (Join-Path $root "build/$Preset/bin/dwso_ui_trial.exe") --shots $ourDir
if ($LASTEXITCODE -ne 0) { throw "dwso_ui_trial failed (exit code $LASTEXITCODE)" }

# Width and height as the IHDR chunk of a PNG file holds them.
function Get-PngSize([string]$Path) {
    return [Convert]::ToHexString([byte[]](Get-Content -LiteralPath $Path -AsByteStream -TotalCount 24), 16, 8)
}

# The order of the index, which begins with the main window in both themes among what the program draws.
$states = @(Get-Content -LiteralPath (Join-Path $mockDir 'states.txt'))
$unknown = @(Get-ChildItem (Join-Path $ourDir '*.png') | Where-Object { $_.BaseName -notin $states })
if ($unknown.Count -gt 0) { throw "The mock has no state $($unknown.BaseName -join ', ')" }
$pairs = @($states | Where-Object { Test-Path -LiteralPath (Join-Path $ourDir "$_.png") })
$missing = @($states | Where-Object { $_ -notin $pairs })
if ($pairs.Count -eq 0) { throw 'The program drew no state.' }

$body = foreach ($name in $pairs) {
    if ((Get-PngSize (Join-Path $mockDir "$name.png")) -ne (Get-PngSize (Join-Path $ourDir "$name.png"))) {
        throw "The two pictures of $name differ in size."
    }
    "<h2 id=`"$name`">$name</h2>"
    "<div class=`"pair`"><a href=`"mock/$name.png`"><img src=`"mock/$name.png`" alt=`"mock`"></a>" +
    "<a href=`"dwso/$name.png`"><img src=`"dwso/$name.png`" alt=`"dwso`"></a></div>"
}

# Both columns are equally wide, so the two pictures of a state have the same scale at any width of the browser.
$page = @"
<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>dwso: mock and program</title>
<style>
body { margin: 0; padding: 0 16px 16px; background: #808080; color: #000; font: 14px "Segoe UI", sans-serif; }
h2 { font-size: 14px; margin: 24px 0 4px; }
.pair { display: grid; grid-template-columns: 1fr 1fr; gap: 8px; max-width: 2248px; }
.head { position: sticky; top: 0; padding: 8px 0; background: #808080; font-weight: 600; }
img { display: block; width: 100%; }
</style>
</head>
<body>
<p>Without a picture of the program: $($missing -join ', ')</p>
<div class="pair head"><span>mock</span><span>dwso</span></div>
$($body -join "`n")
</body>
</html>
"@
$out = Join-Path $lookDir 'compare.html'
Set-Content -LiteralPath $out -Value $page -Encoding utf8
Write-Host "$($pairs.Count) pairs, $($missing.Count) states without a picture of the program: $out"
exit 0
