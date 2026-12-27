#include "model/text.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

namespace dwso {
namespace {

using std::string_view_literals::operator""sv;

TEST_CASE("A size is written in binary units") {
    CHECK(formatSize(0) == "0 B");
    CHECK(formatSize(10) == "10 B");
    CHECK(formatSize(512) == "512 B");
    CHECK(formatSize(1024) == "1.00 KB");
    CHECK(formatSize(1536) == "1.50 KB");
    CHECK(formatSize(1024 * 1024) == "1.00 MB");
    CHECK(formatSize(uint64_t{2048} << 40) == "2048.00 TB");
}

TEST_CASE("A speed is written in binary units with one decimal above bytes") {
    CHECK(formatSpeed(500.0) == "500 B/s");
    CHECK(formatSpeed(1.7 * 1024 * 1024) == "1.7 MB/s");
}

TEST_CASE("A duration is written in hours, minutes and seconds") { CHECK(formatDuration(3661) == "1:01:01"); }

TEST_CASE("A percentage stops at 255 and is 0 for nothing of nothing") {
    CHECK(percent(50, 200) == 25);
    CHECK(percent(1000, 1) == 255);
    CHECK(percent(1, 0) == 255);
    CHECK(percent(0, 0) == 0);
    CHECK(percent(299, 100) == 255);
    CHECK(percent(254, 100) == 254);
}

TEST_CASE("A percentage is exact where a double falls short of the whole number") { CHECK(percent(29, 100) == 29); }

TEST_CASE("A text file in UTF-16 with its mark is read") {
    // `[S]`, a line feed, then U+65E5 and U+672C, and one byte too many.
    CHECK(decodeTextFile("\xFF\xFE[\0S\0]\0\n\0\xE5\x65\x2C\x67x"sv) == "[S]\n日本");
}

TEST_CASE("A text file without the mark of UTF-16 is read as UTF-8") {
    CHECK(decodeTextFile("\xEF\xBB\xBFhello") == "hello");
    CHECK(decodeTextFile("plain") == "plain");
    CHECK(decodeTextFile("a\xFF_") == "a\uFFFD_");
}

}  // namespace
}  // namespace dwso
