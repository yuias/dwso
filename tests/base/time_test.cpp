#include "base/time.h"

#include <windows.h>

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <format>
#include <string>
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

TEST_CASE("An HTTP date is read, with GMT or a numeric offset") {
    CHECK(parseHttpDate("Wed, 21 Oct 2015 07:28:00 GMT") == Timestamp(std::chrono::seconds(1'445'412'480)));
    CHECK(parseHttpDate("Tue, 02 Jan 2024 03:04:05 GMT") == at(3, 4, 5));
    CHECK(parseHttpDate("Tue, 02 Jan 2024 12:04:05 +0900") == at(3, 4, 5));
    CHECK(parseHttpDate("Tue, 02 Jan 2024 01:34:05 -0130") == at(3, 4, 5));
    CHECK(parseHttpDate("Sun, 02 Jan 2024 03:04:05 GMT") == at(3, 4, 5));  // it was a Tuesday
    CHECK(parseHttpDate("tue, 02 jan 2024 03:04:05 GMT") == at(3, 4, 5));
}

TEST_CASE("Other texts are no HTTP date") {
    for (const std::string_view text : {
                 "",
                 "not a date",
                 "2015-10-21T07:28:00Z",
                 "Wed, 21 Oct 2015 07:28:00",
                 "Wed, 21 Oct 2015 07:28:00 UTC",
                 "Wed, 21 Oct 2015 07:28:00 GMT ",
                 "Wed, 21 Oct 2015 07:28:00 +09:00",
                 "Wed, 21 Oct 2015 07:28:00 +09000",
                 "Wed, 21 Oct 2015 07:28:00 +090a",
                 "Wed, 21 Oct 2015 07:28:00 0900",
                 "Wed, 21 Oct 2015 07:28:00 +",
                 "Wed, 21 Oct 2015 07:28:00 +2400",
                 "Wed, 21 Oct 2015 24:28:00 GMT",
                 "Wed, 32 Oct 2015 07:28:00 GMT",
                 "Wed, 30 Feb 2015 07:28:00 GMT",
                 "Wed, 21 Foo 2015 07:28:00 GMT",
                 "Xyz, 21 Oct 2015 07:28:00 GMT",
                 "21 Oct 2015 07:28:00 GMT",
                 "Wed, 1 Oct 2015 07:28:00 GMT",
                 "Wed, 21 Oct 15 07:28:00 GMT",
                 "Wed, 21 Oct 9999 07:28:00 GMT",
                 "Wednesday, 21-Oct-15 07:28:00 GMT",
                 "Wed Oct 21 07:28:00 2015",
         }) {
        INFO(text);
        CHECK_FALSE(parseHttpDate(text));
    }
}

// Both ways of asking for the time zone give the same date, also around midnight in any zone.
TEST_CASE("The local date is the one that Windows gives") {
    for (const int month : {1, 7}) {
        for (int hour = 0; hour < 24; ++hour) {
            const Timestamp time = std::chrono::sys_days(std::chrono::year(2024) / month / 1) +
                                   std::chrono::hours(hour) + std::chrono::minutes(30);
            INFO(formatTimestamp(time));
            const SYSTEMTIME utc{.wYear = 2024,
                                 .wMonth = static_cast<WORD>(month),
                                 .wDayOfWeek = 0,
                                 .wDay = 1,
                                 .wHour = static_cast<WORD>(hour),
                                 .wMinute = 30,
                                 .wSecond = 0,
                                 .wMilliseconds = 0};
            SYSTEMTIME local{};
            REQUIRE(SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &local));
            const std::chrono::year_month_day expected =
                    std::chrono::year(local.wYear) / std::chrono::month(local.wMonth) / std::chrono::day(local.wDay);
            CHECK(localDate(time) == expected);
            CHECK(windowsLocalDate(time) == expected);
            CHECK(std::chrono::floor<std::chrono::days>(time + localOffset(time)) == std::chrono::sys_days(expected));
        }
    }
}

// One day in summer and one in winter, so that a zone with daylight saving time is asked about both of its offsets.
TEST_CASE("A time is written in the local time that Windows gives") {
    for (const int month : {1, 7}) {
        const Timestamp time = std::chrono::sys_days(std::chrono::year(2024) / month / 2) + std::chrono::hours(23) +
                               std::chrono::minutes(4) + std::chrono::seconds(5);
        const SYSTEMTIME utc{.wYear = 2024,
                             .wMonth = static_cast<WORD>(month),
                             .wDayOfWeek = 0,
                             .wDay = 2,
                             .wHour = 23,
                             .wMinute = 4,
                             .wSecond = 5,
                             .wMilliseconds = 0};
        SYSTEMTIME local{};
        REQUIRE(SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &local));
        const std::string expected = std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}", local.wYear, local.wMonth,
                                                 local.wDay, local.wHour, local.wMinute, local.wSecond);
        CHECK(formatTimestamp(time + localOffset(time)) == expected + "Z");
        std::string shown = expected;
        shown[10] = ' ';
        CHECK(localTimeText(time) == shown);
    }
}

TEST_CASE("The present time survives writing and reading") {
    const Timestamp time = now();
    CHECK(parseTimestamp(formatTimestamp(time)) == time);
}

}  // namespace
}  // namespace dwso
