#include "base/time.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <string_view>

namespace dwso {
namespace {

using std::chrono::nanoseconds;

Timestamp at(int hour, int minute, int second, nanoseconds fraction = {}) {
    return std::chrono::sys_days(std::chrono::year(2024) / 1 / 2) + std::chrono::hours(hour) +
           std::chrono::minutes(minute) + std::chrono::seconds(second) + fraction;
}

TEST_CASE("A time is written with the fewest groups of digits that lose nothing, and read back") {
    const auto check = [](Timestamp time, std::string_view text) {
        CHECK(formatTimestamp(time) == text);
        CHECK(parseTimestamp(text) == time);
    };
    check(at(3, 4, 5), "2024-01-02T03:04:05Z");
    check(at(3, 4, 5, nanoseconds(120'000'000)), "2024-01-02T03:04:05.120Z");
    check(at(3, 4, 5, nanoseconds(123'456'000)), "2024-01-02T03:04:05.123456Z");
    check(at(3, 4, 5, nanoseconds(123'456'700)), "2024-01-02T03:04:05.123456700Z");
    check(at(23, 59, 59, nanoseconds(1)), "2024-01-02T23:59:59.000000001Z");
    check(Timestamp(nanoseconds(-500'000'000)), "1969-12-31T23:59:59.500Z");
}

TEST_CASE("A time is read from the other forms and converted to UTC") {
    CHECK(parseTimestamp("2024-01-02T12:04:05+09:00") == at(3, 4, 5));
    CHECK(parseTimestamp("2024-01-02T01:34:05-0130") == at(3, 4, 5));
    CHECK(parseTimestamp("2024-01-01T23:04:05-04:00") == at(3, 4, 5));
    CHECK(parseTimestamp("2024-01-02t03:04:05z") == at(3, 4, 5));
    CHECK(parseTimestamp("2024-01-02 03:04:05UTC") == at(3, 4, 5));
    CHECK(parseTimestamp("2024-01-02T03:04:05.5Z") == at(3, 4, 5, nanoseconds(500'000'000)));
    CHECK(parseTimestamp("2024-01-02T03:04:05.1234567899Z") == at(3, 4, 5, nanoseconds(123'456'789)));
}

TEST_CASE("Texts that are not a time are refused") {
    for (const std::string_view text : {
                 "",
                 "2024-01-02",
                 "2024-01-02T03:04:60Z",        // second 60
                 "2024-13-02T03:04:05Z",        // month 13
                 "2024-02-30T03:04:05Z",        // 30 February
                 "2024-01-02T24:04:05Z",        // hour 24
                 "2024-01-02T03:60:05Z",        // minute 60
                 "2024-01-02T03:04:05",         // no offset
                 "2024-01-02T03:04:05.Z",       // no digit after the point
                 "2024-01-02T03:04:05Z ",       // text after it
                 "2024-01-02T03:04:05+09:00x",  // text after it
                 "2024-01-02T03:04:05+24:00",
                 "2024-01-02T03:04:05+09:60",
                 "2024-01-02T03:04:05+09",
                 "2024-1-02T03:04:05Z",  // a field of one digit
                 "2024-01-02_03:04:05Z",
                 "+2024-01-02T03:04:05Z",
         }) {
        INFO(text);
        CHECK_FALSE(parseTimestamp(text));
    }
}

TEST_CASE("A time outside the range of a timestamp is refused") {
    CHECK(parseTimestamp("1677-09-21T00:12:44Z"));
    CHECK(parseTimestamp("2262-04-11T23:47:15.999999999Z"));
    CHECK_FALSE(parseTimestamp("1677-09-21T00:12:43Z"));
    CHECK_FALSE(parseTimestamp("2262-04-11T23:47:16Z"));
    CHECK_FALSE(parseTimestamp("2262-04-11T23:47:15-00:01"));  // outside only after the offset
    CHECK_FALSE(parseTimestamp("0000-01-01T00:00:00Z"));
    CHECK_FALSE(parseTimestamp("9999-12-31T23:59:59Z"));
}

TEST_CASE("The present time survives writing and reading") {
    const Timestamp time = now();
    CHECK(parseTimestamp(formatTimestamp(time)) == time);
}

}  // namespace
}  // namespace dwso
