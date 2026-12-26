<#
.SYNOPSIS
  Builds dwso in release mode and packages it as dwso-<version>-<hash>.zip.

.DESCRIPTION
  Builds the release binaries with "cargo build --release", stages
  them with the docs, examples, locales and the Chrome extension, and zips the
  staged files at the archive root.

  <version> is the version of the "dwso" package, which every workspace member
  inherits from the workspace Cargo.toml, and <hash> is the output of
  "git rev-parse --short HEAD" ("unknown" when git or the repository is not
  available). The staged manifest.json of the Chrome extension gets the same
  version; the tracked file is not modified.

  The archive never contains a config/ directory: dwso treats <exe_dir>/config
  as its live config directory, so shipping one would turn every extracted
  archive into an accidental portable install.

  The script runs in Windows PowerShell 5.1 and in PowerShell 7. dwso runs on
  Windows only, so the script does not handle other hosts.

.PARAMETER OutputDir
  Directory that receives the archive. A relative path is relative to the
  repository root. Defaults to "dist".

.PARAMETER SkipBuild
  Package the binaries that a previous release build left in the cargo target
  directory instead of building them again.

.EXAMPLE
  powershell -NoProfile -File tools/build-release.ps1

.EXAMPLE
  pwsh -NoProfile -File tools/build-release.ps1 -SkipBuild
#>
[CmdletBinding()]
param(
    [string]$OutputDir = 'dist',
    [switch]$SkipBuild
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$hasGit = [bool](Get-Command git -ErrorAction SilentlyContinue)

Push-Location $root
try {
    # Windows PowerShell 5.1 raises an error for native stderr output when
    # $ErrorActionPreference is Stop, so native commands run under Continue
    # and are checked through $LASTEXITCODE.
    $ErrorActionPreference = 'Continue'
    $metadataJson = cargo metadata --no-deps --format-version 1
    $metadataExit = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    if ($metadataExit -ne 0) { throw "cargo metadata failed (exit code $metadataExit)" }
    $metadata = ($metadataJson -join "`n") | ConvertFrom-Json

    $packages = @($metadata.packages | Where-Object { $_.name -eq 'dwso' })
    if ($packages.Count -ne 1) { throw "Expected exactly one package named 'dwso', found $($packages.Count)" }
    $version = $packages[0].version
    if ($version -notmatch '^[A-Za-z0-9._+~-]+$') {
        throw "Version '$version' may contain only letters, digits and . _ + ~ -"
    }
    $binDir = Join-Path $metadata.target_directory 'release'

    $hash = $null
    $dirty = $null
    if ($hasGit) {
        $ErrorActionPreference = 'Continue'
        $hash = "$(git rev-parse --short HEAD 2>$null)".Trim()
        if ($LASTEXITCODE -ne 0) { $hash = $null }
        $dirty = git status --porcelain 2>$null
        if ($LASTEXITCODE -ne 0) { $dirty = $null }
        $ErrorActionPreference = 'Stop'
    }
    if (-not $hash) {
        Write-Host "[warn] git rev-parse failed; using 'unknown' as the hash" -ForegroundColor Yellow
        $hash = 'unknown'
    }
    if ($dirty) {
        Write-Host "[warn] working tree is dirty; the hash '$hash' does not describe the packaged code" -ForegroundColor Yellow
    }

    $name = "dwso-$version-$hash"

    if ($SkipBuild) {
        Write-Host '[info] skipping build' -ForegroundColor Cyan
    } else {
        Write-Host '[info] cargo build --release' -ForegroundColor Cyan
        $ErrorActionPreference = 'Continue'
        cargo build --release
        $buildExit = $LASTEXITCODE
        $ErrorActionPreference = 'Stop'
        if ($buildExit -ne 0) { throw "cargo build failed (exit code $buildExit)" }
    }

    $outputPath = if ([System.IO.Path]::IsPathRooted($OutputDir)) { $OutputDir } else { Join-Path $root $OutputDir }
    $stagingDir = Join-Path $outputPath $name
    $archivePath = Join-Path $outputPath "$name.zip"

    New-Item -ItemType Directory -Force -Path $outputPath | Out-Null
    if (Test-Path -LiteralPath $stagingDir) { Remove-Item -Recurse -Force -LiteralPath $stagingDir }
    if (Test-Path -LiteralPath $archivePath) { Remove-Item -Force -LiteralPath $archivePath }

    Write-Host "[info] packaging $name" -ForegroundColor Cyan
    try {
        New-Item -ItemType Directory -Force -Path $stagingDir | Out-Null

        # dwso-bridge.exe must sit next to dwso.exe: "dwso bridge install"
        # looks in the directory of the dwso executable. dwsow.exe starts the
        # dwso.exe beside it.
        foreach ($bin in @('dwso.exe', 'dwsow.exe', 'dwso-bridge.exe')) {
            $src = Join-Path $binDir $bin
            if (-not (Test-Path -LiteralPath $src -PathType Leaf)) {
                throw "Missing build output: $src (run without -SkipBuild)"
            }
            Copy-Item -LiteralPath $src -Destination $stagingDir
        }

        Copy-Item -LiteralPath (Join-Path $root 'README.md') -Destination $stagingDir
        Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination $stagingDir

        $docsDir = Join-Path $stagingDir 'docs'
        New-Item -ItemType Directory -Force -Path $docsDir | Out-Null
        Copy-Item -Path (Join-Path $root 'docs/*.md') -Destination $docsDir
        Copy-Item -LiteralPath (Join-Path $root 'docs/images') -Destination $docsDir -Recurse

        $examplesDir = Join-Path $stagingDir 'examples'
        $scriptsDir = Join-Path $examplesDir 'scripts'
        New-Item -ItemType Directory -Force -Path $scriptsDir | Out-Null
        Copy-Item -LiteralPath (Join-Path $root 'examples/config.example.toml') -Destination $examplesDir
        Copy-Item -Path (Join-Path $root 'examples/scripts/*.js') -Destination $scriptsDir

        # Templates for the per-message overrides in <config-dir>/locales;
        # dwso does not read them from beside the executable.
        $localesDir = Join-Path $stagingDir 'locales'
        New-Item -ItemType Directory -Force -Path $localesDir | Out-Null
        Copy-Item -Path (Join-Path $root 'locales/*.toml') -Destination $localesDir

        # The tracked manifest is left alone; only the staged copy gets the
        # release version.
        $extSrc = Join-Path $root 'tools/chrome-extension'
        $extDest = Join-Path $stagingDir 'chrome-extension'
        New-Item -ItemType Directory -Force -Path $extDest | Out-Null
        foreach ($file in @('background.js', 'README.md')) {
            Copy-Item -LiteralPath (Join-Path $extSrc $file) -Destination $extDest
        }
        $manifest = [System.IO.File]::ReadAllText((Join-Path $extSrc 'manifest.json'))
        $versionField = '("version"\s*:\s*")[^"]*(")'
        if ([regex]::Matches($manifest, $versionField).Count -ne 1) {
            throw 'manifest.json must contain exactly one "version" field'
        }
        $manifest = [regex]::Replace($manifest, $versionField, { param($m) $m.Groups[1].Value + $version + $m.Groups[2].Value })
        [System.IO.File]::WriteAllText((Join-Path $extDest 'manifest.json'), $manifest, (New-Object System.Text.UTF8Encoding($false)))

        # Entries are added one by one because CreateFromDirectory writes
        # backslash separators in Windows PowerShell 5.1 (.NET Framework).
        Add-Type -AssemblyName System.IO.Compression
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [System.IO.Compression.ZipFile]::Open($archivePath, [System.IO.Compression.ZipArchiveMode]::Create)
        try {
            $prefixLength = $stagingDir.TrimEnd('\', '/').Length + 1
            foreach ($file in Get-ChildItem -LiteralPath $stagingDir -Recurse -File | Sort-Object FullName) {
                $entryName = $file.FullName.Substring($prefixLength).Replace('\', '/')
                [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                    $zip, $file.FullName, $entryName, [System.IO.Compression.CompressionLevel]::Optimal)
            }
        } finally {
            $zip.Dispose()
        }

        $zip = [System.IO.Compression.ZipFile]::OpenRead($archivePath)
        try {
            $bad = @($zip.Entries | Where-Object { $_.FullName -match '(^|[\\/])config[\\/]' })
        } finally {
            $zip.Dispose()
        }
        if ($bad.Count -gt 0) {
            Remove-Item -Force -LiteralPath $archivePath
            throw "Archive contains a config/ entry ($($bad[0].FullName)); refusing to ship it"
        }
    } finally {
        if (Test-Path -LiteralPath $stagingDir) { Remove-Item -Recurse -Force -LiteralPath $stagingDir }
    }

    Write-Host "[done] $archivePath" -ForegroundColor Green
} finally {
    Pop-Location
}
