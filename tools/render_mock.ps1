<#
.SYNOPSIS
  Renders every state linked from design/mock/index.html to a PNG file.

.DESCRIPTION
  Opens each link of index.html in a headless Microsoft Edge or Google Chrome
  at 1120 by 700 CSS px and a scale of 2, one at a time, and writes
  build/look/mock/<page>__<state>.png (for example
  main__theme-dark_view-history.png). Each image must be 2240 by 1400 pixels.
  build/look/mock/states.txt lists the names in the order of the index.

  The browser runs with a profile of its own below build/look, which is removed
  at the end, so a browser that is already open, and its profile, are not used
  or changed. The pages are local files, and the browser is told to reach no
  host. A browser that does not finish within the time limit is ended together
  with the processes that it started.

.PARAMETER Browser
  Path of msedge.exe or chrome.exe. By default Edge and then Chrome are looked
  up in the registry and in the usual install folders.

.PARAMETER Only
  Regular expression. Only images whose name matches are rendered.

.PARAMETER TimeoutSeconds
  Limit for one browser run.

.EXAMPLE
  pwsh -NoProfile -File tools/render_mock.ps1 -Only 'view-history'
#>
#Requires -Version 7
[CmdletBinding()]
param(
    [string]$Browser,
    [string]$Only,
    [int]$TimeoutSeconds = 30
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

$PageWidth = 1120
$PageHeight = 700
$Scale = 2

$root = Split-Path -Parent $PSScriptRoot
$mockDir = Join-Path $root 'design/mock'
$shotDir = Join-Path $root 'build/look/mock'
$profileDir = Join-Path $root "build/look/browser-profile-$([Guid]::NewGuid().ToString('N'))"

function Find-Browser {
    if ($Browser) {
        if (-not (Test-Path -LiteralPath $Browser -PathType Leaf)) { throw "Browser not found: $Browser" }
        return (Resolve-Path -LiteralPath $Browser).Path
    }
    $candidates = @(
        foreach ($exe in 'msedge.exe', 'chrome.exe') {
            foreach ($hive in 'HKLM', 'HKCU') {
                $key = "${hive}:\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\$exe"
                if (Test-Path -LiteralPath $key) { (Get-ItemProperty -LiteralPath $key).'(default)' }
            }
            $folder = if ($exe -eq 'msedge.exe') { 'Microsoft/Edge/Application' } else { 'Google/Chrome/Application' }
            foreach ($base in ${env:ProgramFiles(x86)}, $env:ProgramFiles, $env:LocalAppData) {
                if ($base) { Join-Path $base "$folder/$exe" }
            }
        })
    foreach ($path in $candidates) {
        if ($path -and (Test-Path -LiteralPath $path -PathType Leaf)) { return $path }
    }
    throw 'Neither Microsoft Edge nor Google Chrome was found; pass -Browser <path>.'
}

# Width and height from the IHDR chunk, so the check needs no image library.
function Get-PngSize([string]$Path) {
    $head = [byte[]](Get-Content -LiteralPath $Path -AsByteStream -TotalCount 24)
    if ($head.Count -lt 24 -or $head[1] -ne 0x50 -or $head[2] -ne 0x4E -or $head[3] -ne 0x47) {
        throw "$Path is not a PNG file"
    }
    return ($head[16] * 16777216 + $head[17] * 65536 + $head[18] * 256 + $head[19]),
    ($head[20] * 16777216 + $head[21] * 65536 + $head[22] * 256 + $head[23])
}

# Runs the browser once.
function Invoke-Browser([string[]]$Arguments, [string]$Label) {
    # A profile for each run: a browser that is still closing would take over a second one with the same profile.
    $all = @(
        '--headless=new', '--disable-gpu', '--hide-scrollbars', '--no-first-run', '--no-default-browser-check',
        '--disable-extensions', '--disable-sync', '--disable-background-networking', '--disable-component-update',
        '--disable-breakpad', '--no-proxy-server', '--host-resolver-rules=MAP * ~NOTFOUND',
        '--virtual-time-budget=3000', "--user-data-dir=$(Join-Path $profileDir ([Guid]::NewGuid().ToString('N')))"
    ) + $Arguments
    $quoted = ($all | ForEach-Object { '"' + $_ + '"' }) -join ' '
    # What the browser prints is of use only when it fails.
    $process = Start-Process -FilePath $browserPath -ArgumentList $quoted -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput (Join-Path $profileDir 'out.txt') -RedirectStandardError (Join-Path $profileDir 'err.txt')
    if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
        $process.Kill($true)
        $process.WaitForExit()
        throw "$Label did not finish in $TimeoutSeconds s and was ended"
    }
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) {
        $tail = (Get-Content -LiteralPath (Join-Path $profileDir 'err.txt') -Tail 3) -join ' '
        throw "${Label}: the browser exited with code $($process.ExitCode) $tail"
    }
}

# Renders one window. A wrong size, which a browser gives when it keeps room for a frame of its own, gets one more
# attempt with the window enlarged by the difference.
function Save-Shot([string]$Url, [string]$Png, [string]$Label) {
    $wantWidth = $PageWidth * $Scale
    $wantHeight = $PageHeight * $Scale
    $extraWidth = 0
    $extraHeight = 0
    foreach ($attempt in 1, 2) {
        # A stale file must not pass.
        Remove-Item -LiteralPath $Png -ErrorAction SilentlyContinue
        Invoke-Browser @(
            "--force-device-scale-factor=$Scale",
            "--window-size=$($PageWidth + $extraWidth),$($PageHeight + $extraHeight)",
            "--screenshot=$Png", $Url) $Label
        if (-not (Test-Path -LiteralPath $Png)) { throw "$Label wrote no image" }
        $width, $height = Get-PngSize $Png
        if ($width -eq $wantWidth -and $height -eq $wantHeight) { return }
        $extraWidth = [int][Math]::Ceiling(($wantWidth - $width) / $Scale)
        $extraHeight = [int][Math]::Ceiling(($wantHeight - $height) / $Scale)
    }
    Remove-Item -LiteralPath $Png
    throw "$Label is $width by $height pixels, expected $wantWidth by $wantHeight"
}

# The links of index.html: a page and the state in its hash.
$index = Get-Content -LiteralPath (Join-Path $mockDir 'index.html') -Raw
$links = [ordered]@{}
foreach ($match in [regex]::Matches($index, 'href="([^"#]+)\.html(#[^"]*)?"')) {
    $page = $match.Groups[1].Value
    $hash = $match.Groups[2].Value
    $state = $hash.TrimStart('#') -replace '=', '-' -replace '&', '_'
    $name = if ($state) { "${page}__$state" } else { $page }
    $pagePath = Join-Path $mockDir "$page.html"
    if (-not (Test-Path -LiteralPath $pagePath -PathType Leaf)) { throw "index.html links $page.html, which is missing" }
    $links[$name] = ([Uri]$pagePath).AbsoluteUri + $hash
}
$names = @($links.Keys | Where-Object { -not $Only -or $_ -match $Only })
if ($names.Count -eq 0) { throw 'No link of index.html matches.' }

$browserPath = Find-Browser
New-Item -ItemType Directory -Force $shotDir, $profileDir | Out-Null
# A state that is gone from the index must not stay.
if (-not $Only) { Remove-Item (Join-Path $shotDir '*.png') }
Set-Content -LiteralPath (Join-Path $shotDir 'states.txt') -Value @($links.Keys)
Write-Host "Browser: $browserPath"

$failed = 0
try {
    foreach ($name in $names) {
        try {
            Save-Shot $links[$name] (Join-Path $shotDir "$name.png") $name
            Write-Host "ok   $name"
        } catch {
            $failed++
            Write-Host "FAIL $($_.Exception.Message)"
        }
    }
} finally {
    # A process of the browser can hold a file for a moment after the browser has ended.
    foreach ($try in 1..25) {
        Remove-Item -LiteralPath $profileDir -Recurse -Force -ErrorAction SilentlyContinue
        if (-not (Test-Path -LiteralPath $profileDir)) { break }
        Start-Sleep -Milliseconds 200
    }
    if (Test-Path -LiteralPath $profileDir) { Write-Warning "Could not remove $profileDir" }
}

Write-Host "$($names.Count - $failed) images in $shotDir"
if ($failed -gt 0) {
    Write-Host "$failed failed"
    exit 1
}
exit 0
