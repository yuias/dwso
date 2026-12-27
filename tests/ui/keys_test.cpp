#include "ui/keys.h"

#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "window_fixture.h"

namespace dwso {
namespace {

KeyEvent press(Key key) { return {.key = key, .shift = false, .ctrl = false, .alt = false}; }

// The mock with its first folder shown and the row clicked.
void clickRow(WindowFixture& f, size_t row) {
    f.click("row", mockSnapshot().folders[0].rows[row].id.text());
    f.host.intents.clear();
}

std::vector<std::string> selected(const WindowFixture& f) {
    std::vector<std::string> names;
    for (const Element& element : f.window.elements()) {
        if (element.id.kind == "row" && element.selected) names.push_back(element.name);
    }
    return names;
}

std::string nameOf(size_t row) { return mockSnapshot().folders[0].rows[row].name; }

TEST_CASE("A key runs its command only with exactly its modifiers") {
    CHECK(commandFor({.key = Key::Up, .shift = false, .ctrl = false, .alt = true}) == Command::MoveUp);
    CHECK_FALSE(commandFor(press(Key::Up)).has_value());
    CHECK_FALSE(commandFor({.key = Key::Delete, .shift = true, .ctrl = false, .alt = false}).has_value());
    // AltGr.
    CHECK_FALSE(commandFor({.key = Key::V, .shift = false, .ctrl = true, .alt = true}).has_value());
}

TEST_CASE("A page key moves by the rows of a page, and a key with Ctrl moves nothing") {
    const std::optional<Step> down = stepFor(press(Key::PageDown), 8);
    REQUIRE(down.has_value());
    CHECK(down->rows == 8);
    CHECK_FALSE(stepFor({.key = Key::Down, .shift = false, .ctrl = true, .alt = false}, 8).has_value());
}

TEST_CASE("Space sends a toggle for a paused row, and for a running one") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    const auto spaceOn = [&f](size_t row) {
        clickRow(f, row);
        f.key(Key::Space);
        const std::vector<intent::Toggle> sent = f.host.sent<intent::Toggle>();
        REQUIRE(sent.size() == 1);
        CHECK(sent[0].reference == mockSnapshot().folders[0].rows[row].id);
    };
    spaceOn(5);
    spaceOn(0);
}

TEST_CASE("Alt and Up on the first row send nothing") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    clickRow(f, 0);
    f.key(KeyEvent{.key = Key::Up, .shift = false, .ctrl = false, .alt = true});
    CHECK(f.host.intents.empty());
}

TEST_CASE("A key that is held repeats a movement and not a command") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    clickRow(f, 0);
    f.key(KeyEvent{.key = Key::Down, .shift = false, .ctrl = false, .alt = false, .repeat = true});
    CHECK(selected(f) == std::vector{nameOf(1)});
    f.key(KeyEvent{.key = Key::Z, .shift = false, .ctrl = true, .alt = false, .repeat = true});
    CHECK(f.host.sent<intent::UndoDelete>().empty());
}

TEST_CASE("Shift with an arrow extends the selection, and Escape clears it") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    clickRow(f, 1);
    f.key(Key::Down, true);
    CHECK(selected(f) == std::vector{nameOf(1), nameOf(2)});
    f.key(Key::Escape);
    CHECK(selected(f).empty());
}

TEST_CASE("Arrows in the tree show the folder or History that they move to") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k2");
    f.host.intents.clear();
    f.key(Key::Down);
    REQUIRE(f.host.sent<intent::SelectFolder>().size() == 1);
    CHECK(f.host.sent<intent::SelectFolder>()[0].folder == "k3");
    f.key(Key::Down);
    CHECK(f.find("history")->selected);
}

TEST_CASE("The tree scrolls to where a key moved") {
    Snapshot snapshot = mockSnapshot();
    for (int i = 0; i < 40; ++i) {
        snapshot.folders.push_back({.id = "more" + std::to_string(i), .name = "z" + std::to_string(i)});
    }
    WindowFixture f(snapshot);
    f.click("folder", "k1");
    f.key(Key::End);
    // The whole row, at the lower edge of the tree.
    CHECK(f.rectOf("history").height == 30);
}

TEST_CASE("Ctrl and V in the search field paste into the field") {
    WindowFixture f(mockSnapshot());
    f.click("history");
    f.click("search");
    f.host.intents.clear();
    f.host.clipboard = "fire";
    f.key(Key::V, false, true);
    CHECK(f.window.focusedField()->text() == "fire");
    CHECK(f.host.sent<intent::Register>().empty());
}

TEST_CASE("Ctrl and Q close the window before there is a snapshot") {
    WindowFixture f;
    f.key(Key::Q, false, true);
    CHECK(f.host.closes == 1);
}

}  // namespace
}  // namespace dwso
