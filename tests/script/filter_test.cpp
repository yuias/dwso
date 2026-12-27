#include "script/filter.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

namespace dwso {
namespace {

std::string translated(std::string_view pattern) {
    const auto result = translateFilter(pattern);
    INFO((result ? std::string() : result.error().message));
    REQUIRE(result);
    return *result;
}

UrlFilter filter(std::string_view pattern) {
    auto result = UrlFilter::create(pattern);
    INFO((result ? std::string() : result.error().message));
    REQUIRE(result);
    return *result;
}

std::string refusal(std::string_view pattern) {
    const auto result = UrlFilter::create(pattern);
    REQUIRE_FALSE(result);
    return result.error().message;
}

#define WORD R"(\p{L}\p{M}\p{Nd}\p{Nl}\x{200C}\x{200D}\p{Pc})"
#define SPACE R"(\p{Zs}\t-\r\x{85}\p{Zl}\p{Zp})"

TEST_CASE("A digit is any decimal digit of Unicode") {
    CHECK(translated(R"(\d\D)") == R"(\p{Nd}\P{Nd})");
    CHECK(filter(R"(/page\d+$)").matches("https://example.com/page１２"));
    CHECK_FALSE(filter(R"(/page\D+$)").matches("https://example.com/page１２"));
}

TEST_CASE("A word character is a letter, mark, digit or connector of any script") {
    CHECK(translated(R"(\w\W)") == "[" WORD "][^" WORD "]");
    CHECK(filter(R"(/\w+\.zip$)").matches("https://example.com/写真_1.zip"));
    CHECK_FALSE(filter(R"(/\W+\.zip$)").matches("https://example.com/写真.zip"));
}

TEST_CASE("A space is any white space of Unicode") {
    CHECK(translated(R"(\s\S)") == "[" SPACE "][^" SPACE "]");
    CHECK(filter(R"(a\sb.*)").matches("https://example.com/a\u3000b"));
    CHECK_FALSE(filter(R"(a\Sb.*)").matches("https://example.com/a\u3000b"));
}

TEST_CASE("A class of characters inside brackets brings its content, and a '-' beside it makes no range") {
    CHECK(translated(R"([\d\w\s])") == R"([\p{Nd})" WORD SPACE "]");
    CHECK(translated(R"([\w-])") == "[" WORD R"(\-])");
    CHECK(filter(R"(/[\w-]+$)").matches("https://example.com/写真-1"));
}

TEST_CASE("The flag u is left out of a group and of flags that have others") {
    CHECK(translated(R"((?-u:\d\w))") == R"((?:\d\w))");
    CHECK(translated(R"((?-u)\d(?u)\d)") == R"((?:)\d(?:)\p{Nd})");
    CHECK(translated(R"((?s-u:.)(?u-i)x)") == R"((?s:.)(?-i)x)");
    CHECK_FALSE(filter(R"(^(?-u:\d)+$)").matches("１２"));
    CHECK(filter(R"(^(?-u:\d)+$)").matches("12"));
}

TEST_CASE("Without Unicode, a space counts the vertical tab") {
    CHECK(translated(R"((?-u:\s))") == R"((?:[\t-\r\x20]))");
    CHECK(filter(R"(^(?-u:a\sb)$)").matches("a\vb"));
}

TEST_CASE("An escape of the forms with u and U becomes one that RE2 knows") {
    CHECK(translated(R"(\u007F\u{7F}\U0000007F)") == R"(\x{7F}\x{7F}\x{7F})");
    CHECK(filter(R"(/\u5199$)").matches("https://example.com/写"));
}

TEST_CASE("A row of repetition operators becomes one operator") {
    CHECK(translated("a**b+*c++d??e*?+") == "a*b*c+d??e*");
    CHECK(translated("a+++b???") == "a+b?");
    CHECK(translated("a*?b+?") == "a*?b+?");
    CHECK(filter("https://example.com/**").matches("https://example.com/a/b"));
}

TEST_CASE("The numbers of a repetition are written without space and leading zeros") {
    CHECK(translated("a{ 2 }b{02,}c{2 , 03}?") == "a{2}b{2,}c{2,3}?");
    CHECK(filter("^a{ 2 }$").matches("aa"));
    CHECK_FALSE(filter("^a{05}$").matches("a{05}"));
}

TEST_CASE("A pattern that RE2 would read differently is refused with the reason") {
    CHECK(refusal("^[a-z&&[^x]]") == "'&&', '--' and '~~' in a class are not supported");
    CHECK(refusal("^[a-z--b]") == "'&&', '--' and '~~' in a class are not supported");
    CHECK(refusal("^[a~~b]") == "'&&', '--' and '~~' in a class are not supported");
    CHECK(refusal("^[a[b]]") == "a class inside a class is not supported");
    CHECK(refusal("^[[:loower:]]") == "a class inside a class is not supported");
    CHECK(refusal(R"(^[\W])") == R"('\W' inside a class is not supported)");
    CHECK(refusal(R"(^[\S])") == R"('\S' inside a class is not supported)");
    CHECK(refusal(R"(^\<a)") == R"('\<' and '\>' are boundaries of words, which are not supported)");
    CHECK(refusal(R"(^a\>)") == R"('\<' and '\>' are boundaries of words, which are not supported)");
    CHECK(refusal(R"(^\b{start}a)") == R"(the forms of '\b{...}' are not supported)");
    CHECK(refusal("(?x)^a") == "the flag x is not supported");
    CHECK(refusal("(?R)^a") == "the flag R is not supported");
    CHECK(refusal("^a{,5}") == R"('{' that begins no repetition; write '\{' for it)");
    CHECK(refusal("^a{5, }") == R"('{' that begins no repetition; write '\{' for it)");
    CHECK(refusal("^a{") == R"('{' that begins no repetition; write '\{' for it)");
    CHECK(refusal("^a{100000000}") == "a repetition of more than 1000");
    CHECK(refusal(R"(^\Qa.b\E)") == R"(the escape '\Q' is not supported)");
    CHECK(refusal(R"(^(a)\12)") == R"(the escape '\1' is not supported)");
    CHECK(refusal("^a(?i)*") == "a repetition of a group of flags");
    CHECK(refusal("(?i-u)^a") == "the flag i together with -u is not supported");
    CHECK(refusal(R"(^\pC)") == R"(the category C of '\p' is not supported)");
    CHECK(refusal(R"(^(?-u:\xC3\xA9))") == R"(a byte above 7F with '\x' is not supported without Unicode)");
}

TEST_CASE("A boundary of words keeps out a longer word") {
    CHECK(filter(R"(^https://.*\bexample\.com)").matches("https://www.example.com/"));
    CHECK_FALSE(filter(R"(^https://.*\bexample\.com)").matches("https://myexample.com/"));
}

TEST_CASE("What RE2 refuses stays refused") {
    CHECK(refusal("*.jpg") == "no argument for repetition operator: *");
    CHECK(refusal("^(") == "missing ): ^(");
    CHECK(refusal("^(?=a)").starts_with("invalid perl operator"));
    CHECK(refusal("^(a{100}){100}").starts_with("invalid repetition size"));
    CHECK(refusal("^[a").starts_with("a class without ']'"));
}

TEST_CASE("A filter without *, ^ and $ is a substring, taken literally") {
    CHECK(filter("pbs.twimg.com").matches("https://pbs.twimg.com/media/image.jpg"));
    CHECK_FALSE(filter("pbs.twimg.com").matches("https://pbsXtwimgXcom/media/image.jpg"));
    CHECK(filter("a+b").matches("https://x/a+b"));
    CHECK(filter(R"(\b)").matches(R"(https://x/a\b)"));
}

TEST_CASE("A filter with *, ^ or $ is a regular expression that is searched for") {
    const UrlFilter expression = filter(R"(^https://.*\.twimg\.com)");
    CHECK(expression.matches("https://pbs.twimg.com/media/image.jpg"));
    CHECK(expression.matches("https://video.twimg.com/video.mp4"));
    CHECK_FALSE(expression.matches("http://pbs.twimg.com/image.jpg"));
}

TEST_CASE("The filters of the documentation and of the examples select what is said there") {
    CHECK(filter("twimg.com").matches("https://pbs.twimg.com/media/a.jpg"));
    CHECK(filter("old-domain.com").matches("https://old-domain.com/a"));
    CHECK(filter("files.example.com").matches("https://files.example.com/a.zip"));
    CHECK_FALSE(filter("files.example.com").matches("https://example.com/a.zip"));
    CHECK(filter(R"(\.jpg$)").matches("https://example.com/a.jpg"));
    CHECK_FALSE(filter(R"(\.jpg$)").matches("https://example.com/a.jpg?x=1"));
    CHECK(filter(R"(/(?-u:\d)*\.jpg$)").matches("https://example.com/123.jpg"));
    CHECK_FALSE(filter(R"(/(?-u:\d)*\.jpg$)").matches("https://example.com/１２３.jpg"));
    // The filter of pixiv.js, which its comment gives for both domains, is in only one of them.
    CHECK(filter("pxi").matches("https://i.pximg.net/img/1.jpg"));
    CHECK_FALSE(filter("pxi").matches("https://www.pixiv.net/artworks/1"));
}

TEST_CASE("A class of ASCII names and the special first characters of a class are kept") {
    CHECK(translated("[[:alpha:][:^digit:]]") == "[[:alpha:][:^digit:]]");
    CHECK(translated("[]a][^]-][-a]") == R"([\]a][^\]\-][\-a])");
}

}  // namespace
}  // namespace dwso
