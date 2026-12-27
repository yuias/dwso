#include "ui/text_field.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

    // Other line breaks of Unicode: next line, line separator, paragraph separator.
    f.field.setText("a\u0085b\u2028c\u2029d");
    CHECK(f.field.text() == "abcd");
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

// The colours of the look, from the design.
constexpr Color rgb(uint32_t value) {
    return {.r = static_cast<float>((value >> 16) & 0xFF) / 255,
            .g = static_cast<float>((value >> 8) & 0xFF) / 255,
            .b = static_cast<float>(value & 0xFF) / 255};
}
constexpr Color kText = rgb(0xE8E8E8);
constexpr Color kPlaceholder = rgb(0xABABAB);
constexpr Color kDisabledText = rgb(0x7A7A7A);
constexpr Color kBackground = rgb(0x141414);
constexpr Color kBorder = rgb(0x868686);
constexpr Color kDisabledBorder = rgb(0x2B2B2B);
constexpr Color kHoverBorder = rgb(0xABABAB);
constexpr Color kHover{1, 1, 1, 0.07F};
constexpr Color kFocusLine = rgb(0x64A1EE);
constexpr Color kSelected = rgb(0x203550);
constexpr Rect kClip{kTextLeft, 50, 200, 28};

DrawCall fill(Rect rect, Color color, float radius = 0) {
    return {.type = DrawCall::Type::Fill, .rect = rect, .color = color, .radius = radius};
}

DrawCall stroke(Color color, float width) {
    return {.type = DrawCall::Type::Stroke, .rect = kBounds, .color = color, .width = width, .radius = 4};
}

DrawCall textAt(std::string text, Color color, float x = kTextLeft) {
    return {.type = DrawCall::Type::Text, .rect = {x, kTextTop}, .color = color, .text = std::move(text)};
}

DrawCall pushClip(Rect rect = kClip) { return {.type = DrawCall::Type::PushClip, .rect = rect}; }
DrawCall popClip() { return {.type = DrawCall::Type::PopClip}; }

// x is relative to the left edge of the visible text.
DrawCall caretAt(float x) { return fill({kTextLeft + x, kTextTop, 1, kFakeHeight}, kText); }
DrawCall underline(float x, float width, float thickness) {
    return fill({kTextLeft + x, kTextTop + kFakeHeight - thickness, width, thickness}, kText);
}

std::vector<DrawCall> drawn(const TextField& field) {
    FakeCanvas canvas;
    field.draw(canvas, makeLook(Gui{}, true));
    return canvas.calls;
}

// The text that is on the screen.
std::string shownText(const TextField& field) {
    for (const DrawCall& call : drawn(field)) {
        if (call.type == DrawCall::Type::Text) return call.text;
    }
    return {};
}

std::vector<DrawCall> underlines(const TextField& field) {
    std::vector<DrawCall> result;
    for (const DrawCall& call : drawn(field)) {
        const bool low = call.rect.y + call.rect.height == kTextTop + kFakeHeight && call.rect.height <= 2;
        if (call.type == DrawCall::Type::Fill && low) result.push_back(call);
    }
    return result;
}

// One run of unconverted input with the caret at its end.
Composition input(const std::string& text) {
    return {.text = text, .runs = {{.begin = 0, .end = text.size(), .kind = RunKind::Input}}, .caret = text.size()};
}

// Completes as an input method does: the result and the end arrive before finishComposition returns.
void completeWith(Fixture& f, std::string result) {
    f.host.on_finish = [&f, result = std::move(result)](CompositionEnd how) {
        if (how == CompositionEnd::Complete) f.field.commitComposition(result);
        f.field.endComposition();
    };
}

TEST_CASE("A composition after a commit is inserted after the committed text") {
    Fixture f;
    f.field.startComposition();
    f.field.updateComposition(input("に"));
    f.field.commitComposition("日");
    CHECK(f.field.composing());
    CHECK(f.changes == 1);
    f.field.updateComposition(input("ほ"));

    CHECK(f.field.text() == "日");
    CHECK(shownText(f.field) == "日ほ");
    CHECK(f.caretLeft() == 20);
    CHECK(f.changes == 1);

    f.field.commitComposition("本");
    f.field.endComposition();
    CHECK(f.field.text() == "日本");
    CHECK_FALSE(f.field.composing());
}

TEST_CASE("Cancelling a composition restores the replaced selection") {
    Fixture f;
    f.field.setText("abcdef");
    f.field.select(4, 1);

    f.field.startComposition();
    CHECK(shownText(f.field) == "abcdef");
    f.field.updateComposition(input("XY"));
    CHECK(shownText(f.field) == "aXYef");
    CHECK(f.field.text() == "abcdef");
    f.field.endComposition();

    CHECK(shownText(f.field) == "abcdef");
    CHECK(f.field.text() == "abcdef");
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 1);
    CHECK(drawn(f.field).at(2) == pushClip());
    CHECK(drawn(f.field).at(3) == fill({kTextLeft + 10, kTextTop, 30, kFakeHeight}, kSelected));
    CHECK(f.changes == 0);
}

TEST_CASE("A press while composing completes the composition") {
    Fixture f;
    f.field.setText("abcd");
    f.field.select(2, 2);
    f.field.updateComposition(input("XY"));
    completeWith(f, "XY");

    f.field.pointerDown(pointer(51));
    CHECK(f.host.finishes == std::vector{CompositionEnd::Complete});
    CHECK_FALSE(f.field.composing());
    CHECK(f.field.text() == "abXYcd");
    CHECK(f.field.caret() == 5);
    CHECK(f.field.anchor() == 5);
}

TEST_CASE("A press in scrolled text lands where it was seen after completing") {
    Fixture f;
    f.field.setBounds(kNarrowBounds);
    type(f.field, "abcdefghij");
    press(f.field, Key::Home);
    Composition composition = input("123456");
    composition.caret = 0;
    f.field.updateComposition(composition);
    completeWith(f, "123456");

    // Completing puts the caret after the six characters, which would scroll the text.
    f.field.pointerDown(pointer(11));
    CHECK(f.field.text() == "123456abcdefghij");
    CHECK(f.field.caret() == 1);
}

TEST_CASE("A composition that the host does not complete is discarded") {
    Fixture f;
    f.field.setText("abcd");
    f.field.updateComposition(input("XY"));
    f.field.pointerDown(pointer(31));
    CHECK(f.host.finishes == std::vector{CompositionEnd::Complete});
    CHECK_FALSE(f.field.composing());
    CHECK(f.field.text() == "abcd");
    CHECK(f.field.caret() == 3);
    CHECK(shownText(f.field) == "abcd");
}

TEST_CASE("Keys that the field handles complete the composition first") {
    Fixture f;
    f.field.setText("ab");
    press(f.field, Key::End);
    f.field.updateComposition(input("cd"));
    completeWith(f, "cd");

    CHECK(press(f.field, Key::Backspace));
    CHECK(f.host.finishes == std::vector{CompositionEnd::Complete});
    CHECK(f.field.text() == "abc");
    CHECK(f.field.caret() == 3);

    f.field.updateComposition(input("x"));
    completeWith(f, "x");
    ctrlPress(f.field, Key::Z);
    CHECK(f.field.text() == "abc");
    CHECK_FALSE(f.field.composing());
    ctrlPress(f.field, Key::Y);
    CHECK(f.field.text() == "abcx");
}

TEST_CASE("Keys that the field does not handle leave the composition") {
    Fixture f;
    f.field.updateComposition(input("に"));
    CHECK_FALSE(press(f.field, Key::Other));
    CHECK_FALSE(press(f.field, Key::A));
    CHECK_FALSE(press(f.field, Key::V, false, true, true));
    f.field.insertText("\b");
    CHECK(f.host.finishes.empty());
    CHECK(shownText(f.field) == "に");
}

TEST_CASE("Text that is typed while composing goes after the composition") {
    Fixture f;
    f.field.updateComposition(input("に"));
    completeWith(f, "に");
    f.field.insertText("a");
    CHECK(f.field.text() == "にa");
    CHECK_FALSE(f.field.composing());
}

TEST_CASE("A selection made while composing completes the composition first") {
    Fixture f;
    f.field.setText("ab");
    f.field.updateComposition(input("cd"));
    completeWith(f, "cd");
    f.field.select(3, 4);
    CHECK(f.field.text() == "cdab");
    CHECK(f.field.anchor() == 3);
    CHECK(f.field.caret() == 4);
}

TEST_CASE("Setting the text cancels the composition") {
    Fixture f;
    f.field.setText("abc");
    f.field.updateComposition(input("x"));
    completeWith(f, "x");
    f.field.setText("abc");
    CHECK(f.host.finishes == std::vector{CompositionEnd::Cancel});
    CHECK_FALSE(f.field.composing());
    CHECK(shownText(f.field) == "abc");

    f.field.updateComposition(input("x"));
    f.field.setText("def");
    CHECK(f.host.finishes.size() == 2);
    CHECK(shownText(f.field) == "def");
}

TEST_CASE("A field that loses the focus discards a composition that is left") {
    Fixture f;
    f.field.setText("abc");
    f.field.select(0, 3);
    f.field.updateComposition(input("x"));
    f.field.setFocused(false);
    CHECK_FALSE(f.field.composing());
    CHECK(f.host.finishes.empty());
    CHECK(shownText(f.field) == "abc");
    CHECK(f.field.anchor() == 0);
    CHECK(f.field.caret() == 3);
}

TEST_CASE("Disabling a field cancels the composition, and a disabled field takes none") {
    Fixture f;
    f.field.updateComposition(input("x"));
    f.field.setEnabled(false);
    CHECK(f.host.finishes == std::vector{CompositionEnd::Cancel});
    CHECK_FALSE(f.field.composing());

    f.field.startComposition();
    f.field.updateComposition(input("y"));
    f.field.commitComposition("y");
    CHECK_FALSE(f.field.composing());
    CHECK(f.field.text().empty());
    CHECK(shownText(f.field).empty());
}

TEST_CASE("Several updates and then a commit are one undo step") {
    Fixture f;
    type(f.field, "ab");
    f.field.startComposition();
    f.field.updateComposition(input("n"));
    f.field.updateComposition(input("に"));
    f.field.updateComposition(input("にほ"));
    CHECK(shownText(f.field) == "abにほ");
    CHECK(f.changes == 2);
    f.field.commitComposition("日本");
    f.field.endComposition();
    CHECK(f.field.text() == "ab日本");
    CHECK(f.field.caret() == 8);
    CHECK(f.changes == 3);
    type(f.field, "c");

    for (const std::string_view expected : {"ab日本"sv, "ab"sv, ""sv}) {
        ctrlPress(f.field, Key::Z);
        CHECK(f.field.text() == expected);
    }
}

TEST_CASE("An update with empty text shows the committed text") {
    Fixture f;
    f.field.setText("abc");
    f.field.select(0, 2);
    f.field.updateComposition(input("x"));
    f.field.updateComposition({});
    CHECK(f.field.composing());
    CHECK(shownText(f.field) == "abc");
    CHECK(f.caretLeft() == 20);
}

TEST_CASE("Undo after a commit returns the replaced selection") {
    Fixture f;
    f.field.setText("abcdef");
    f.field.select(4, 1);
    f.field.updateComposition(input("x"));
    f.field.commitComposition("X");
    f.field.endComposition();
    CHECK(f.field.text() == "aXef");
    CHECK(f.field.caret() == 2);

    ctrlPress(f.field, Key::Z);
    CHECK(f.field.text() == "abcdef");
    CHECK(f.field.anchor() == 4);
    CHECK(f.field.caret() == 1);
}

TEST_CASE("A commit without a start inserts the text and starts nothing") {
    Fixture f;
    f.field.commitComposition("a\tb");
    CHECK(f.field.text() == "ab");
    CHECK_FALSE(f.field.composing());
    CHECK(f.changes == 1);
}

TEST_CASE("An empty result keeps the selection") {
    Fixture f;
    f.field.setText("abc");
    f.field.select(0, 2);
    f.field.updateComposition(input("x"));
    f.field.commitComposition("");
    CHECK(f.field.text() == "abc");
    CHECK(shownText(f.field) == "abc");
    CHECK(f.field.anchor() == 0);
    CHECK(f.field.caret() == 2);
    CHECK(f.changes == 0);
}

TEST_CASE("The offsets of a composition stay inside its text") {
    Fixture f;
    f.field.updateComposition({.text = "ab", .runs = {{.begin = 5, .end = 9, .kind = RunKind::Input}}, .caret = 9});
    CHECK(f.caretLeft() == 20);
    CHECK(underlines(f.field).empty());  // the run is empty once it is inside the text

    // Removing a control character moves the offsets, so the text becomes one run.
    f.field.updateComposition({.text = "a\tb", .runs = {{.begin = 2, .end = 3, .kind = RunKind::Input}}, .caret = 0});
    CHECK(shownText(f.field) == "ab");
    CHECK(f.caretLeft() == 20);
    CHECK(underlines(f.field) == std::vector{underline(0, 20, 1)});
}

TEST_CASE("Each clause has its own underline") {
    Fixture f;
    f.field.setText("ab");
    press(f.field, Key::End);
    f.field.updateComposition({.text = "cdefgh",
                               .runs = {{.begin = 0, .end = 2, .kind = RunKind::Converted},
                                        {.begin = 2, .end = 3, .kind = RunKind::TargetConverted},
                                        {.begin = 3, .end = 4, .kind = RunKind::TargetNotConverted},
                                        {.begin = 4, .end = 5, .kind = RunKind::InputError},
                                        {.begin = 5, .end = 6, .kind = RunKind::Input}},
                               .caret = 0});
    CHECK(underlines(f.field) == std::vector{underline(20, 19, 1), underline(40, 9, 2), underline(50, 9, 2),
                                             underline(60, 9, 1), underline(70, 10, 1)});
}

TEST_CASE("The caret is inside the composition") {
    Fixture f;
    f.field.setText("ab");
    press(f.field, Key::Home);
    press(f.field, Key::Right);
    Composition composition = input("xyz");
    composition.caret = 1;
    f.field.updateComposition(composition);

    CHECK(f.field.caret() == 1);
    CHECK(f.field.caretRect() == Rect{kTextLeft + 20, kTextTop, 1, kFakeHeight});
    CHECK(drawn(f.field) == std::vector{fill(kBounds, kBackground, 4), stroke(kFocusLine, 2), pushClip(),
                                        textAt("axyzb", kText), underline(10, 30, 1), caretAt(20), popClip()});

    // It does not blink while composing.
    f.host.time += milliseconds(700);
    CHECK(f.field.untilBlink() == std::nullopt);
    CHECK(drawn(f.field).at(5) == caretAt(20));
}

TEST_CASE("The composition rectangle covers the target clause") {
    Fixture f;
    f.field.setText("ab");
    press(f.field, Key::End);
    CHECK(f.field.compositionRect() == f.field.caretRect());
    f.field.startComposition();
    CHECK(f.field.compositionRect() == f.field.caretRect());

    f.field.updateComposition(input("cdef"));
    CHECK(f.field.compositionRect() == Rect{kTextLeft + 20, kTextTop, 40, kFakeHeight});

    f.field.updateComposition({.text = "cdef",
                               .runs = {{.begin = 0, .end = 1, .kind = RunKind::Converted},
                                        {.begin = 1, .end = 3, .kind = RunKind::TargetConverted},
                                        {.begin = 3, .end = 4, .kind = RunKind::Converted}},
                               .caret = 1});
    CHECK(f.field.compositionRect() == Rect{kTextLeft + 30, kTextTop, 20, kFakeHeight});
}

TEST_CASE("A narrow field follows the caret of the composition") {
    Fixture f;
    f.field.setBounds(kNarrowBounds);
    type(f.field, "abc");
    f.field.updateComposition(input("defghij"));
    CHECK(f.caretLeft() == 49);
    // The composition begins left of the field.
    CHECK(f.field.compositionRect() == Rect{kTextLeft, kTextTop, 49, kFakeHeight});

    f.field.updateComposition(
            {.text = "defghij", .runs = {{.begin = 4, .end = 7, .kind = RunKind::TargetConverted}}, .caret = 7});
    CHECK(f.field.compositionRect() == Rect{kTextLeft + 19, kTextTop, 30, kFakeHeight});
    CHECK(drawn(f.field).at(2) == pushClip({kTextLeft, 50, 50, 28}));
    CHECK(drawn(f.field).at(3) == textAt("abcdefghij", kText, kTextLeft - 51));

    f.field.endComposition();
    CHECK(f.caretLeft() == 30);
}

TEST_CASE("A composition ends a drag") {
    Fixture f;
    f.field.setText("abcd");
    f.field.pointerDown(pointer(11));
    f.field.updateComposition(input("x"));
    f.field.pointerMove(pointer(31));
    CHECK(f.host.finishes.empty());
    CHECK(shownText(f.field) == "axbcd");
}

TEST_CASE("The look of a normal, hovered and focused field") {
    Fixture f;
    f.field.setText("abc");
    f.field.setFocused(false);
    CHECK(drawn(f.field) ==
          std::vector{fill(kBounds, kBackground, 4), stroke(kBorder, 1), pushClip(), textAt("abc", kText), popClip()});

    f.field.setHovered(true);
    CHECK(drawn(f.field) == std::vector{fill(kBounds, kBackground, 4), fill(kBounds, kHover, 4),
                                        stroke(kHoverBorder, 1), pushClip(), textAt("abc", kText), popClip()});

    f.field.setHovered(false);
    f.field.setFocused(true);
    CHECK(drawn(f.field) == std::vector{fill(kBounds, kBackground, 4), stroke(kFocusLine, 2), pushClip(),
                                        textAt("abc", kText), caretAt(0), popClip()});
}

TEST_CASE("The selection is shown only in a focused field") {
    Fixture f;
    f.field.setText("abc");
    f.field.select(1, 3);
    CHECK(drawn(f.field) == std::vector{fill(kBounds, kBackground, 4), stroke(kFocusLine, 2), pushClip(),
                                        fill({kTextLeft + 10, kTextTop, 20, kFakeHeight}, kSelected),
                                        textAt("abc", kText), caretAt(30), popClip()});
    f.field.setFocused(false);
    CHECK(drawn(f.field).size() == 5);
}

TEST_CASE("A field that is aligned to the right ends its text before the right edge") {
    Fixture f;
    f.field.setAlignRight(true);
    f.field.setText("12");
    f.field.select(2, 2);
    // 200 of room, 20 of text and 1 for the caret.
    CHECK(f.caretLeft() == 199);
    f.field.pointerDown(pointer(179));
    CHECK(f.field.caret() == 0);
}

TEST_CASE("An invalid field has the error colour on its border unless it has the focus") {
    Fixture f;
    f.field.setInvalid(true);
    CHECK(drawn(f.field).at(1) == stroke(kFocusLine, 2));
    f.field.setFocused(false);
    CHECK(drawn(f.field).at(1) == stroke(tokens::kDark.error, 1));
}

TEST_CASE("An inset leaves room for an icon at the start of a field") {
    Fixture f;
    f.field.setInset(20);
    CHECK(f.caretLeft() == 20);
    CHECK(drawn(f.field).at(2) == pushClip({kTextLeft + 20, 50, 180, 28}));
}

TEST_CASE("The style of a field is that of its text and placeholder") {
    Fixture f;
    f.field.setPlaceholder("search");
    const TextStyle style{.size = 14};
    f.field.setStyle(style);
    const auto styleOf = [&](std::string_view text) {
        for (const DrawCall& call : drawn(f.field)) {
            if (call.text == text) return call.style;
        }
        return TextStyle{};
    };
    CHECK(styleOf("search") == style);
    f.field.setText("abc");
    CHECK(styleOf("abc") == style);
}

TEST_CASE("The look of a disabled field") {
    Fixture f;
    f.field.setText("abc");
    f.field.select(0, 3);
    f.field.setHovered(true);
    f.field.setEnabled(false);
    CHECK(drawn(f.field) ==
          std::vector{stroke(kDisabledBorder, 1), pushClip(), textAt("abc", kDisabledText), popClip()});
}

TEST_CASE("The placeholder is shown while nothing else is") {
    Fixture f;
    f.field.setPlaceholder("search");
    CHECK(drawn(f.field) == std::vector{fill(kBounds, kBackground, 4), stroke(kFocusLine, 2), pushClip(),
                                        textAt("search", kPlaceholder), caretAt(0), popClip()});

    f.field.updateComposition(input("x"));
    CHECK(shownText(f.field) == "x");
    f.field.endComposition();
    CHECK(shownText(f.field) == "search");

    f.field.setEnabled(false);
    CHECK(drawn(f.field) ==
          std::vector{stroke(kDisabledBorder, 1), pushClip(), textAt("search", kDisabledText), popClip()});

    f.field.setPlaceholder("");
    CHECK(shownText(f.field).empty());
}

TEST_CASE("The caret is drawn every other blink interval") {
    Fixture f;
    const auto draws_caret = [&f] {
        const std::vector<DrawCall> calls = drawn(f.field);
        return std::ranges::find(calls, caretAt(0)) != calls.end();
    };
    CHECK(draws_caret());
    f.host.time += milliseconds(500);
    CHECK_FALSE(draws_caret());
    f.host.time += milliseconds(500);
    CHECK(draws_caret());

    f.host.time += milliseconds(500);
    f.host.blink_interval.reset();
    CHECK(draws_caret());
}

TEST_CASE("Drawing does not change the field") {
    Fixture f;
    f.field.setPlaceholder("search");
    f.field.setText("abc");
    f.field.select(0, 2);
    f.field.updateComposition(input("x"));
    const std::vector<DrawCall> first = drawn(f.field);
    const int redraws = f.host.redraws;
    const int layouts = f.host.text_system.layouts;

    CHECK(drawn(f.field) == first);
    CHECK(f.host.redraws == redraws);
    CHECK(f.host.text_system.layouts == layouts);
    CHECK(f.host.finishes.empty());
}

}  // namespace
}  // namespace dwso
