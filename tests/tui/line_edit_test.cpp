#include "tui/line_edit.h"

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>

#include "tui/keys.h"

namespace dwso {
namespace {

bool press(LineEdit& line, std::string_view text) {
    const std::optional<KeyPress> key = parseKey(text);
    REQUIRE(key);
    return line.onKey(*key);
}

void type(LineEdit& line, std::u32string_view characters) {
    for (const char32_t character : characters) {
        line.onKey({.code = KeyCode::Character, .character = character});
    }
}

TEST_CASE("the caret moves over Japanese with a combining mark as a reader sees it") {
    // か followed by the combining voiced mark, then き.
    LineEdit line;
    type(line, U"か\u3099き");

    press(line, "Left");
    CHECK(line.caret() == std::string_view("か\u3099").size());
    press(line, "Left");
    CHECK(line.caret() == 0);
    press(line, "Delete");
    CHECK(line.text() == "き");
    press(line, "End");
    press(line, "Backspace");
    CHECK(line.text().empty());
}

TEST_CASE("a character of several code points is moved over and removed as a whole") {
    // A family that joiners make of three people, and a flag of two letters.
    const std::string family = "\U0001F468\u200D\U0001F469\u200D\U0001F467";
    const std::string flag = "\U0001F1EF\U0001F1F5";
    LineEdit line("a" + family + flag);

    press(line, "Left");
    CHECK(line.caret() == 1 + family.size());
    press(line, "Left");
    CHECK(line.caret() == 1);
    press(line, "Right");
    press(line, "Backspace");
    CHECK(line.text() == "a" + flag);
    press(line, "Delete");
    CHECK(line.text() == "a");
}

TEST_CASE("a paste is inserted at the caret without line breaks and control characters") {
    LineEdit line("ad");
    press(line, "Left");

    line.insert("b\r\n\tc\033\u2028");

    CHECK(line.text() == "abcd");
    CHECK(line.caret() == 3);
}

TEST_CASE("no more than 2048 characters are taken, and none is cut") {
    std::string full;
    for (size_t i = 0; i + 1 < LineEdit::kMaxCharacters; ++i) full += "あ";
    LineEdit line(full);

    // Two code points that make one character, where there is room for one.
    line.insert("か\u3099");
    CHECK(line.text() == full);
    line.insert("xy");
    CHECK(line.text() == full + "x");
    type(line, U"z");
    CHECK(line.text() == full + "x");
}

TEST_CASE("a key with Ctrl or Alt types nothing, and Ctrl+u empties the line") {
    LineEdit line("abc");

    CHECK_FALSE(press(line, "Ctrl+x"));
    CHECK_FALSE(press(line, "Alt+x"));
    CHECK_FALSE(press(line, "Ctrl+v"));
    CHECK_FALSE(press(line, "Enter"));
    CHECK(line.text() == "abc");

    CHECK(press(line, "Ctrl+u"));
    CHECK(line.text().empty());
    CHECK(line.caret() == 0);
}

TEST_CASE("a line that is wider than its columns is scrolled so that the caret is seen") {
    LineEdit line("あいうえお");

    const LineEdit::View at_end = line.view(6);
    CHECK(at_end.text == "えお");
    CHECK(at_end.caret == 4);

    press(line, "Home");
    const LineEdit::View at_start = line.view(6);
    CHECK(at_start.text == "あいう");
    CHECK(at_start.caret == 0);
}

}  // namespace
}  // namespace dwso
