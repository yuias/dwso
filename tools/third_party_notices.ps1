#Requires -Version 7.0
<#
.SYNOPSIS
  Writes the licences and notices of the libraries that are in the programs of dwso.

.DESCRIPTION
  The texts come from the submodules below externals/, so that they fit the commits that are built. The script stops
  when a submodule of .gitmodules is not in the list below, or when a file or an excerpt of the list is not found.

.PARAMETER Output
  The file to write.

.EXAMPLE
  pwsh -NoProfile -File tools/third_party_notices.ps1 -Output notices.txt
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Output
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$externals = Join-Path $root 'externals'
$Output = $PSCmdlet.GetUnresolvedProviderPathFromPSPath($Output)

# A text of a library is a whole file, the lines of a file from First to Last, or the Lines given here. The paths are
# below externals/. About says why a text stands where it does. `Programs` is empty for what no program contains.
$unicode = @{
    File  = 'quickjs/libunicode-table.h'
    First = 'UNICODE LICENSE V3'
    Last  = 'authorization of the copyright holder.'
}
$hoehrmann = @{
    File  = 'nghttp2/lib/sfparse.c'
    First = '/* Copyright (c) 2008-2010 Bjoern Hoehrmann <bjoern@hoehrmann.de>'
    Last  = ' * SOFTWARE.'
}
$libraries = @(
    @{ Submodule = 'catch2'; Name = 'Catch2'; Programs = ''; Texts = @() }  # only the tests are linked with it
    @{ Submodule = 'wil'; Name = 'Windows Implementation Libraries (WIL)'; Programs = 'dwso, dwsow, dwso-bridge'
        Texts = @(
            @{ File = 'wil/LICENSE' }
            @{ File = 'wil/ThirdPartyNotices.txt'; First = 'Libc++'; Last = 'THE SOFTWARE.' }
        )
    }
    @{ Submodule = 'asio'; Name = 'Asio'; Programs = 'dwso'; Texts = @(@{ File = 'asio/LICENSE_1_0.txt' }) }
    @{ Submodule = 'zlib'; Name = 'zlib'; Programs = 'dwso'; Texts = @(@{ File = 'zlib/LICENSE' }) }
    @{ Submodule = 'brotli'; Name = 'Brotli'; Programs = 'dwso'; Texts = @(@{ File = 'brotli/LICENSE' }) }
    @{ Submodule = 'zstd'; Name = 'Zstandard'; Programs = 'dwso'; Texts = @(@{ File = 'zstd/LICENSE' }) }
    @{ Submodule = 'nghttp2'; Name = 'nghttp2'; Programs = 'dwso'
        Texts = @(
            @{ File = 'nghttp2/COPYING' }
            @{
                File  = 'nghttp2/lib/sfparse.c'
                First = ' * Copyright (c) 2023 sfparse contributors'
                Last  = ' * WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.'
            }
            $hoehrmann + @{ About = 'It is also that of the UTF-8 decoder of toml++.' }
            @{
                File  = 'nghttp2/lib/nghttp2_extpri.c'
                First = ' * Copyright (c) 2022 nghttp3 contributors'
                Last  = ' * WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.'
            }
            @{
                File  = 'nghttp2/lib/nghttp2_map.c'
                First = ' * Copyright (c) 2017 ngtcp2 contributors'
                Last  = ' * WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.'
            }
        )
    }
    @{ Submodule = 'curl'; Name = 'curl'; Programs = 'dwso'
        Texts = @(
            @{ File = 'curl/COPYING' }
            @{
                File  = 'curl/lib/curlx/inet_ntop.c'
                First = ' * Copyright (C) 1996-2022  Internet Software Consortium.'
                Last  = ' * WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.'
            }
            @{
                File  = 'curl/lib/curlx/inet_pton.c'
                First = '/* Copyright (c) Internet Software Consortium.'
                Last  = ' * SOFTWARE.'
            }
        )
    }
    @{ Submodule = 'abseil-cpp'; Name = 'Abseil'; Programs = 'dwso'; Texts = @(@{ File = 'abseil-cpp/LICENSE' }) }
    @{ Submodule = 're2'; Name = 'RE2'; Programs = 'dwso'
        Texts = @(
            @{ File = 're2/LICENSE' }
            @{
                File  = 're2/util/rune.cc'
                First = ' * The authors of this software are Rob Pike and Ken Thompson.'
                Last  = ' * OF THIS SOFTWARE OR ITS FITNESS FOR ANY PARTICULAR PURPOSE.'
            }
        )
    }
    @{ Submodule = 'ada'; Name = 'Ada'; Programs = 'dwso'; Texts = @(@{ File = 'ada/LICENSE-MIT' }) }
    @{ Submodule = 'spdlog'; Name = 'spdlog'; Programs = 'dwso'; Texts = @(@{ File = 'spdlog/LICENSE' }) }
    @{ Submodule = 'glaze'; Name = 'glaze'; Programs = 'dwso, dwso-bridge'
        Texts = @(
            @{ File = 'glaze/LICENSE' }
            @{
                File  = 'glaze/include/glaze/api/xxh64.hpp'
                First = '// Copyright (c) 2015 Daniel Kirchner'
                Last  = '// THE SOFTWARE.'
            }
        )
    }
    @{ Submodule = 'tomlplusplus'; Name = 'toml++'; Programs = 'dwso'
        Texts = @(
            @{ File = 'tomlplusplus/LICENSE' }
            # toml++ only credits Bjoern Hoehrmann for its UTF-8 decoder. nghttp2 has the text of his licence.
            $hoehrmann + @{ About = 'For its UTF-8 decoder, by Bjoern Hoehrmann.' }
        )
    }
    @{ Submodule = 'argparse'; Name = 'argparse'; Programs = 'dwso'; Texts = @(@{ File = 'argparse/LICENSE' }) }
    @{ Submodule = 'quickjs'; Name = 'QuickJS-ng'; Programs = 'dwso'
        Texts = @(
            @{ File = 'quickjs/LICENSE' }
            @{
                File  = 'quickjs/quickjs-c-atomics.h'
                First = ' * Copyright (c) 2023 Marcin Kolny'
                Last  = ' * THE SOFTWARE.'
            }
            $unicode
        )
    }
    @{ Submodule = 'ftxui'; Name = 'FTXUI'; Programs = 'dwso'; Texts = @(@{ File = 'ftxui/LICENSE' }) }
    # Not a submodule: it comes with the compiler. Its headers carry these two notices.
    @{ Submodule = ''; Name = 'C++ standard library of Microsoft'; Programs = 'dwso, dwsow, dwso-bridge'
        Texts = @(
            $unicode + @{ About = 'For the Unicode data in its headers, and for the Unicode tables of dwso.' }
            # The headers of its threads, which dwso and dwso-bridge use.
            @{
                About  = 'For its threads, in dwso and dwso-bridge.'
                Source = '__msvc_threads_core.hpp'
                Lines  = @(
                    ' * (c) Copyright William E. Kempf 2001'
                    ' *'
                    ' * Permission to use, copy, modify, distribute and sell this'
                    ' * software and its documentation for any purpose is hereby'
                    ' * granted without fee, provided that the above copyright'
                    ' * notice appear in all copies and that both that copyright'
                    ' * notice and this permission notice appear in supporting'
                    ' * documentation. William E. Kempf makes no representations'
                    ' * about the suitability of this software for any purpose.'
                    ' * It is provided "as is" without express or implied warranty.'
                )
            }
        )
    }
)

$modules = Get-Content -LiteralPath (Join-Path $root '.gitmodules') -Raw
$submodules = @([regex]::Matches($modules, '(?m)^\s*path = externals/(\S+)') | ForEach-Object { $_.Groups[1].Value })
$unlisted = @($submodules | Where-Object { $_ -cnotin $libraries.Submodule })
if ($unlisted.Count -gt 0) {
    throw ".gitmodules names libraries that the list of this script lacks: $($unlisted -join ', ')"
}

$rule = '-' * 79
$out = [System.Text.StringBuilder]::new()
[void]$out.Append(@'
Third-party notices of dwso

The programs of dwso contain code and data of the libraries below. Each section names the programs that have it and
gives the texts that come with it, each under the file it is taken from. The licence of dwso itself is in LICENSE.

'@.ReplaceLineEndings("`n"))

# A text that is printed already, word for word, is referred to by the library that it stands under.
$printed = [System.Collections.Generic.Dictionary[string, string]]::new([System.StringComparer]::Ordinal)
foreach ($library in $libraries) {
    if (-not $library.Programs) { continue }
    [void]$out.Append("`n$rule`n$($library.Name)`nIn: $($library.Programs)`n$rule`n")
    foreach ($item in $library.Texts) {
        if ($item.ContainsKey('Lines')) {
            $from = $item.Source
            $text = $item.Lines -join "`n"
        } else {
            $from = $item.File -replace '^[^/]+/', ''
            $path = Join-Path $externals $item.File
            if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
                throw "$($library.Name): the file $($item.File) is missing below $externals"
            }
            $lines = [System.IO.File]::ReadAllText($path) -split "`r?`n"
            if ($item.ContainsKey('First')) {
                # Array.IndexOf compares whole lines and minds the case.
                $first = [Array]::IndexOf($lines, $item.First)
                $last = if ($first -ge 0) { [Array]::IndexOf($lines, $item.Last, $first) } else { -1 }
                if ($last -lt 0) {
                    throw "$($library.Name): the excerpt of $($item.File) that begins with '$($item.First)' is missing"
                }
                $lines = $lines[$first..$last]
            }
            $text = ($lines -join "`n").TrimEnd().TrimStart("`n")
        }
        [void]$out.Append("`n[$from]`n")
        if ($item.ContainsKey('About')) { [void]$out.Append("$($item.About)`n") }
        if ($printed.ContainsKey($text)) {
            [void]$out.Append("`nThe same text as under $($printed[$text]).`n")
        } else {
            $printed.Add($text, $library.Name)
            [void]$out.Append("`n$text`n")
        }
    }
}

[System.IO.File]::WriteAllText($Output, $out.ToString())
