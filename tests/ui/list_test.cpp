#include "ui/view/list.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "frame_fixture.h"
#include "window_fixture.h"

namespace dwso {
namespace {

// The list of the window of the mock: 903 wide, a header of 32 and rows of 30.
constexpr Rect kList{217, 124, 903, 279};
constexpr float kFirstRow = 156;

// The elements of the rows that are shown, from the top.
std::vector<const Element*> rows(const WindowFixture& f) {
    std::vector<const Element*> found;
    for (const Element& element : f.window.elements()) {
        if (element.id.kind == "row") found.push_back(&element);
    }
    return found;
}

std::vector<std::string> selectedNames(const WindowFixture& f) {
    std::vector<std::string> names;
    for (const Element* row : rows(f)) {
        if (row->selected) names.push_back(row->name);
    }
    return names;
}

// The mock with a folder "Movies" of this many rows, and "Music" of as many.
Snapshot withRows(int count) {
    Snapshot snapshot = mockSnapshot();
    for (int folder = 0; folder < 2; ++folder) {
        std::vector<Row>& out = snapshot.folders[static_cast<size_t>(folder)].rows;
        out.clear();
        for (int i = 0; i < count; ++i) {
            Row row;
            row.id.bytes[0] = static_cast<uint8_t>(folder + 1);
            row.id.bytes[14] = static_cast<uint8_t>(i >> 8);
            row.id.bytes[15] = static_cast<uint8_t>(i);
            row.name = std::to_string(folder) + '-' + std::to_string(i);
            out.push_back(row);
        }
    }
    return snapshot;
}

TEST_CASE("Click, Ctrl and Shift select rows, and the focused one is told to the core") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    f.host.intents.clear();

    const auto at = [&f](size_t row) { return WindowFixture::centreOf(rows(f).at(row)->rect); };
    f.click(at(1));
    CHECK(selectedNames(f) == std::vector<std::string>{"documentary-s01e03-2160p.mkv"});
    f.click(at(3), false, true);
    CHECK(selectedNames(f) == std::vector<std::string>{"documentary-s01e03-2160p.mkv", "concert-2025-live-1080p.mp4"});
    f.click(at(5), true);
    CHECK(selectedNames(f) == std::vector<std::string>{"concert-2025-live-1080p.mp4", "short-film-directors-cut.mp4",
                                                       "family-trip-2025.mov"});

    const std::vector<intent::Focus> focus = f.host.sent<intent::Focus>();
    REQUIRE(focus.size() == 3);
    CHECK(focus.back().id == mockSnapshot().folders[0].rows[5].id);
}

TEST_CASE("A right click selects the row that it is on") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    const Point at = WindowFixture::centreOf(rows(f).at(2)->rect);
    f.window.pointerDown(Button::Right, {.position = at, .shift = false, .click_count = 1});
    f.window.pointerUp(Button::Right, at);
    f.draw();
    CHECK(selectedNames(f) == std::vector<std::string>{"lecture-recording-2026-11.mp4"});
}

TEST_CASE("The focus moves to the next row when the focused one is gone") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    f.click(WindowFixture::centreOf(rows(f).at(2)->rect));
    f.host.intents.clear();

    Snapshot without = mockSnapshot();
    without.folders[0].rows.erase(without.folders[0].rows.begin() + 2);
    f.show(without);
    REQUIRE(f.host.sent<intent::Focus>().size() == 1);
    CHECK(f.host.sent<intent::Focus>()[0].id == without.folders[0].rows[2].id);
}

TEST_CASE("History shows the names that have the searched text, whatever its case") {
    WindowFixture f(mockSnapshot());
    f.click("history");
    f.click(WindowFixture::centreOf(rows(f).at(0)->rect));
    f.click("search");
    f.host.intents.clear();
    REQUIRE(f.window.focusedField() != nullptr);
    f.window.focusedField()->insertText("FIRE");
    f.draw();

    REQUIRE(rows(f).size() == 1);
    CHECK(rows(f)[0]->name == "FirefoxSetup.exe");
    CHECK(f.textsIn({217, 88, 600, 36}) == std::vector<std::string>{"Total", "1", "Completed", "1", "Deleted", "0"});
    // The selected row is hidden, so the focus moves to the one that is left.
    CHECK(selectedNames(f).empty());
    REQUIRE(f.host.sent<intent::Focus>().size() == 1);
    CHECK(f.host.sent<intent::Focus>()[0].id == mockSnapshot().history[2].id);
}

TEST_CASE("A column is not dragged narrower than 56, and Name not narrower than 160") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    const auto edgeAt = [&f](const char* column) {
        const Rect rect = f.rectOf("column", column);
        return rect.x + rect.width / 2;
    };
    const auto dragFarLeft = [&f](const char* column) {
        const Point from = WindowFixture::centreOf(f.rectOf("column", column));
        f.window.pointerDown(Button::Left, {.position = from, .shift = false, .click_count = 1});
        f.window.pointerMove({0, from.y});
        f.window.pointerUp(Button::Left, {0, from.y});
        f.draw();
    };
    // The seven columns after the name have 652, so the name has what is left of 903.
    CHECK(edgeAt("0") == kList.x + 251);
    dragFarLeft("0");
    CHECK(edgeAt("0") == kList.x + 160);
    dragFarLeft("1");
    CHECK(edgeAt("1") == kList.x + 160 + 56);
}

TEST_CASE("A list that is too narrow for its columns scrolls its header with its rows") {
    WindowFixture f(mockSnapshot());
    f.area = {0, 0, 720, 512};
    f.draw();
    f.click("folder", "k1");
    // Where the first header and the first name start.
    const auto startOf = [&f](const std::string& text) {
        const auto call = std::ranges::find(f.canvas.calls, text, &DrawCall::text);
        REQUIRE(call != f.canvas.calls.end());
        return call->rect.x;
    };
    const std::string name = rows(f).at(1)->name;
    CHECK(startOf("Name") == kList.x + 12);
    const float name_start = startOf(name);

    f.window.wheel({.position = WindowFixture::centreOf(rows(f).front()->rect), .x = 1, .y = 0, .ctrl = false});
    f.draw();
    // Three rows of 30 for the notch.
    CHECK(startOf("Name") == kList.x + 12 - 90);
    CHECK(startOf(name) == name_start - 90);

    // Scrolled to the end, the last row is above the bar at the lower edge of the 182.
    f.window.wheel({.position = WindowFixture::centreOf(rows(f).front()->rect), .x = 0, .y = -100, .ctrl = false});
    f.draw();
    CHECK(rows(f).back()->rect.y + rows(f).back()->rect.height == 124 + 182 - 10);
}

TEST_CASE("A thumb that is dragged to the end shows the last rows") {
    WindowFixture f(withRows(50));
    f.click("folder", "k1");
    // At the right edge of the list, from its top.
    const Point thumb{kList.x + kList.width - 5, kList.y + 5};
    f.window.pointerDown(Button::Left, {.position = thumb, .shift = false, .click_count = 1});
    f.window.pointerMove({thumb.x, 700});
    f.window.pointerUp(Button::Left, {thumb.x, 700});
    f.draw();
    CHECK(rows(f).back()->name == "0-49");
    CHECK(rows(f).back()->rect.y + rows(f).back()->rect.height == kList.y + kList.height);
}

TEST_CASE("Of thousands of rows only the visible ones are laid out") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    const int before = f.host.text_system.layouts;
    f.show(withRows(5000));
    // Nine rows reach into the 247 below the header, each with a name of its own.
    CHECK(rows(f).size() == 9);
    CHECK(f.host.text_system.layouts - before < 50);

    f.window.wheel({.position = WindowFixture::centreOf(kList), .x = 0, .y = -100, .ctrl = false});
    f.draw();
    CHECK(rows(f).front()->name == "0-300");
}

TEST_CASE("Each folder keeps where its list was scrolled to") {
    WindowFixture f(withRows(50));
    f.click("folder", "k1");
    f.window.wheel({.position = WindowFixture::centreOf(kList), .x = 0, .y = -1, .ctrl = false});
    f.draw();
    CHECK(rows(f).front()->name == "0-3");

    f.click("folder", "k2");
    CHECK(rows(f).front()->name == "1-0");
    CHECK(rows(f).front()->rect.y == kFirstRow);
    f.click("folder", "k1");
    CHECK(rows(f).front()->name == "0-3");
}

TEST_CASE("The cells show what a download has, and a dash for what it does not") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    const std::vector<std::string> running = f.textsIn(rows(f).at(2)->rect);
    CHECK(running == std::vector<std::string>{"lecture-recording-2026-11.mp4", "412.70 MB", "301.40 MB", "0:02:50",
                                              "0:01:02", "1.8 MB/s", "0", "73%"});
    const std::vector<std::string> pending = f.textsIn(rows(f).at(3)->rect);
    CHECK(pending == std::vector<std::string>{"concert-2025-live-1080p.mp4", "\u2013", "0 B", "\u2013", "\u2013",
                                              "\u2013", "0", "\u2013"});
}

TEST_CASE("An empty folder says what to do, and an empty History says nothing") {
    WindowFixture f(emptyMockSnapshot());
    const std::string hint = "Drop links here, or press Ctrl+V to paste them.";
    CHECK(f.shows(hint));
    f.click("history");
    CHECK_FALSE(f.shows(hint));
}

TEST_CASE("The list scrolls to a focus that a key moved, below the header") {
    FrameFixture f;
    f.snapshot = mockSnapshot();
    f.look = makeLook(f.snapshot.gui, true);
    FakeHost host;
    ViewState state(host);
    state.folder = "k1";
    const std::vector<Uuid> ids = shownIds(f.snapshot, state);
    state.selection.click(ids, ids.back());
    state.reveal_focus = true;
    // Five rows fit below the header.
    drawList(f.frame, {0, 0, 1000, 182}, state);
    CHECK(state.page_rows == 5);
    CHECK_FALSE(state.reveal_focus);
    const Element* const last = findElement(f.frame.elements(), {.kind = "row", .key = ids.back().text()});
    REQUIRE(last != nullptr);
    CHECK(last->rect == Rect{0, 152, 990, 30});
}

}  // namespace
}  // namespace dwso
