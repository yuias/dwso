#include "base/time.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace dwso {
namespace {

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// Moves `pos` past exactly `count` digits and returns their value.
std::optional<int> readDigits(std::string_view text, size_t& pos, int count) {
    int value = 0;
    for (int i = 0; i < count; ++i) {
        if (pos == text.size() || !isDigit(text[pos])) return std::nullopt;
        value = value * 10 + (text[pos++] - '0');
    }
    return value;
}

// Moves `pos` past the next character if it is one of `accepted`.
bool readOneOf(std::string_view text, size_t& pos, std::string_view accepted) {
    if (pos == text.size() || accepted.find(text[pos]) == std::string_view::npos) return false;
    ++pos;
    return true;
}

// Moves `pos` past one of the names, compared without ASCII case, and returns its position in the list.
template <size_t Count>
std::optional<size_t> readName(std::string_view text, size_t& pos, const std::array<std::string_view, Count>& names) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    for (size_t i = 0; i < Count; ++i) {
        if (std::ranges::equal(text.substr(pos, names[i].size()), names[i], {}, lower, lower)) {
            pos += names[i].size();
            return i;
        }
    }
    return std::nullopt;
}

}  // namespace

Timestamp now() { return std::chrono::time_point_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now()); }

std::string formatTimestamp(Timestamp time) {
    using std::chrono::days;
    using std::chrono::seconds;

    const auto whole = std::chrono::floor<seconds>(time);
    const auto date = std::chrono::floor<days>(whole);
    const std::chrono::year_month_day day(date);
    const std::chrono::hh_mm_ss clock(whole - date);
    std::string text = std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}", static_cast<int>(day.year()),
                                   static_cast<unsigned>(day.month()), static_cast<unsigned>(day.day()),
                                   clock.hours().count(), clock.minutes().count(), clock.seconds().count());

    const auto fraction = (time - whole).count();
    if (fraction != 0) {
        if (fraction % 1'000'000 == 0) {
            std::format_to(std::back_inserter(text), ".{:03}", fraction / 1'000'000);
        } else if (fraction % 1'000 == 0) {
            std::format_to(std::back_inserter(text), ".{:06}", fraction / 1'000);
        } else {
            std::format_to(std::back_inserter(text), ".{:09}", fraction);
        }
    }
    text += 'Z';
    return text;
}

std::optional<Timestamp> parseTimestamp(std::string_view text) {
    size_t pos = 0;
    const auto year = readDigits(text, pos, 4);
    if (!year || !readOneOf(text, pos, "-")) return std::nullopt;
    const auto month = readDigits(text, pos, 2);
    if (!month || !readOneOf(text, pos, "-")) return std::nullopt;
    const auto day = readDigits(text, pos, 2);
    if (!day || !readOneOf(text, pos, "Tt ")) return std::nullopt;
    const auto hour = readDigits(text, pos, 2);
    if (!hour || !readOneOf(text, pos, ":")) return std::nullopt;
    const auto minute = readDigits(text, pos, 2);
    if (!minute || !readOneOf(text, pos, ":")) return std::nullopt;
    const auto second = readDigits(text, pos, 2);
    if (!second) return std::nullopt;

    int64_t fraction = 0;
    if (readOneOf(text, pos, ".")) {
        if (pos == text.size() || !isDigit(text[pos])) return std::nullopt;
        // Digits after the ninth are dropped.
        for (int64_t unit = 100'000'000; pos < text.size() && isDigit(text[pos]); unit /= 10) {
            fraction += (text[pos++] - '0') * unit;
        }
    }

    int offset_seconds = 0;
    if (text.substr(pos).starts_with("UTC")) {
        pos += 3;
    } else if (!readOneOf(text, pos, "Zz")) {
        const bool negative = readOneOf(text, pos, "-");
        if (!negative && !readOneOf(text, pos, "+")) return std::nullopt;
        const auto offset_hour = readDigits(text, pos, 2);
        if (!offset_hour) return std::nullopt;
        readOneOf(text, pos, ":");
        const auto offset_minute = readDigits(text, pos, 2);
        if (!offset_minute || *offset_hour > 23 || *offset_minute > 59) return std::nullopt;
        offset_seconds = (*offset_hour * 60 + *offset_minute) * 60 * (negative ? -1 : 1);
    }

    const std::chrono::year_month_day date{std::chrono::year(*year), std::chrono::month(static_cast<unsigned>(*month)),
                                           std::chrono::day(static_cast<unsigned>(*day))};
    if (pos != text.size() || !date.ok() || *hour > 23 || *minute > 59 || *second > 59) return std::nullopt;

    // The days are converted first: minutes and hours have 32 bits, which the years that can be written overflow.
    const std::chrono::seconds since_epoch = std::chrono::seconds(std::chrono::sys_days(date).time_since_epoch()) +
                                             std::chrono::hours(*hour) + std::chrono::minutes(*minute) +
                                             std::chrono::seconds(*second) - std::chrono::seconds(offset_seconds);
    // The whole seconds that leave room for any fraction in the 64 bits of nanoseconds.
    constexpr std::chrono::seconds kLimit = std::chrono::floor<std::chrono::seconds>(Timestamp::duration::max());
    if (since_epoch < -kLimit || since_epoch >= kLimit) return std::nullopt;
    return Timestamp(Timestamp::duration(since_epoch) + Timestamp::duration(fraction));
}

std::optional<Timestamp> parseHttpDate(std::string_view text) {
    constexpr std::array<std::string_view, 7> kWeekdays = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    constexpr std::array<std::string_view, 12> kMonths = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    size_t pos = 0;
    if (!readName(text, pos, kWeekdays) || !readOneOf(text, pos, ",") || !readOneOf(text, pos, " ")) {
        return std::nullopt;
    }
    const auto day = readDigits(text, pos, 2);
    if (!day || !readOneOf(text, pos, " ")) return std::nullopt;
    const auto month = readName(text, pos, kMonths);
    if (!month || !readOneOf(text, pos, " ")) return std::nullopt;
    const auto year = readDigits(text, pos, 4);
    if (!year || !readOneOf(text, pos, " ")) return std::nullopt;
    const size_t clock_start = pos;
    if (!readDigits(text, pos, 2) || !readOneOf(text, pos, ":") || !readDigits(text, pos, 2) ||
        !readOneOf(text, pos, ":") || !readDigits(text, pos, 2)) {
        return std::nullopt;
    }
    const std::string_view clock = text.substr(clock_start, pos - clock_start);
    if (!readOneOf(text, pos, " ")) return std::nullopt;

    std::string offset = "Z";
    if (const std::string_view zone = text.substr(pos); zone != "GMT") {
        size_t digits = 0;
        const std::string_view number = zone.substr(std::min<size_t>(1, zone.size()));
        if (zone.size() != 5 || (zone[0] != '+' && zone[0] != '-') || !readDigits(number, digits, 4)) {
            return std::nullopt;
        }
        offset = std::format("{}{}:{}", zone[0], number.substr(0, 2), number.substr(2));
    }
    // The values are checked there.
    return parseTimestamp(std::format("{:04}-{:02}-{:02}T{}{}", *year, *month + 1, *day, clock, offset));
}

std::chrono::year_month_day localDate(Timestamp time) {
    try {
        const auto local = std::chrono::current_zone()->to_local(std::chrono::floor<std::chrono::seconds>(time));
        return std::chrono::year_month_day(std::chrono::floor<std::chrono::days>(local));
    } catch (const std::runtime_error&) {
        // The time zones of the standard library come from ICU, which fails for a zone of the system that it does not
        // know. Windows still knows the date then.
    }
    return windowsLocalDate(time).value_or(std::chrono::floor<std::chrono::days>(time));
}

}  // namespace dwso
