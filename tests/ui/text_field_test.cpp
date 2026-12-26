#include "ui/text_field.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <string_view>

#include "fakes.h"

namespace dwso {
namespace {

using std::string_view_literals::operator""sv;
using std::chrono::milliseconds;

// The text starts 6 to the right of the field, and a line of height 16 is centred in it.
constexpr Rect kBounds{100, 50, 212, 28};
constexpr float kTextLeft = 106;
constexpr float kTextTop = 56;
// Room for 50 of text.
constexpr Rect kNarrowBounds{100, 50, 62, 28};

bool press(TextField& field, Key key, bool shift = false, bool ctrl = false, bool alt = false) {
    return field.keyDown({.key = key, .shift = shift, .ctrl = ctrl, .alt = alt});
}

bool ctrlPress(TextField& field, Key key, bool shift = false) { return press(field, key, shift, true); }

// As the shell does it: one insertion for each character.
void type(TextField& field, std::string_view ascii) {
    for (const char c : ascii) field.insertText(std::string_view(&c, 1));
}

// x is relative to the left edge of the visible text.
PointerEvent pointer(float x, int click_count = 1, bool shift = false) {
    return {.position = {.x = kTextLeft + x, .y = 64}, .shift = shift, .click_count = click_count};
}

struct Fixture {
    FakeHost host;
    TextField field{host};
    int changes = 0;

    Fixture() {
        field.setBounds(kBounds);
        field.setOnChange([this] { ++changes; });
        field.setFocused(true);
    }

    float caretLeft() const { return field.caretRect().x - kTextLeft; }
};

TEST_CASE("Backspace removes a whole grapheme cluster") {
    Fixture f;
    // a, e with a combining accent, the Japanese flag
    const std::string text = "ae\u0301\U0001F1EF\U0001F1F5";
    f.host.text_system.graphemes[text] = {0, 1, 4, 12};
    f.host.text_system.graphemes["ae\u0301"] = {0, 1, 4};
    f.field.setText(text);

    press(f.field, Key::End);
    press(f.field, Key::Backspace);
    CHECK(f.field.text() == "ae\u0301");
    CHECK(f.field.caret() == 4);
    press(f.field, Key::Backspace);
    CHECK(f.field.text() == "a");

    f.field.setText(text);
    f.field.select(1, 1);
    press(f.field, Key::Right);
    CHECK(f.field.caret() == 4);
    press(f.field, Key::Left);
    CHECK(f.field.caret() == 1);
    f.host.text_system.graphemes["a\U0001F1EF\U0001F1F5"] = {0, 1, 9};
    press(f.field, Key::Delete);
    CHECK(f.field.text() == "a\U0001F1EF\U0001F1F5");
}

TEST_CASE("An insertion that joins characters leaves the caret after the joined character") {
    Fixture f;
    f.host.text_system.graphemes["\U0001F1EF\U0001F1F5"] = {0, 8};
    f.field.setText("\U0001F1F5");
    press(f.field, Key::Home);
    f.field.insertText("\U0001F1EF");
    CHECK(f.field.caret() == 8);
    CHECK(f.field.anchor() == 8);
}

TEST_CASE("A selection inside a character moves to its end") {
    Fixture f;
    f.field.setText("a日b");
    f.field.select(2, 99);
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 5);
}

TEST_CASE("A click on the right half of an emoji puts the caret after it") {
    Fixture f;
    f.field.setText("a😀b");

    f.field.pointerDown(pointer(17));
    CHECK(f.field.caret() == 5);
    CHECK(f.field.anchor() == 5);
    f.field.pointerDown(pointer(13));
    CHECK(f.field.caret() == 1);
}

TEST_CASE("The caret rectangle is correct directly after an edit") {
    Fixture f;
    f.field.insertText("abc");
    CHECK(f.field.caretRect() == Rect{kTextLeft + 30, kTextTop, 1, kFakeHeight});
    press(f.field, Key::Backspace);
    CHECK(f.field.caretRect() == Rect{kTextLeft + 20, kTextTop, 1, kFakeHeight});
}

TEST_CASE("The caret rectangle is correct in an empty field") {
    Fixture f;
    CHECK(f.field.caretRect() == Rect{kTextLeft, kTextTop, 1, kFakeHeight});

    TextField fresh(f.host);
    fresh.setBounds(kBounds);
    CHECK(fresh.caretRect() == Rect{kTextLeft, kTextTop, 1, kFakeHeight});
}

TEST_CASE("Cut keeps the text when the clipboard fails") {
    Fixture f;
    f.field.setText("hello");
    f.field.select(1, 4);

    f.host.clipboard_fails = true;
    CHECK(ctrlPress(f.field, Key::X));
    CHECK(f.field.text() == "hello");
    CHECK(f.field.anchor() == 1);
    CHECK(f.field.caret() == 4);
    CHECK(f.changes == 0);

    f.host.clipboard_fails = false;
    CHECK(ctrlPress(f.field, Key::X));
    CHECK(f.field.text() == "ho");
    CHECK(f.host.clipboard == "ell");
    CHECK(f.changes == 1);
}

TEST_CASE("Copy and paste use the clipboard") {
    Fixture f;
    f.field.setText("abcd");
    ctrlPress(f.field, Key::C);
    CHECK_FALSE(f.host.clipboard.has_value());  // nothing is selected

    f.field.select(0, 2);
    ctrlPress(f.field, Key::C);
    CHECK(f.host.clipboard == "ab");
    CHECK(f.field.text() == "abcd");

    f.field.select(2, 4);
    ctrlPress(f.field, Key::V);
    CHECK(f.field.text() == "abab");
    CHECK(f.field.caret() == 4);

    f.host.clipboard.reset();
    ctrlPress(f.field, Key::V);
    CHECK(f.field.text() == "abab");
    CHECK(f.changes == 1);
}

TEST_CASE("A double click selects only the word under the pointer") {
    Fixture f;
    f.host.text_system.words["foo bar"] = {0, 3, 4, 7};
    f.field.setText("foo bar");

    f.field.pointerDown(pointer(41, 2));  // the first character of the second word
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 7);

    f.field.pointerDown(pointer(500, 2));
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 7);

    f.host.text_system.words["日本語のファイル名"] = {0, 9, 12, 24, 27};
    f.field.setText("日本語のファイル名");
    f.field.pointerDown(pointer(31, 2));
    CHECK(f.field.anchor() == 9);
    CHECK(f.field.caret() == 12);

    // The segments of the layout decide, not the white space in the text.
    f.host.text_system.words["example.com"] = {0, 11};
    f.field.setText("example.com");
    f.field.pointerDown(pointer(25, 2));
    CHECK(f.field.anchor() == 0);
    CHECK(f.field.caret() == 11);
}

TEST_CASE("Dragging selects from the pressed position") {
    Fixture f;
    f.field.setText("abcdef");

    f.field.pointerDown(pointer(11));
    f.field.pointerMove(pointer(39));
    CHECK(f.field.anchor() == 1);
    CHECK(f.field.caret() == 4);
    f.field.pointerMove(pointer(-50));
    CHECK(f.field.anchor() == 1);
    CHECK(f.field.caret() == 0);
    f.field.pointerUp();
    f.field.pointerMove(pointer(50));
    CHECK(f.field.caret() == 0);

    f.field.pointerDown(pointer(50, 1, true));
    CHECK(f.field.anchor() == 1);
    CHECK(f.field.caret() == 5);
}

TEST_CASE("Dragging after a double click extends by segments") {
    Fixture f;
    f.host.text_system.words["one two six"] = {0, 3, 4, 7, 8, 11};
    f.field.setText("one two six");

    f.field.pointerDown(pointer(51, 2));
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 7);
    f.field.pointerMove(pointer(85));
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 11);
    f.field.pointerMove(pointer(15));
    CHECK(f.field.anchor() == 7);
    CHECK(f.field.caret() == 0);
    f.field.pointerMove(pointer(45));
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 7);
}

TEST_CASE("A triple click selects all") {
    Fixture f;
    f.field.setText("abc def");
    f.field.pointerDown(pointer(11, 3));
    CHECK(f.field.anchor() == 0);
    CHECK(f.field.caret() == 7);
    f.field.pointerMove(pointer(30));
    CHECK(f.field.caret() == 7);
}

TEST_CASE("Left and Right without Shift on a selection move to its edge") {
    Fixture f;
    f.field.setText("abcdef");

    f.field.select(4, 2);
    press(f.field, Key::Left);
    CHECK(f.field.anchor() == 2);
    CHECK(f.field.caret() == 2);

    f.field.select(4, 2);
    press(f.field, Key::Right);
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 4);

    press(f.field, Key::Right, true);
    press(f.field, Key::Right, true);
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 6);
    press(f.field, Key::Home, true);
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 0);
    press(f.field, Key::End);
    CHECK(f.field.anchor() == 6);
    CHECK(f.field.caret() == 6);
}

TEST_CASE("Ctrl with arrows moves to the starts of words") {
    Fixture f;
    const std::string text = "foo, bar.baz  qux";
    f.host.text_system.words[text] = {0, 3, 4, 5, 12, 14, 17};
    f.field.setText(text);
    press(f.field, Key::Home);

    for (const size_t expected : {5U, 14U, 17U, 17U}) {
        ctrlPress(f.field, Key::Right);
        CHECK(f.field.caret() == expected);
    }
    for (const size_t expected : {14U, 5U, 0U, 0U}) {
        ctrlPress(f.field, Key::Left);
        CHECK(f.field.caret() == expected);
    }
    ctrlPress(f.field, Key::Right, true);
    CHECK(f.field.anchor() == 0);
    CHECK(f.field.caret() == 5);
    // A selection does not stop the movement by words.
    ctrlPress(f.field, Key::Right);
    CHECK(f.field.anchor() == 14);
    CHECK(f.field.caret() == 14);
}

TEST_CASE("Ideographic space is not a word") {
    Fixture f;
    const std::string text = "日本\u3000語";
    f.host.text_system.words[text] = {0, 6, 9, 12};
    f.field.setText(text);
    press(f.field, Key::Home);
    ctrlPress(f.field, Key::Right);
    CHECK(f.field.caret() == 9);
    ctrlPress(f.field, Key::Left);
    CHECK(f.field.caret() == 0);
}

TEST_CASE("Ctrl with Delete and Backspace deletes to the start of a word") {
    Fixture f;
    f.host.text_system.words["one two six"] = {0, 3, 4, 7, 8, 11};
    f.host.text_system.words["two six"] = {0, 3, 4, 7};
    f.field.setText("one two six");

    press(f.field, Key::Home);
    ctrlPress(f.field, Key::Delete);
    CHECK(f.field.text() == "two six");
    press(f.field, Key::End);
    ctrlPress(f.field, Key::Backspace);
    CHECK(f.field.text() == "two ");
    CHECK(f.field.caret() == 4);

    f.field.select(1, 2);
    ctrlPress(f.field, Key::Backspace);
    CHECK(f.field.text() == "to ");
}

TEST_CASE("Ctrl with Alt is not a shortcut") {
    Fixture f;
    f.field.setText("abc");
    CHECK_FALSE(press(f.field, Key::A, false, true, true));
    CHECK(f.field.anchor() == f.field.caret());
    press(f.field, Key::End);
    press(f.field, Key::Left, false, true, true);
    CHECK(f.field.caret() == 2);

    CHECK(ctrlPress(f.field, Key::A));
    CHECK(f.field.anchor() == 0);
    CHECK(f.field.caret() == 3);
    CHECK_FALSE(press(f.field, Key::A));
    CHECK_FALSE(press(f.field, Key::Other));
}

TEST_CASE("Consecutive typing is one undo step") {
    Fixture f;
    // The shell reports the key of a letter before the letter.
    CHECK_FALSE(press(f.field, Key::A));
    type(f.field, "a");
    CHECK_FALSE(press(f.field, Key::Other, true));
    type(f.field, "bc");
    CHECK(f.changes == 3);

    ctrlPress(f.field, Key::Z);
    CHECK(f.field.text().empty());
    CHECK(f.field.caret() == 0);
    CHECK(f.changes == 4);
    ctrlPress(f.field, Key::Y);
    CHECK(f.field.text() == "abc");
    CHECK(f.field.caret() == 3);
    CHECK(f.changes == 5);
    ctrlPress(f.field, Key::Y);
    CHECK(f.changes == 5);
}

TEST_CASE("Consecutive Backspace is one undo step") {
    Fixture f;
    f.field.setText("hello");
    press(f.field, Key::End);
    press(f.field, Key::Backspace);
    f.field.insertText("\b");  // the character that follows the key
    press(f.field, Key::Backspace);
    press(f.field, Key::Backspace);
    CHECK(f.field.text() == "he");

    ctrlPress(f.field, Key::Z);
    CHECK(f.field.text() == "hello");
    CHECK(f.field.caret() == 5);
    ctrlPress(f.field, Key::Y);
    CHECK(f.field.text() == "he");
}

TEST_CASE("Any other action ends the undo step") {
    Fixture f;
    type(f.field, "ab");
    press(f.field, Key::Left);
    press(f.field, Key::Right);
    type(f.field, "c");
    f.host.clipboard = "PQ";
    ctrlPress(f.field, Key::V);
    type(f.field, "d");
    press(f.field, Key::Backspace);
    CHECK(f.field.text() == "abcPQ");

    for (const std::string_view expected : {"abcPQd"sv, "abcPQ"sv, "abc"sv, "ab"sv, ""sv}) {
        ctrlPress(f.field, Key::Z);
        CHECK(f.field.text() == expected);
    }

    f.field.setText("abc");
    press(f.field, Key::Home);
    press(f.field, Key::Delete);
    press(f.field, Key::Delete);
    ctrlPress(f.field, Key::Z);
    CHECK(f.field.text() == "bc");

    f.field.setText("");
    type(f.field, "a");
    f.field.setFocused(false);
    f.field.setFocused(true);
    type(f.field, "b");
    ctrlPress(f.field, Key::Z);
    CHECK(f.field.text() == "a");
}

TEST_CASE("Undo restores a selection that was typed over") {
    Fixture f;
    f.field.setText("abcdef");
    f.field.select(3, 1);
    type(f.field, "xy");
    CHECK(f.field.text() == "axydef");

    ctrlPress(f.field, Key::Z);
    CHECK(f.field.text() == "abcdef");
    CHECK(f.field.anchor() == 3);
    CHECK(f.field.caret() == 1);
}

TEST_CASE("A new edit discards the redo history") {
    Fixture f;
    type(f.field, "a");
    ctrlPress(f.field, Key::Z);
    type(f.field, "b");
    ctrlPress(f.field, Key::Y);
    CHECK(f.field.text() == "b");
}

TEST_CASE("Undo keeps 100 steps") {
    Fixture f;
    for (int i = 0; i < 101; ++i) {
        type(f.field, "a");
        press(f.field, Key::End);
    }
    for (int i = 0; i < 101; ++i) ctrlPress(f.field, Key::Z);
    CHECK(f.field.text() == "a");
}

TEST_CASE("Setting the text forgets the undo history and is not reported") {
    Fixture f;
    type(f.field, "a");
    f.field.setText("xyz");
    CHECK(f.changes == 1);
    ctrlPress(f.field, Key::Z);
    CHECK(f.field.text() == "xyz");
    CHECK(f.changes == 1);
}

TEST_CASE("Control characters are removed") {
    Fixture f;
    f.field.setText("a\tb\r\nc\x7F\0d"sv);
    CHECK(f.field.text() == "abcd");

    f.field.setText("");
    f.field.insertText(
            "e\n\x1B"
            "f");
    CHECK(f.field.text() == "ef");

    f.host.clipboard = "g\r\nh\n";
    ctrlPress(f.field, Key::V);
    CHECK(f.field.text() == "efgh");

    // Ctrl with Backspace and Enter arrive as characters too. They leave the selection alone.
    f.field.select(0, 2);
    f.field.insertText("\x7F");
    f.field.insertText("\r");
    f.host.clipboard = "\r\n";
    ctrlPress(f.field, Key::V);
    CHECK(f.field.text() == "efgh");
    CHECK(f.field.anchor() == 0);
    CHECK(f.field.caret() == 2);

    f.field.setText("a\x80");
    CHECK(f.field.text() == "a\uFFFD");
}

TEST_CASE("A narrow field scrolls to the caret") {
    Fixture f;
    f.field.setBounds(kNarrowBounds);
    type(f.field, "abcdefghij");
    CHECK(f.caretLeft() == 49);  // the caret is the last unit of the room

    press(f.field, Key::Home);
    CHECK(f.caretLeft() == 0);
    press(f.field, Key::End);
    CHECK(f.caretLeft() == 49);

    // A click hits the character that is shown there: 51 of the text is scrolled away.
    f.field.pointerDown(pointer(10));
    CHECK(f.field.caret() == 6);
    CHECK(f.caretLeft() == 9);
    f.field.pointerMove(pointer(-12));
    CHECK(f.field.caret() == 4);
    CHECK(f.caretLeft() == 0);
}

TEST_CASE("A deletion leaves no empty room at the right of scrolled text") {
    Fixture f;
    f.field.setBounds(kNarrowBounds);
    type(f.field, "abcdefghij");
    press(f.field, Key::Backspace);
    press(f.field, Key::Backspace);
    CHECK(f.caretLeft() == 49);

    // Delete does not move the caret, but the text behind it gets shorter.
    f.field.pointerDown(pointer(20));
    CHECK(f.field.caret() == 5);
    CHECK(f.caretLeft() == 19);
    press(f.field, Key::Delete);
    CHECK(f.caretLeft() == 29);

    ctrlPress(f.field, Key::A);
    type(f.field, "ab");
    CHECK(f.caretLeft() == 20);
}

TEST_CASE("A wider field shows scrolled text again") {
    Fixture f;
    f.field.setBounds(kNarrowBounds);
    type(f.field, "abcdefghij");
    f.field.setBounds(kBounds);
    CHECK(f.caretLeft() == 100);
}

TEST_CASE("The caret blinks only in a focused field") {
    Fixture f;
    f.field.setFocused(false);
    CHECK(f.field.untilBlink() == std::nullopt);

    f.field.setFocused(true);
    CHECK(f.field.untilBlink() == milliseconds(500));
    f.host.time += milliseconds(120);
    CHECK(f.field.untilBlink() == milliseconds(380));
    f.host.time += milliseconds(500);
    CHECK(f.field.untilBlink() == milliseconds(380));
    type(f.field, "a");
    CHECK(f.field.untilBlink() == milliseconds(500));

    f.host.blink_interval.reset();
    CHECK(f.field.untilBlink() == std::nullopt);
    f.host.blink_interval = milliseconds(500);
    f.field.setEnabled(false);
    CHECK(f.field.untilBlink() == std::nullopt);
}

TEST_CASE("A disabled field ignores input") {
    Fixture f;
    f.field.setText("abc");
    f.field.setEnabled(false);
    CHECK(f.field.cursor() == CursorKind::Arrow);
    CHECK_FALSE(press(f.field, Key::Backspace));
    f.field.insertText("x");
    f.field.pointerDown(pointer(11));
    CHECK(f.field.text() == "abc");
    CHECK(f.field.caret() == 0);

    f.field.setEnabled(true);
    CHECK(f.field.cursor() == CursorKind::IBeam);
}

TEST_CASE("Only visible changes request a redraw") {
    Fixture f;
    const int before = f.host.redraws;
    f.field.setBounds(kBounds);
    f.field.setFocused(true);
    f.field.setHovered(false);
    f.field.setEnabled(true);
    f.field.pointerMove(pointer(10));
    CHECK(f.host.redraws == before);

    f.field.setHovered(true);
    f.field.setPlaceholder("search");
    CHECK(f.host.redraws == before + 2);
}

}  // namespace
}  // namespace dwso
