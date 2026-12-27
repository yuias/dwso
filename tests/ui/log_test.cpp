#include <algorithm>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "window_fixture.h"

namespace dwso {
namespace {

// The log pane of the window of the mock. Twelve rows of 18 fit under its title, from 446 to 662.
constexpr Rect kLog{669, 404, 451, 264};
constexpr Rect kLines{669, 446, 451, 216};

// The mock with the task of a row of "Movies" and a log of this many lines, "line 0" and on.
Snapshot withLog(size_t row, int lines) {
    Snapshot snapshot = mockSnapshot();
    snapshot.focused = mockFocus(snapshot.folders[0].rows[row]);
    snapshot.focused->task.logs.clear();
    for (int i = 0; i < lines; ++i) snapshot.focused->task.logs.push_back({.message = "line " + std::to_string(i)});
    return snapshot;
}

void focus(WindowFixture& f, size_t row) { f.click("row", mockSnapshot().folders[0].rows[row].id.text()); }

// The messages of the lines that are drawn, from the top.
std::vector<std::string> shownLines(const WindowFixture& f) {
    std::vector<std::string> found;
    for (const std::string& text : f.textsIn(kLog)) {
        if (text.starts_with("line ")) found.push_back(text);
    }
    return found;
}

void wheelUp(WindowFixture& f) {
    f.window.wheel({.position = WindowFixture::centreOf(kLines), .x = 0, .y = 1, .ctrl = false});
    f.draw();
}

TEST_CASE("The log follows its end until it is scrolled up, and again after End") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    focus(f, 0);
    f.show(withLog(0, 100));
    CHECK(shownLines(f).back() == "line 99");
    f.show(withLog(0, 101));
    CHECK(shownLines(f).back() == "line 100");

    // Three rows for the notch.
    wheelUp(f);
    CHECK(shownLines(f).back() == "line 97");
    f.show(withLog(0, 102));
    CHECK(shownLines(f).back() == "line 97");

    // From the list over the details to the log.
    f.key(Key::Tab);
    f.key(Key::Tab);
    f.key(Key::End);
    CHECK(shownLines(f).back() == "line 101");
    f.show(withLog(0, 103));
    CHECK(shownLines(f).back() == "line 102");
}

TEST_CASE("The arrows, the page keys and Home scroll the pane that has the keys") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    focus(f, 0);
    f.show(withLog(0, 100));
    f.key(Key::Tab);
    f.key(Key::Tab);

    f.key(Key::Up);
    CHECK(shownLines(f).back() == "line 98");
    f.key(Key::PageUp);
    CHECK(shownLines(f).back() == "line 86");
    f.key(Key::Home);
    CHECK(shownLines(f).front() == "line 0");
    f.key(Key::Down);
    CHECK(shownLines(f).front() == "line 1");
    f.key(Key::PageDown);
    CHECK(shownLines(f).front() == "line 13");
}

TEST_CASE("A log shows whole rows, also after its thumb was dragged to a place between two") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    focus(f, 0);
    f.show(withLog(0, 100));
    const Point thumb{kLines.x + kLines.width - 5, kLines.y + kLines.height - 5};
    f.window.pointerDown(Button::Left, {.position = thumb, .shift = false, .click_count = 1});
    f.window.pointerMove({thumb.x, thumb.y - 71});
    f.window.pointerUp(Button::Left, {thumb.x, thumb.y - 71});
    f.draw();

    CHECK(shownLines(f).size() == 12);
    // A line of 16 in the middle of its row of 18.
    const auto first = std::ranges::find(f.canvas.calls, shownLines(f).front(), &DrawCall::text);
    REQUIRE(first != f.canvas.calls.end());
    CHECK(first->rect.y == kLines.y + 1);
}

TEST_CASE("A log that does not fill its pane starts under the title") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    focus(f, 0);
    f.show(withLog(0, 2));
    const auto first = std::ranges::find(f.canvas.calls, "line 0", &DrawCall::text);
    REQUIRE(first != f.canvas.calls.end());
    // Below the padding of 6 under the title.
    CHECK(first->rect.y == 436 + 6 + 1);
}

TEST_CASE("Each download keeps where its log was scrolled to") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    focus(f, 0);
    f.show(withLog(0, 100));
    wheelUp(f);

    focus(f, 1);
    f.show(withLog(1, 50));
    CHECK(shownLines(f).back() == "line 49");

    focus(f, 0);
    f.show(withLog(0, 100));
    CHECK(shownLines(f).back() == "line 96");
}

TEST_CASE("Of a log of thousands of lines only the visible ones are laid out") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    focus(f, 0);
    const int before = f.host.text_system.layouts;
    f.show(withLog(0, 5000));
    CHECK(shownLines(f).size() == 12);
    // A message for each of the 12 lines, and the texts of the two panes.
    CHECK(f.host.text_system.layouts - before < 40);
}

}  // namespace
}  // namespace dwso
