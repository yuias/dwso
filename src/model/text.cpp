#include "model/text.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <string>
#include <string_view>

#include "base/utf.h"

namespace dwso {

std::string quoted(std::string_view text) {
    std::string result = "\"";
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '\\' || c == '"') {
            result += '\\';
            result += c;
        } else if (c == '\n') {
            result += "\\n";
        } else if (c == '\r') {
            result += "\\r";
        } else if (c == '\t') {
            result += "\\t";
        } else if (c == '\0') {
            result += "\\0";
        } else if (byte < 0x20 || byte == 0x7F) {
            std::format_to(std::back_inserter(result), "\\u{{{:x}}}", byte);
        } else {
            result += c;
        }
    }
    result += '"';
    return result;
}

std::string formatSize(uint64_t bytes) {
    constexpr std::array<std::string_view, 5> kUnits = {"B", "KB", "MB", "GB", "TB"};
    auto size = static_cast<double>(bytes);
    size_t unit = 0;
    for (; size >= 1024.0 && unit + 1 < kUnits.size(); ++unit) size /= 1024.0;
    return unit == 0 ? std::format("{} B", bytes) : std::format("{:.2f} {}", size, kUnits[unit]);
}

std::string formatSpeed(double bytes_per_second) {
    constexpr std::array<std::string_view, 4> kUnits = {"B/s", "KB/s", "MB/s", "GB/s"};
    double speed = bytes_per_second;
    size_t unit = 0;
    for (; speed >= 1024.0 && unit + 1 < kUnits.size(); ++unit) speed /= 1024.0;
    return unit == 0 ? std::format("{:.0f} {}", speed, kUnits[unit]) : std::format("{:.1f} {}", speed, kUnits[unit]);
}

std::string formatDuration(uint64_t seconds) {
    return std::format("{}:{:02}:{:02}", seconds / 3600, seconds % 3600 / 60, seconds % 60);
}

uint8_t percent(uint64_t downloaded, uint64_t total) {
    constexpr uint64_t kMost = 255;
    if (total == 0) return downloaded == 0 ? 0 : kMost;
    const uint64_t whole = downloaded / total;
    if (whole > kMost / 100) return kMost;

    // In integers, because a double gives 28 for 29 of 100. The hundred times the remainder is not computed, since it
    // can be larger than 64 bits hold; the remainder is added a hundred times instead, and the totals are counted.
    const uint64_t rest = downloaded % total;
    uint64_t hundredths = 0;
    uint64_t sum = 0;  // always below total
    for (int i = 0; i < 100; ++i) {
        if (sum >= total - rest) {
            sum -= total - rest;
            ++hundredths;
        } else {
            sum += rest;
        }
    }
    return static_cast<uint8_t>(std::min(whole * 100 + hundredths, kMost));
}

std::string decodeTextFile(std::string_view bytes) {
    if (bytes.starts_with("\xFF\xFE")) {
        std::u16string units;
        // An odd byte at the end is no code unit and is dropped.
        for (size_t at = 2; at + 1 < bytes.size(); at += 2) {
            units += static_cast<char16_t>(static_cast<unsigned char>(bytes[at]) |
                                           static_cast<unsigned char>(bytes[at + 1]) << 8);
        }
        return toUtf8(units);
    }
    if (bytes.starts_with("\xEF\xBB\xBF")) bytes.remove_prefix(3);
    return toUtf8(toUtf16(bytes));
}

}  // namespace dwso
