#include "shell/windows/drop_data.h"

#include <windows.h>

#include <ole2.h>
#include <shlobj_core.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utility>

#include "base/utf.h"

namespace dwso {
namespace {

// Against a source whose list of formats never ends.
constexpr int kMaxFormats = 512;
// A stream is read in pieces of this size and in at most this many calls, so that one that gives a few bytes for each
// call cannot hold the window.
constexpr size_t kStreamPiece = size_t{64} * 1024;
constexpr int kMaxStreamReads = 1024;

constexpr DWORD kMedia = TYMED_HGLOBAL | TYMED_ISTREAM;

struct FormatIds {
    // 0 when Windows refuses the name; the format is never found then.
    CLIPFORMAT url = static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(L"UniformResourceLocatorW"));
    CLIPFORMAT moz_url = static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(L"text/x-moz-url"));
    CLIPFORMAT url_narrow = static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(L"UniformResourceLocator"));
};

const FormatIds& formatIds() {
    static const FormatIds ids;
    return ids;
}

// The formats of the data object in the media that are read here, as it lists them.
std::vector<FORMATETC> offeredFormats(IDataObject& data) {
    wil::com_ptr_nothrow<IEnumFORMATETC> list;
    if (FAILED(data.EnumFormatEtc(DATADIR_GET, &list)) || !list) return {};
    std::vector<FORMATETC> offered;
    for (int i = 0; i < kMaxFormats; ++i) {
        FORMATETC item{};
        ULONG fetched = 0;
        if (list->Next(1, &item, &fetched) != S_OK || fetched != 1) break;
        if (item.ptd != nullptr) ::CoTaskMemFree(std::exchange(item.ptd, nullptr));
        item.tymed &= kMedia;
        if (item.tymed != 0 && item.cfFormat != 0) offered.push_back(item);
    }
    return offered;
}

const FORMATETC* find(const std::vector<FORMATETC>& offered, CLIPFORMAT format) {
    const auto found = std::ranges::find(offered, format, &FORMATETC::cfFormat);
    return format == 0 || found == offered.end() ? nullptr : &*found;
}

// The first bytes of a format, at most kMaxDropBytes, and whether there is more behind them.
struct Block {
    std::string bytes{};
    bool more = false;
};

std::optional<Block> readGlobal(HGLOBAL memory) {
    // The size of the memory is only an upper bound of the data in it.
    const size_t size = ::GlobalSize(memory);
    const void* const locked = ::GlobalLock(memory);
    if (locked == nullptr) return std::nullopt;
    const auto unlock = wil::scope_exit([memory] { ::GlobalUnlock(memory); });
    return Block{.bytes = std::string(static_cast<const char*>(locked), std::min(size, kMaxDropBytes)),
                 .more = size > kMaxDropBytes};
}

std::optional<Block> readStream(IStream& stream) {
    // A source may hand over a stream that is not at its start.
    if (FAILED(stream.Seek({}, STREAM_SEEK_SET, nullptr))) return std::nullopt;
    Block block;
    for (int i = 0; i < kMaxStreamReads; ++i) {
        const size_t start = block.bytes.size();
        block.bytes.resize(start + kStreamPiece);
        ULONG got = 0;
        const HRESULT result = stream.Read(block.bytes.data() + start, static_cast<ULONG>(kStreamPiece), &got);
        block.bytes.resize(start + std::min<size_t>(got, kStreamPiece));
        if (FAILED(result)) return std::nullopt;
        block.more = block.bytes.size() > kMaxDropBytes;
        if (got == 0 || block.more) {
            if (block.more) block.bytes.resize(kMaxDropBytes);
            return block;
        }
    }
    return std::nullopt;
}

std::optional<Block> readFormat(IDataObject& data, const FORMATETC& offered) {
    FORMATETC request = offered;
    STGMEDIUM medium{};
    if (FAILED(data.GetData(&request, &medium))) return std::nullopt;
    const auto release = wil::scope_exit([&medium] { ::ReleaseStgMedium(&medium); });
    if (medium.tymed == TYMED_HGLOBAL && medium.hGlobal != nullptr) return readGlobal(medium.hGlobal);
    if (medium.tymed == TYMED_ISTREAM && medium.pstm != nullptr) return readStream(*medium.pstm);
    return std::nullopt;  // another medium, which nothing here reads
}

bool terminated(std::string_view bytes, bool wide) {
    if (!wide) return bytes.find('\0') != std::string_view::npos;
    for (size_t i = 0; i + 1 < bytes.size(); i += 2) {
        if (bytes[i] == '\0' && bytes[i + 1] == '\0') return true;
    }
    return false;
}

std::u16string unitsOf(std::string_view bytes) {
    std::u16string units(bytes.size() / sizeof(char16_t), u'\0');
    std::memcpy(units.data(), bytes.data(), units.size() * sizeof(char16_t));
    return units;
}

std::u16string fromCodePage(std::string_view bytes, UINT code_page) {
    if (bytes.empty() || bytes.size() > INT_MAX) return {};
    const int size = static_cast<int>(bytes.size());
    const int length = ::MultiByteToWideChar(code_page, 0, bytes.data(), size, nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<size_t>(length), L'\0');
    ::MultiByteToWideChar(code_page, 0, bytes.data(), size, wide.data(), length);
    return {wide.begin(), wide.end()};
}

}  // namespace

std::string wideDropText(std::string_view bytes) {
    const std::u16string units = unitsOf(bytes);
    return toUtf8(std::u16string_view(units).substr(0, units.find(u'\0')));
}

std::string narrowDropText(std::string_view bytes, UINT code_page) {
    return toUtf8(fromCodePage(bytes.substr(0, bytes.find('\0')), code_page));
}

std::vector<std::filesystem::path> droppedPaths(std::string_view bytes, UINT code_page) {
    DROPFILES header{};
    if (bytes.size() < sizeof(header)) return {};
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.pFiles < sizeof(header) || header.pFiles > bytes.size()) return {};
    const std::string_view list = bytes.substr(header.pFiles);

    std::vector<std::filesystem::path> paths;
    // The list is names with a terminator each, and an empty one at its end.
    const auto split = [&paths](const auto& names, const auto& path_of) {
        using Char = std::remove_cvref_t<decltype(names)>::value_type;
        for (size_t start = 0; start < names.size();) {
            const size_t end = names.find(Char{}, start);
            if (end == names.npos || end == start) break;
            paths.emplace_back(path_of(names.substr(start, end - start)));
            start = end + 1;
        }
    };
    if (header.fWide != FALSE) {
        split(unitsOf(list), [](const std::u16string& name) { return std::filesystem::path(name); });
    } else {
        split(list,
              [code_page](std::string_view name) { return std::filesystem::path(fromCodePage(name, code_page)); });
    }
    return paths;
}

bool offersDrop(IDataObject& data) {
    const FormatIds& ids = formatIds();
    const std::vector<FORMATETC> offered = offeredFormats(data);
    return std::ranges::any_of(
            std::array<CLIPFORMAT, 6>{ids.url, ids.moz_url, CF_HDROP, CF_UNICODETEXT, CF_TEXT, ids.url_narrow},
            [&offered](CLIPFORMAT format) { return find(offered, format) != nullptr; });
}

DroppedData readDrop(IDataObject& data, UINT code_page) {
    const FormatIds& ids = formatIds();
    const std::vector<FORMATETC> offered = offeredFormats(data);
    DroppedData dropped;
    // False when the format is not offered or cannot be read, so that another can stand for it.
    const auto read = [&](CLIPFORMAT format, bool wide, std::optional<std::string>& into) {
        const FORMATETC* const found = find(offered, format);
        if (found == nullptr) return false;
        const std::optional<Block> block = readFormat(data, *found);
        if (!block) return false;
        if (block->more && !terminated(block->bytes, wide)) {
            ++dropped.too_large;
            return true;
        }
        std::string text = wide ? wideDropText(block->bytes) : narrowDropText(block->bytes, code_page);
        if (!text.empty()) into = std::move(text);
        return true;
    };
    read(ids.url, true, dropped.url);
    read(ids.moz_url, true, dropped.moz_url);
    if (!read(CF_UNICODETEXT, true, dropped.text)) read(CF_TEXT, false, dropped.text);
    read(ids.url_narrow, false, dropped.url_narrow);

    if (const FORMATETC* const found = find(offered, CF_HDROP)) {
        if (const std::optional<Block> block = readFormat(data, *found)) {
            if (block->more) {
                ++dropped.too_large;
            } else {
                dropped.paths = droppedPaths(block->bytes, code_page);
                if (dropped.paths.size() > kMaxDropPaths) {
                    dropped.skipped_paths = dropped.paths.size() - kMaxDropPaths;
                    dropped.paths.resize(kMaxDropPaths);
                }
            }
        }
    }
    return dropped;
}

}  // namespace dwso
