<#
.SYNOPSIS
  Renders every page state linked from design/mock/index.html to a PNG file.

.DESCRIPTION
  Opens each link of index.html in a headless Microsoft Edge or Google Chrome
  at 1120 by 700 CSS px and a scale of 2, one page at a time, and writes
  target/mock-shots/<page>__<state>.png (for example
  main__theme-dark_dialog-add.png). Each image must be 2240 by 1400 pixels.

  A page with data-page="gallery" is longer than a window. It gets a second
  image, <name>-full.png, as tall as the page: the script first asks the page
  for its height (the page writes it to data-full-height on <html> once its
  fonts have loaded) and then renders a window of that height. A page that
  does not report its height fails the run.

  The browser runs with a profile in a new temporary directory, so a browser
  that is already open, and its profile, are not used or changed. A browser
  that does not finish within the time limit is ended: only processes whose
  command line names that temporary profile are stopped, never a process by
  its name. The temporary directory is removed at the end.

  If the browser returns an image of another size, for example because it
  reserves room for its own window frame, the script makes one more attempt
  with the window enlarged by the difference, and fails if the size is still
  wrong. The script runs in Windows PowerShell 5.1 and in PowerShell 7 and
  exits 1 if any page failed.

.PARAMETER Browser
  Path of msedge.exe or chrome.exe. By default Edge and then Chrome are looked
  up in the registry and in the usual install folders.

.PARAMETER Only
  Regular expression. Only images whose name matches are rendered.

.PARAMETER TimeoutSeconds
  Limit for one browser run. Defaults to 30.

.EXAMPLE
  powershell -NoProfile -File tools/render-mock.ps1

.EXAMPLE
  pwsh -NoProfile -File tools/render-mock.ps1 -Only 'gallery'
#>
[CmdletBinding()]
param(
    [string]$Browser,
    [string]$Only,
    [int]$TimeoutSeconds = 30
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$PageWidth = 1120
$PageHeight = 700
$Scale = 2

$repoRoot = Split-Path -Parent $PSScriptRoot
$mockDir = Join-Path $repoRoot 'design\mock'
$shotDir = Join-Path $repoRoot 'target\mock-shots'

function Find-Browser {
    if ($Browser) {
        if (-not (Test-Path -LiteralPath $Browser -PathType Leaf)) {
            throw "Browser not found: $Browser"
        }
        return (Resolve-Path -LiteralPath $Browser).Path
    }
    $candidates = New-Object System.Collections.Generic.List[string]
    foreach ($exe in 'msedge.exe', 'chrome.exe') {
        foreach ($hive in 'HKLM', 'HKCU') {
            $key = "${hive}:\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\$exe"
            if (Test-Path -LiteralPath $key) {
                $default = (Get-ItemProperty -LiteralPath $key).'(default)'
                if ($default) { $candidates.Add([string]$default) }
            }
        }
        $suffix = if ($exe -eq 'msedge.exe') { 'Microsoft\Edge\Application' } else { 'Google\Chrome\Application' }
        foreach ($base in ${env:ProgramFiles(x86)}, $env:ProgramFiles, $env:LocalAppData) {
            if ($base) { $candidates.Add((Join-Path $base "$suffix\$exe")) }
        }
    }
    foreach ($path in $candidates) {
        if (Test-Path -LiteralPath $path -PathType Leaf) { return $path }
    }
    throw 'Neither Microsoft Edge nor Google Chrome was found; pass -Browser <path>.'
}

# Width and height from the IHDR chunk, so the check needs no image library.
function Get-PngSize([string]$Path) {
    $stream = [System.IO.File]::OpenRead($Path)
    try {
        $head = New-Object byte[] 24
        $read = $stream.Read($head, 0, 24)
    } finally {
        $stream.Dispose()
    }
    if ($read -lt 24 -or $head[0] -ne 0x89 -or $head[1] -ne 0x50 -or $head[2] -ne 0x4E -or $head[3] -ne 0x47) {
        throw "$Path is not a PNG file"
    }
    $width = ($head[16] * 16777216) + ($head[17] * 65536) + ($head[18] * 256) + $head[19]
    $height = ($head[20] * 16777216) + ($head[21] * 65536) + ($head[22] * 256) + $head[23]
    return @($width, $height)
}

# Stops the processes whose command line holds the unique profile directory of
# one run. This reaches the helper processes of a browser that has already
# lost its parent, and never a browser the user started.
function Stop-ProfileProcesses([string]$ProfileRoot) {
    $mine = Get-CimInstance -ClassName Win32_Process |
        Where-Object { $_.CommandLine -and $_.CommandLine.Contains($ProfileRoot) }
    foreach ($process in $mine) {
        Stop-Process -Id $process.ProcessId -Force -ErrorAction SilentlyContinue
    }
}

# Runs the browser once. Returns its standard output. Throws when it does not
# finish in time or exits with an error.
function Invoke-Browser([string[]]$Arguments, [string]$Label) {
    $work = Join-Path $script:profileRoot ([Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $work | Out-Null
    $profileDir = Join-Path $work 'profile'
    $stdout = Join-Path $work 'out.txt'
    $stderr = Join-Path $work 'err.txt'
    $all = @(
        '--headless=new', '--disable-gpu', '--hide-scrollbars', '--no-first-run',
        '--no-default-browser-check', '--disable-extensions', '--disable-sync',
        '--disable-background-networking', '--virtual-time-budget=3000',
        "--user-data-dir=$profileDir"
    ) + $Arguments
    # Windows PowerShell 5.1 joins the arguments without quoting them
    $quoted = ($all | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $process = Start-Process -FilePath $script:browserPath -ArgumentList $quoted -PassThru `
        -WindowStyle Hidden -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $null = $process.Handle  # keeps the exit code readable in Windows PowerShell 5.1
    if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
        Stop-ProfileProcesses $work
        Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
        throw "$Label did not finish in $TimeoutSeconds s and was ended"
    }
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) {
        $tail = if (Test-Path -LiteralPath $stderr) { (Get-Content -LiteralPath $stderr -Tail 3) -join ' ' } else { '' }
        throw "${Label}: the browser exited with code $($process.ExitCode) $tail"
    }
    # A helper process may still hold the file for writing, so share it
    $stream = [System.IO.File]::Open($stdout, 'Open', 'Read', 'ReadWrite')
    try {
        return (New-Object System.IO.StreamReader($stream)).ReadToEnd()
    } finally {
        $stream.Dispose()
    }
}

# Renders one window. A wrong size gets one more attempt with the window
# enlarged by the difference.
function Save-Shot([string]$Url, [string]$Png, [int]$Height, [string]$Label) {
    Remove-Item -LiteralPath $Png -ErrorAction SilentlyContinue  # a stale file must not pass
    $wantWidth = $PageWidth * $Scale
    $wantHeight = $Height * $Scale
    $extraWidth = 0
    $extraHeight = 0
    foreach ($attempt in 1, 2) {
        $null = Invoke-Browser @(
            "--force-device-scale-factor=$Scale",
            "--window-size=$($PageWidth + $extraWidth),$($Height + $extraHeight)",
            "--screenshot=$Png", $Url) $Label
        if (-not (Test-Path -LiteralPath $Png)) { throw "$Label wrote no image" }
        $size = Get-PngSize $Png
        if ($size[0] -eq $wantWidth -and $size[1] -eq $wantHeight) { return }
        if ($attempt -eq 1) {
            $extraWidth += [int][Math]::Ceiling(($wantWidth - $size[0]) / $Scale)
            $extraHeight += [int][Math]::Ceiling(($wantHeight - $size[1]) / $Scale)
            Remove-Item -LiteralPath $Png -ErrorAction SilentlyContinue
        }
    }
    Remove-Item -LiteralPath $Png -ErrorAction SilentlyContinue
    throw "$Label is $($size[0]) by $($size[1]) pixels, expected $wantWidth by $wantHeight"
}

# The links of index.html: page file and the state in the hash.
$indexPath = Join-Path $mockDir 'index.html'
if (-not (Test-Path -LiteralPath $indexPath)) { throw "Missing $indexPath" }
$indexText = [System.IO.File]::ReadAllText($indexPath)
$links = New-Object System.Collections.Generic.List[object]
$seen = @{}
foreach ($match in [regex]::Matches($indexText, '(?i)\bhref\s*=\s*"([^"#]+\.html)(#[^"]*)?"')) {
    $page = $match.Groups[1].Value
    $hash = $match.Groups[2].Value
    $key = "$page$hash"
    if ($seen.ContainsKey($key)) { continue }
    $seen[$key] = $true
    $pagePath = Join-Path $mockDir $page
    if (-not (Test-Path -LiteralPath $pagePath -PathType Leaf)) { throw "index.html links $page, which does not exist" }
    $state = $hash.TrimStart('#') -replace '=', '-' -replace '&', '_'
    $name = [System.IO.Path]::GetFileNameWithoutExtension($page)
    if ($state) { $name = "${name}__$state" }
    $links.Add([pscustomobject]@{
        Name = $name
        Url = ([System.Uri]$pagePath).AbsoluteUri + $hash
        Gallery = ([System.IO.File]::ReadAllText($pagePath) -match 'data-page="gallery"')
    })
}
if ($Only) { $links = @($links | Where-Object { $_.Name -match $Only }) }
if ($links.Count -eq 0) { throw 'No link of index.html matches.' }

$script:browserPath = Find-Browser
$script:profileRoot = Join-Path ([System.IO.Path]::GetTempPath()) ('dwso-mock-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $script:profileRoot | Out-Null
New-Item -ItemType Directory -Force -Path $shotDir | Out-Null
Write-Host "Browser: $script:browserPath"

$failures = New-Object System.Collections.Generic.List[string]
$written = New-Object System.Collections.Generic.List[string]
try {
    foreach ($link in $links) {
        $png = Join-Path $shotDir "$($link.Name).png"
        try {
            Save-Shot $link.Url $png $PageHeight $link.Name
            $written.Add($png)
            Write-Host "ok   $($link.Name).png  $($PageWidth * $Scale) x $($PageHeight * $Scale)"
        } catch {
            $failures.Add($_.Exception.Message)
            Write-Host "FAIL $($_.Exception.Message)"
        }
        if (-not $link.Gallery) { continue }

        $fullPng = Join-Path $shotDir "$($link.Name)-full.png"
        try {
            Remove-Item -LiteralPath $fullPng -ErrorAction SilentlyContinue
            $dom = Invoke-Browser @("--window-size=$PageWidth,$PageHeight", '--dump-dom', $link.Url) "$($link.Name) height"
            $found = [regex]::Match($dom, 'data-full-height="(\d+)"')
            if (-not $found.Success) { throw "$($link.Name) did not report data-full-height" }
            $height = [int]$found.Groups[1].Value
            if ($height -lt $PageHeight) { throw "$($link.Name) reports the height $height, less than a window" }
            Save-Shot $link.Url $fullPng $height "$($link.Name)-full"
            $written.Add($fullPng)
            Write-Host "ok   $($link.Name)-full.png  $($PageWidth * $Scale) x $($height * $Scale)"
        } catch {
            $failures.Add($_.Exception.Message)
            Write-Host "FAIL $($_.Exception.Message)"
        }
    }
} finally {
    Stop-ProfileProcesses $script:profileRoot
    for ($try = 0; $try -lt 15; $try++) {
        Remove-Item -LiteralPath $script:profileRoot -Recurse -Force -ErrorAction SilentlyContinue
        if (-not (Test-Path -LiteralPath $script:profileRoot)) { break }
        Start-Sleep -Milliseconds 200
    }
    if (Test-Path -LiteralPath $script:profileRoot) {
        Write-Host "Could not remove the temporary profile directory $script:profileRoot"
    }
}

Write-Host "$($written.Count) images in $shotDir"
if ($failures.Count -gt 0) {
    Write-Host "$($failures.Count) failed"
    exit 1
}
exit 0
