#include "base/uuid.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <string_view>

namespace dwso {
namespace {

std::optional<int> hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return std::nullopt;
}

bool isHyphenBefore(size_t byte) { return byte == 4 || byte == 6 || byte == 8 || byte == 10; }

}  // namespace

Uuid Uuid::random() {
    std::random_device device;
    Uuid uuid;
    for (size_t i = 0; i < uuid.bytes.size(); i += sizeof(uint32_t)) {
        const uint32_t word = device();
        std::memcpy(&uuid.bytes[i], &word, sizeof(word));
    }
    uuid.bytes[6] = static_cast<uint8_t>((uuid.bytes[6] & 0x0F) | 0x40);  // version 4
    uuid.bytes[8] = static_cast<uint8_t>((uuid.bytes[8] & 0x3F) | 0x80);  // variant of RFC 9562
    return uuid;
}

std::optional<Uuid> Uuid::parse(std::string_view text) {
    constexpr std::string_view kUrnPrefix = "urn:uuid:";
    const auto to_lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    if (text.size() == 38 && text.front() == '{' && text.back() == '}') {
        text = text.substr(1, 36);
    } else if (text.size() == 45 && std::ranges::equal(text.substr(0, kUrnPrefix.size()), kUrnPrefix, {}, to_lower)) {
        text.remove_prefix(kUrnPrefix.size());
    }
    const bool hyphenated = text.size() == 36;
    if (!hyphenated && text.size() != 32) return std::nullopt;

    Uuid uuid;
    size_t pos = 0;
    for (size_t i = 0; i < uuid.bytes.size(); ++i) {
        if (hyphenated && isHyphenBefore(i) && text[pos++] != '-') return std::nullopt;
        const auto high = hexValue(text[pos++]);
        const auto low = hexValue(text[pos++]);
        if (!high || !low) return std::nullopt;
        uuid.bytes[i] = static_cast<uint8_t>(*high * 16 + *low);
    }
    return uuid;
}

std::string Uuid::text() const {
    std::string result;
    result.reserve(36);
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (isHyphenBefore(i)) result += '-';
        std::format_to(std::back_inserter(result), "{:02x}", bytes[i]);
    }
    return result;
}

}  // namespace dwso
