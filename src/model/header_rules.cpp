#include "model/header_rules.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace dwso {
namespace {

char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

}  // namespace

bool isHeaderName(std::string_view name) {
    constexpr std::string_view kMarks = "!#$%&'*+-.^_`|~";
    return !name.empty() && std::ranges::all_of(name, [&](char c) {
        return (c >= '0' && c <= '9') || (lowerAscii(c) >= 'a' && lowerAscii(c) <= 'z') ||
               kMarks.find(c) != std::string_view::npos;
    });
}

bool isHeaderValue(std::string_view value) {
    return std::ranges::all_of(value, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return (byte >= 32 || c == '\t') && byte != 127;
    });
}

bool isSensitiveHeader(std::string_view name) {
    std::string lower(name);
    std::ranges::transform(lower, lower.begin(), lowerAscii);
    if (lower == "cookie" || lower == "set-cookie") return true;
    // `auth` also covers `authorization` and `proxy-authorization`.
    constexpr std::array<std::string_view, 4> kParts = {"token", "key", "secret", "auth"};
    return std::ranges::any_of(kParts, [&](std::string_view part) { return lower.contains(part); });
}

std::string_view shownHeaderValue(std::string_view name, std::string_view value) {
    return isSensitiveHeader(name) ? "<redacted>" : value;
}

}  // namespace dwso
