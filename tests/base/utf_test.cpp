#include "base/utf.h"

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace dwso {
namespace {

using std::string_literals::operator""s;

TEST_CASE("UTF-8 and UTF-16 convert in both directions") {
    CHECK(toUtf16("aé日😀") == u"aé日😀");
    CHECK(toUtf8(u"aé日😀") == "aé日😀");
    CHECK(toUtf16("").empty());
    CHECK(toUtf8(u"").empty());
    CHECK(toUtf16("a\0b"s) == u"a\0b"s);
}

TEST_CASE("The first and last character of each UTF-8 length convert") {
    const std::u16string utf16 = u"\u007F\u0080\u07FF\u0800\uD7FF\uE000\uFFFF\U00010000\U0010FFFF";
    CHECK(toUtf16(toUtf8(utf16)) == utf16);
    CHECK(toUtf8(utf16).size() == 1 + 2 + 2 + 3 + 3 + 3 + 3 + 4 + 4);
}

TEST_CASE("Ill-formed UTF-8 becomes replacement characters") {
    CHECK(toUtf16("a\x80z") == u"a\uFFFDz");
    CHECK(toUtf16("\xE3\x81") == u"\uFFFD");                            // cut off
    CHECK(toUtf16("\xE3\x81z") == u"\uFFFDz");                          // the next character survives
    CHECK(toUtf16("\xC0\xAF") == u"\uFFFD\uFFFD");                      // overlong
    CHECK(toUtf16("\xED\xA0\x80") == u"\uFFFD\uFFFD\uFFFD");            // surrogate
    CHECK(toUtf16("\xF4\x90\x80\x80") == u"\uFFFD\uFFFD\uFFFD\uFFFD");  // above U+10FFFF
}

TEST_CASE("Well-formed UTF-8 is told from ill-formed") {
    CHECK(isUtf8(""));
    CHECK(isUtf8("aé日😀"));
    CHECK(isUtf8("a\0b"s));
    CHECK(isUtf8("\uFFFD"));  // the replacement character itself
    CHECK_FALSE(isUtf8("a\x80z"));
    CHECK_FALSE(isUtf8("\xE3\x81"));          // cut off
    CHECK_FALSE(isUtf8("\xF0\x90\x80"));      // cut off after three bytes, the length of U+FFFD
    CHECK_FALSE(isUtf8("\xC0\xAF"));          // overlong
    CHECK_FALSE(isUtf8("\xE0\x80\xAF"));      // overlong
    CHECK_FALSE(isUtf8("\xED\xA0\x80"));      // encoded surrogate
    CHECK_FALSE(isUtf8("\xF4\x90\x80\x80"));  // above U+10FFFF
}

TEST_CASE("A surrogate without its pair becomes a replacement character") {
    const std::u16string high(1, static_cast<char16_t>(0xD83D));
    const std::u16string low(1, static_cast<char16_t>(0xDE00));
    CHECK(toUtf8(high) == "\uFFFD");
    CHECK(toUtf8(low + u"a") == "\uFFFDa");
    CHECK(toUtf8(high + u"a") == "\uFFFDa");
    CHECK(toUtf8(high + high + low) == "\uFFFD😀");
}

}  // namespace
}  // namespace dwso
