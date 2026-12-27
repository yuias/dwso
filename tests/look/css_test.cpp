#include "css.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "ui/look_tokens.h"

namespace dwso::look {
namespace {

Tokens parsed(std::string_view css) {
    const auto tokens = parseTokens(css, "tokens.css");
    INFO((tokens ? std::string() : tokens.error().text()));
    REQUIRE(tokens);
    return *tokens;
}

TEST_CASE("A colour in oklch becomes the sRGB bytes of CSS Color 4") {
    const Tokens tokens =
            parsed(":root[data-theme='dark'] { --accent: oklch(0.7 0.15 250); }\n"
                   ":root[data-theme='light'] { --accent: oklch(0.7 0.15 250); }\n");

    REQUIRE(tokens.dark.colors.size() == 1);
    CHECK(tokens.dark.colors[0].color == Srgb{.r = 75, .g = 163, .b = 247, .a = 1});
}

TEST_CASE("The compact density has its own sizes over those of the root block") {
    const Tokens tokens =
            parsed(":root { --row-height: 30px; --icon-size: 16px; }\n"
                   ":root[data-density='compact'] { --row-height: 22px; }\n");

    REQUIRE(tokens.compact.size() == 2);
    CHECK(tokens.compact[0].px == 22);
    CHECK(tokens.compact[1].px == 16);
    CHECK(tokens.comfortable[0].px == 30);
}

TEST_CASE("The header has the value that a token is given") {
    const std::string header = tokensHeader(parsed(":root { --row-height: 31px; }\n"));

    CHECK(header.contains("float row_height;"));
    CHECK(header.contains(".row_height = 31.0F,"));
}

TEST_CASE("An unknown unit is an error that names the file and the line") {
    const auto tokens = parseTokens("/* sizes\n */\n:root { --row-height: 2em; }\n", "tokens.css");

    REQUIRE_FALSE(tokens);
    CHECK(tokens.error().text() == "tokens.css:3: error: unknown value of `--row-height`: `2em`");
}

TEST_CASE("The header of the build holds the sizes of both densities") {
    CHECK(tokens::kComfortable.row_height == 30);
    CHECK(tokens::kCompact.row_height == 22);
}

}  // namespace
}  // namespace dwso::look
