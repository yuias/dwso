#include "model/naming.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "base/utf.h"

namespace dwso {
namespace {

constexpr size_t kMaxUnits = 255;  // of one name on NTFS
constexpr uint32_t kMaxCounter = 10'000;

size_t utf16Length(std::string_view text) {
    size_t units = 0;
    for (size_t pos = 0; pos < text.size();) units += decodeUtf8(text, pos) < 0x10000 ? 1 : 2;
    return units;
}

// The longest start of the text with at most `units` UTF-16 units. A character of two units is not cut.
std::string_view start(std::string_view text, size_t units) {
    size_t end = 0;
    for (size_t pos = 0; pos < text.size(); end = pos) {
        const size_t width = decodeUtf8(text, pos) < 0x10000 ? 1 : 2;
        if (width > units) break;
        units -= width;
    }
    return text.substr(0, end);
}

// Where the extension begins with its dot: a name whose only dot is the first
// character has none. The size of the name when there is no extension.
size_t extensionStart(std::string_view name) {
    const size_t dot = name.rfind('.');
    return dot == std::string_view::npos || dot == 0 ? name.size() : dot;
}

bool isDeviceName(std::string_view name) {
    constexpr std::array<std::string_view, 22> kDevices = {
            "CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
            "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    const std::string_view base = name.substr(0, name.find('.'));
    const auto upper = [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; };
    return std::ranges::any_of(kDevices,
                               [&](std::string_view device) { return std::ranges::equal(base, device, {}, upper); });
}

}  // namespace

std::string sanitizeFilename(std::string_view name) {
    std::string result;
    result.reserve(name.size());
    for (size_t pos = 0; pos < name.size();) {
        const char32_t c = decodeUtf8(name, pos);
        const bool control = c < 0x20 || (c >= 0x7F && c <= 0x9F);
        const bool refused = c < 0x80 && std::string_view(R"(<>:"/\|?*)").contains(static_cast<char>(c));
        appendUtf8(result, control || refused ? U'_' : c);
    }

    while (true) {
        // Before the check for a device, so that `NUL ` is caught.
        result.erase(result.find_last_not_of(" .") + 1);
        if (isDeviceName(result)) result.insert(0, 1, '_');
        if (result.empty()) return "_";
        if (utf16Length(result) <= kMaxUnits) return result;

        // The extension is kept. The shortened name goes through the checks again, because the cut can leave a space
        // or a dot at the end, or the name of a device in front of a long extension.
        const size_t dot = extensionStart(result);
        const std::string_view extension = std::string_view(result).substr(dot);
        const size_t extension_units = utf16Length(extension);
        const std::string_view stem = std::string_view(result).substr(0, dot);
        std::string shortened(start(stem, kMaxUnits - std::min(extension_units, kMaxUnits)));
        shortened += extension;
        result = start(shortened, kMaxUnits);
    }
}

std::string filenameFromUrl(std::string_view url) {
    std::string_view name = url.substr(url.rfind('/') + 1);  // npos + 1 is the start
    name = name.substr(0, name.find('?'));
    return std::string(name.empty() ? std::string_view("download") : name);
}

std::optional<std::string> candidateName(std::string_view name, int64_t unix_ms, uint32_t number) {
    if (number == 0) return std::string(name);
    if (number > kMaxCounter + 1) return std::nullopt;

    std::string suffix = std::format("[{}]", unix_ms);
    if (number > 1) suffix += std::format("({})", number - 1);

    const size_t dot = extensionStart(name);
    std::string_view stem = name.substr(0, dot);
    std::string_view extension = name.substr(dot);
    // An extension that leaves no room for the stem is shortened with it.
    if (utf16Length(extension) + suffix.size() >= kMaxUnits) {
        stem = name;
        extension = {};
    }
    std::string result(start(stem, kMaxUnits - suffix.size() - utf16Length(extension)));
    result += suffix;
    result += extension;
    return result;
}

}  // namespace dwso
