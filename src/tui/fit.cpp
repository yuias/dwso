#include "tui/fit.h"

#include <cstddef>
#include <ftxui/screen/string.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "base/graphemes.h"
#include "base/utf.h"

namespace dwso {
namespace {

constexpr std::string_view kEllipsis = "…";
// From this width on, what follows the last dot is a part of the name and no extension.
constexpr int kLongExtension = 10;

// The characters at the front of the text that fit into `columns`; one that is too wide is left out whole.
std::string headOf(std::string_view text, int columns) {
    size_t end = 0;
    int width = 0;
    for (const size_t next : graphemeBoundaries(text)) {
        width += ftxui::string_width(text.substr(end, next - end));
        if (width > columns) break;
        end = next;
    }
    return std::string(text.substr(0, end));
}

}  // namespace

std::string drawable(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (size_t pos = 0; pos < text.size();) {
        const char32_t code = decodeUtf8(text, pos);
        const bool control = code < 0x20 || (code >= 0x7F && code <= 0x9F);
        if (!control && code != 0x2028 && code != 0x2029) appendUtf8(result, code);
    }
    return result;
}

std::string fitText(std::string_view text, int columns) {
    std::string shown = drawable(text);
    if (columns <= 0) return {};
    if (ftxui::string_width(shown) <= columns) return shown;
    return headOf(shown, columns - 1).append(kEllipsis);
}

std::string fitName(std::string_view name, int columns) {
    const std::string shown = drawable(name);
    const size_t dot = shown.rfind('.');
    if (dot != std::string::npos && ftxui::string_width(shown) > columns) {
        const std::string_view extension = std::string_view(shown).substr(dot);
        const int width = ftxui::string_width(extension);
        if (width < kLongExtension && width + 1 < columns) {
            return headOf(std::string_view(shown).substr(0, dot), columns - width - 1)
                    .append(kEllipsis)
                    .append(extension);
        }
    }
    return fitText(shown, columns);
}

}  // namespace dwso
