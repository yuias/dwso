#Requires -Version 7.0
<#
.SYNOPSIS
  Makes the archive of dwso and checks it.

.DESCRIPTION
  Builds the programs, copies them with the documents into build/package, adds the notices of the libraries and writes
  dwso-<version>-<commit>.zip. The archive is then read again and checked: its entries, the paths in them, the programs
  and the links of the documents. An archive that fails a check is deleted.

  Apart from the build, nothing is written outside build/package and the output directory. A running dwso is not
  touched.

.PARAMETER Preset
  release, which needs a tree without changes. debug is for trying this script: changes only give a warning, and the
  name of the archive ends in -debug.

.PARAMETER SkipBuild
  Packs the programs as they are built. They must be those of the current commit.

.PARAMETER OutputDir
  Directory of the archive. A relative path starts at the repository.

.EXAMPLE
  pwsh -NoProfile -File tools/package.ps1
#>
[CmdletBinding()]
param(
    [ValidateSet('debug', 'release')]
    [string]$Preset = 'release',
    [switch]$SkipBuild,
    [string]$OutputDir = 'dist'
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

. (Join-Path $PSScriptRoot 'devshell.ps1')  # llvm-readobj comes with clang

$root = Split-Path -Parent $PSScriptRoot

$programs = 'dwso', 'dwsow', 'dwso-bridge'
$bin = "$root/build/$Preset/bin"
# The content of the archive: each entry and the file of the repository that it is a copy of.
$sources = [ordered]@{}
foreach ($program in $programs) { $sources["$program.exe"] = "build/$Preset/bin/$program.exe" }
foreach ($file in @(
        'README.md'
        'LICENSE'
        'docs/CLI.md'
        'docs/Configuration.md'
        'docs/Keybindings.md'
        'docs/Script.md'
        'docs/images/main-window.png'
        'examples/config.example.toml'
        'examples/scripts/error_notifier.js'
        'examples/scripts/filename_cleanup.js'
        'examples/scripts/pixiv.js'
        'examples/scripts/progress_logger.js'
        'locales/en.toml'
        'locales/ja.toml'
        'chrome-extension/manifest.json'
        'chrome-extension/background.js'
        'chrome-extension/README.md'
    )) { $sources[$file] = $file }
$notices = 'THIRD-PARTY-NOTICES.txt'
$entries = @($sources.Keys) + $notices

$changes = @(git -C $root --no-optional-locks status --porcelain)
if ($LASTEXITCODE -ne 0) { throw "git status failed (exit code $LASTEXITCODE)" }
if ($changes.Count -gt 0) {
    if ($Preset -eq 'release') {
        throw "The tree has changes, so the commit would not describe the archive:`n$($changes -join "`n")"
    }
    Write-Warning 'The tree has changes, so the commit in the name does not describe the whole content.'
}

if (-not $SkipBuild) {
    try {
        # The target of dwso-bridge.exe has an underscore.
        & "$root/tools/build.ps1" -Preset $Preset -Target dwso, dwsow, dwso_bridge -SkipTests
    } catch {
        # Windows does not let the linker replace a program that runs. Opening it for writing shows that without doing
        # anything to the process.
        $open = @(foreach ($program in $programs) {
                $path = "$bin/$program.exe"
                if (-not (Test-Path -LiteralPath $path)) { continue }
                try { [System.IO.File]::Open($path, 'Open', 'Write', 'ReadWrite').Dispose() }
                catch [System.IO.IOException] { $path }
            })
        if ($open.Count -eq 0) { throw }
        throw ("The build failed, and $($open -join ', ') cannot be linked because it is open. " +
            "End that program and run this again, or pass -SkipBuild. ($_)")
    }
}

$found = Select-String -LiteralPath "$root/build/$Preset/CMakeCache.txt" -Pattern '^CMAKE_PROJECT_VERSION:STATIC=(.+)$'
$version = $found.Matches[0].Groups[1].Value
$commit = git -C $root rev-parse --short HEAD
if ($LASTEXITCODE -ne 0) { throw "git rev-parse failed (exit code $LASTEXITCODE)" }
$suffix = if ($Preset -eq 'debug') { '-debug' } else { '' }
$name = "dwso-$version-$commit$suffix.zip"
$OutputDir = [System.IO.Path]::GetFullPath($OutputDir, $root)
$archive = Join-Path $OutputDir $name
# A run that fails must not leave an archive of an earlier one that looks like its result.
if (Test-Path -LiteralPath $archive) { Remove-Item -LiteralPath $archive }
# --version ends before a config directory is looked for, so it starts nothing.
$said = & "$bin/dwso.exe" --version
if ($LASTEXITCODE -ne 0 -or $said -cne "dwso $version ($commit)") {
    throw "$bin/dwso.exe --version says '$said', not 'dwso $version ($commit)'. Build the programs again."
}
$manifest = (Get-Content -LiteralPath "$root/chrome-extension/manifest.json" -Raw | ConvertFrom-Json).version
if ($manifest -cne $version) {
    throw "chrome-extension/manifest.json has version '$manifest', and CMakeLists.txt has '$version'."
}

$work = "$root/build/package"
$stage = "$work/stage"
$unpacked = "$work/unpacked"
if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
foreach ($entry in $sources.Keys) {
    New-Item -ItemType Directory -Force (Split-Path -Parent "$stage/$entry") | Out-Null
    Copy-Item -LiteralPath "$root/$($sources[$entry])" -Destination "$stage/$entry"
}
& "$root/tools/third_party_notices.ps1" -Output "$stage/$notices"

# The same input gives the same archive: the entries are sorted byte by byte, and each has the time of the commit.
$seconds = git -C $root log -1 --format=%ct
if ($LASTEXITCODE -ne 0) { throw "git log failed (exit code $LASTEXITCODE)" }
$time = [System.DateTimeOffset]::FromUnixTimeSeconds([long]$seconds)
$staged = [string[]]@(Get-ChildItem -LiteralPath $stage -Recurse -File -Force |
        ForEach-Object { [System.IO.Path]::GetRelativePath($stage, $_.FullName).Replace('\', '/') })
[Array]::Sort($staged, [System.StringComparer]::Ordinal)
# It is written below build/package and leaves it only when it has passed.
$packed = "$work/$name"
$zip = [System.IO.Compression.ZipFile]::Open($packed, 'Create')
try {
    foreach ($entry in $staged) {
        $record = $zip.CreateEntry($entry, 'Optimal')
        $record.LastWriteTime = $time
        $stream = $record.Open()
        $bytes = [System.IO.File]::ReadAllBytes("$stage/$entry")
        try { $stream.Write($bytes, 0, $bytes.Length) } finally { $stream.Dispose() }
    }
} finally {
    $zip.Dispose()
}

# What is checked from here on is what the archive holds.
$findings = [System.Collections.Generic.List[string]]::new()
$zip = [System.IO.Compression.ZipFile]::OpenRead($packed)
try {
    $held = @($zip.Entries.FullName)
} finally {
    $zip.Dispose()
}
[System.IO.Compression.ZipFile]::ExtractToDirectory($packed, $unpacked)

foreach ($entry in $held) {
    if ($entry -cnotin $entries) { $findings.Add("${entry}: is not in the list of this script") }
    if ($entry -like 'config/*') {
        $findings.Add("${entry}: is below config/, which dwso would take for its config directory")
    }
}
foreach ($entry in $entries) {
    if ($entry -cnotin $held) { $findings.Add("${entry}: is missing") }
}

# Latin-1 makes one character of each byte, so that a search for text is a search for bytes, without regard to case.
$latin1 = [System.Text.Encoding]::Latin1
$needles = @(foreach ($path in $root, $env:USERPROFILE) {
        foreach ($separator in '/', '\', '\\') {
            $spelled = $path -replace '[\\/]+', $separator
            foreach ($encoding in [System.Text.Encoding]::UTF8, [System.Text.Encoding]::Unicode) {
                @{ Path = $spelled; Encoding = $encoding; Bytes = $latin1.GetString($encoding.GetBytes($spelled)) }
            }
        }
    })
foreach ($entry in $held) {
    $data = $latin1.GetString([System.IO.File]::ReadAllBytes("$unpacked/$entry"))
    foreach ($needle in $needles) {
        $at = $data.IndexOf($needle.Bytes, [System.StringComparison]::OrdinalIgnoreCase)
        while ($at -ge 0) {
            # A debug program names its symbol file by the full path.
            $allowed = $false
            if ($Preset -eq 'debug') {
                $tail = $data.Substring($at, [Math]::Min(2000, $data.Length - $at))
                $text = $needle.Encoding.GetString($latin1.GetBytes($tail))
                $allowed = ($text -split '[\x00\r\n]')[0] -like '*.pdb'
            }
            if (-not $allowed) {
                $findings.Add("${entry}: contains the path $($needle.Path) as $($needle.Encoding.WebName)")
                break
            }
            $at = $data.IndexOf($needle.Bytes, $at + 1, [System.StringComparison]::OrdinalIgnoreCase)
        }
    }
}

foreach ($program in $programs) {
    $path = "$unpacked/$program.exe"
    if (-not (Test-Path -LiteralPath $path)) { continue }  # reported as missing
    $read = @(llvm-readobj --coff-imports $path)
    if ($LASTEXITCODE -ne 0) {
        $findings.Add("$program.exe: llvm-readobj cannot read it")
        continue
    }
    if ('Arch: x86_64' -cnotin $read) { $findings.Add("$program.exe: is not an x64 program") }
    foreach ($line in $read) {
        # Not api-ms-win-crt: these names stand for the universal C runtime, which Windows has.
        if ($line -match '^\s*Name: ((vcruntime|msvcp|ucrtbased|clang_rt).*)$') {
            $findings.Add("$program.exe: imports $($Matches[1]), a C runtime or sanitizer that the archive lacks")
        }
    }
    $info = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($path)
    if ($info.FileVersion -cne $version -or $info.ProductVersion -cne $version) {
        $findings.Add("$program.exe: has the version '$($info.FileVersion)' in its resource, not '$version'")
    }
}

foreach ($entry in $held) {
    if ($entry -notlike '*.md') { continue }
    # What looks like a link inside code is none.
    $prose = (Get-Content -LiteralPath "$unpacked/$entry" -Raw) -replace '(?ms)^```.*?^```', '' -replace '`[^`\n]*`', ''
    foreach ($match in [regex]::Matches($prose, '\]\(([^)\s]+)')) {
        $target = $match.Groups[1].Value
        if ($target -match '^([a-z][a-z0-9+.-]*:|#)') { continue }
        # Resolved as a browser does. The directory `root` shows a link that leaves the archive.
        $resolved = [uri]::new([uri]"http://archive/root/$entry", ($target -split '#')[0]).AbsolutePath
        $linked = [uri]::UnescapeDataString($resolved)
        if (-not $linked.StartsWith('/root/') -or $linked.Substring(6) -cnotin $held) {
            $findings.Add("${entry}: links to $target, which is not in the archive")
        }
    }
}

if ($findings.Count -gt 0) {
    Remove-Item -LiteralPath $packed
    Write-Host "The archive failed its checks and was deleted:"
    foreach ($finding in $findings) { Write-Host "  $finding" }
    exit 1
}

New-Item -ItemType Directory -Force $OutputDir | Out-Null
Move-Item -LiteralPath $packed -Destination $archive
Write-Host $archive
Write-Host "$((Get-Item -LiteralPath $archive).Length) bytes"
Write-Host "SHA-256 $((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant())"
