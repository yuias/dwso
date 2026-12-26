#include "base/utf16_offsets.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <vector>

#include "base/utf.h"

namespace dwso {
namespace {

// The offsets for every position from 0 to one past the end.
std::vector<size_t> toUtf16Offsets(const Utf16Offsets& offsets, size_t size) {
    std::vector<size_t> result;
    for (size_t i = 0; i <= size + 1; ++i) result.push_back(offsets.utf16Offset(i));
    return result;
}

std::vector<size_t> toUtf8Offsets(const Utf16Offsets& offsets, size_t size) {
    std::vector<size_t> result;
    for (size_t i = 0; i <= size + 1; ++i) result.push_back(offsets.utf8Offset(i));
    return result;
}

TEST_CASE("Offsets map in both directions for characters of 1 to 4 bytes") {
    // a, e with acute, a kanji and an emoji take 1, 2, 3 and 4 bytes, and 1, 1, 1 and 2 units.
    const Utf16Offsets offsets("aé日😀z");
    CHECK(toUtf16Offsets(offsets, 11) == std::vector<size_t>{0, 1, 1, 2, 2, 2, 3, 3, 3, 3, 5, 6, 6});
    CHECK(toUtf8Offsets(offsets, 6) == std::vector<size_t>{0, 1, 3, 6, 6, 10, 11, 11});
}

TEST_CASE("The offset map of an empty text has only the end") {
    const Utf16Offsets offsets("");
    CHECK(toUtf16Offsets(offsets, 0) == std::vector<size_t>{0, 0});
    CHECK(toUtf8Offsets(offsets, 0) == std::vector<size_t>{0, 0});
}

TEST_CASE("The offset map counts ill-formed text as the conversion does") {
    // A cut off sequence is one replacement character, the bytes of a surrogate are three.
    const char text[] = "\xE3\x81z\xED\xA0\x80";
    const Utf16Offsets offsets(text);
    REQUIRE(toUtf16(text).size() == 5);
    CHECK(offsets.utf16Offset(sizeof(text) - 1) == 5);
    CHECK(toUtf8Offsets(offsets, 5) == std::vector<size_t>{0, 2, 3, 4, 5, 6, 6});
}

}  // namespace
}  // namespace dwso
