#include "base/utf.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace dwso {
namespace {

constexpr char32_t kReplacement = 0xFFFD;

bool isHighSurrogate(char16_t unit) { return unit >= 0xD800 && unit <= 0xDBFF; }
bool isLowSurrogate(char16_t unit) { return unit >= 0xDC00 && unit <= 0xDFFF; }

// The property White_Space.
bool isWhiteSpace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

}  // namespace

char32_t decodeUtf8(std::string_view text, size_t& pos) {
    const auto lead = static_cast<uint8_t>(text[pos++]);
    if (lead < 0x80) return lead;

    int trail_count = 0;
    char32_t code = 0;
    // The range of the second byte excludes overlong forms, surrogates and values above U+10FFFF.
    uint8_t low = 0x80;
    uint8_t high = 0xBF;
    if (lead >= 0xC2 && lead <= 0xDF) {
        trail_count = 1;
        code = lead & 0x1Fu;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
        trail_count = 2;
        code = lead & 0x0Fu;
        if (lead == 0xE0) low = 0xA0;
        if (lead == 0xED) high = 0x9F;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
        trail_count = 3;
        code = lead & 0x07u;
        if (lead == 0xF0) low = 0x90;
        if (lead == 0xF4) high = 0x8F;
    } else {
        return kReplacement;
    }

    for (int i = 0; i < trail_count; ++i) {
        if (pos == text.size()) return kReplacement;
        const auto trail = static_cast<uint8_t>(text[pos]);
        if (trail < low || trail > high) return kReplacement;
        code = (code << 6) | (trail & 0x3Fu);
        low = 0x80;
        high = 0xBF;
        ++pos;
    }
    return code;
}

void appendUtf8(std::string& text, char32_t code) {
    if (code < 0x80) {
        text.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
        text.push_back(static_cast<char>(0xC0 | (code >> 6)));
        text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
        text.push_back(static_cast<char>(0xE0 | (code >> 12)));
        text.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
        text.push_back(static_cast<char>(0xF0 | (code >> 18)));
        text.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        text.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

std::string_view trimWhiteSpace(std::string_view text) {
    size_t start = text.size();
    size_t end = 0;
    for (size_t pos = 0; pos < text.size();) {
        const size_t before = pos;
        if (isWhiteSpace(decodeUtf8(text, pos))) continue;
        start = std::min(start, before);
        end = pos;
    }
    return start < end ? text.substr(start, end - start) : std::string_view();
}

bool isUtf8(std::string_view text) {
    for (size_t pos = 0; pos < text.size();) {
        const size_t start = pos;
        // The replacement character can also be in the text itself.
        if (decodeUtf8(text, pos) == kReplacement && text.substr(start, pos - start) != "\xEF\xBF\xBD") return false;
    }
    return true;
}

std::u16string toUtf16(std::string_view text) {
    std::u16string result;
    result.reserve(text.size());
    for (size_t pos = 0; pos < text.size();) {
        const char32_t code = decodeUtf8(text, pos);
        if (code < 0x10000) {
            result.push_back(static_cast<char16_t>(code));
        } else {
            result.push_back(static_cast<char16_t>(0xD800 + ((code - 0x10000) >> 10)));
            result.push_back(static_cast<char16_t>(0xDC00 + ((code - 0x10000) & 0x3FF)));
        }
    }
    return result;
}

std::string toUtf8(std::u16string_view text) {
    std::string result;
    result.reserve(text.size());
    for (size_t pos = 0; pos < text.size(); ++pos) {
        const char16_t unit = text[pos];
        char32_t code = unit;
        if (isHighSurrogate(unit) && pos + 1 < text.size() && isLowSurrogate(text[pos + 1])) {
            ++pos;
            code = 0x10000 + ((static_cast<char32_t>(unit) - 0xD800) << 10) + (text[pos] - 0xDC00u);
        } else if (isHighSurrogate(unit) || isLowSurrogate(unit)) {
            code = kReplacement;
        }

        appendUtf8(result, code);
    }
    return result;
}

}  // namespace dwso
