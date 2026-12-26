#include <re2/re2.h>

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <string>

TEST_CASE("RE2 matches a filter for URLs") {
    const RE2 filter(R"(https://(?:[\w-]+\.)*example\.com/.*\.(?:zip|7z)(?:\?.*)?)");
    REQUIRE(filter.ok());

    CHECK(RE2::FullMatch("https://files.example.com/a/b.zip?token=1", filter));
    CHECK(RE2::FullMatch("https://example.com/a.7z", filter));
    CHECK_FALSE(RE2::FullMatch("https://example.org/a.zip", filter));
    CHECK_FALSE(RE2::FullMatch("https://example.com/a.zip.exe", filter));
}

TEST_CASE("RE2 finds a Japanese character by its Unicode script") {
    std::string found;

    CHECK(RE2::PartialMatch("file 第1話.mp4", R"((\p{Han}))", &found));
    CHECK(found == "第");
    CHECK_FALSE(RE2::PartialMatch("file 1.mp4", R"(\p{Han})"));
}

TEST_CASE("RE2 reports a syntax error without an exception") {
    const RE2 filter("(unclosed", RE2::Quiet);  // Quiet, so that the error is not also logged

    CHECK_FALSE(filter.ok());
    CHECK(filter.error_code() == RE2::ErrorMissingParen);
    CHECK_FALSE(filter.error().empty());
    CHECK_FALSE(RE2::PartialMatch("unclosed", filter));
}

// A backtracking engine needs time that grows exponentially with the length of this text.
TEST_CASE("RE2 ends quickly on a pattern that makes backtracking explode") {
    const std::string text = std::string(100000, 'a') + "!";
    const auto started = std::chrono::steady_clock::now();

    CHECK_FALSE(RE2::PartialMatch(text, "(a+)+$"));

    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(5));
}
