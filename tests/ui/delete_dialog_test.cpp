#include "ui/dialogs/delete.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "window_fixture.h"

namespace dwso {
namespace {

// The first folder of the mock. Its rows 3 and 4 are pending, 5 is paused and 6 has failed.
struct DeleteFixture : WindowFixture {
    Snapshot data = mockSnapshot();

    DeleteFixture() : WindowFixture(mockSnapshot()) { click("folder", "k1"); }

    Uuid id(size_t row) const { return data.folders[0].rows[row].id; }

    void clickRow(size_t row, bool ctrl) { click(centreOf(rectOf("row", id(row).text())), false, ctrl); }

    // Rows 5 and 3, in this order, and the Delete key.
    void askForTwo() {
        clickRow(5, false);
        clickRow(3, true);
        key(Key::Delete);
    }

    std::vector<intent::Delete> deleted() const { return host.sent<intent::Delete>(); }
    bool open() const { return find("button", "1") != nullptr; }
};

TEST_CASE("Delete and Enter delete the selected downloads in the order of the list") {
    DeleteFixture f;
    f.askForTwo();
    f.key(Key::Enter);
    REQUIRE(f.deleted().size() == 1);
    CHECK(f.deleted().front().targets == std::vector{f.id(3), f.id(5)});
    CHECK_FALSE(f.open());
}

TEST_CASE("Enter confirms nothing that was not drawn yet") {
    DeleteFixture f;
    f.clickRow(3, false);
    f.window.keyDown({.key = Key::Delete, .shift = false, .ctrl = false, .alt = false});
    f.window.keyDown({.key = Key::Enter, .shift = false, .ctrl = false, .alt = false});
    CHECK(f.deleted().empty());
}

TEST_CASE("An Enter that is held down confirms nothing") {
    DeleteFixture f;
    f.askForTwo();
    f.key(KeyEvent{.key = Key::Enter, .shift = false, .ctrl = false, .alt = false, .repeat = true});
    CHECK(f.deleted().empty());
    CHECK(f.open());
}

TEST_CASE("Escape closes the question of a delete and sends nothing") {
    DeleteFixture f;
    f.askForTwo();
    f.key(Key::Escape);
    CHECK_FALSE(f.open());
    CHECK(f.deleted().empty());
}

TEST_CASE("A click on the scrim leaves a dialog open and reaches nothing below") {
    DeleteFixture f;
    f.askForTwo();
    const Rect row = f.rectOf("row", f.id(0).text());
    f.host.intents.clear();
    f.click({row.x + 5, row.y + 5});
    CHECK(f.open());
    CHECK(f.host.intents.empty());
}

TEST_CASE("Enter on Cancel with the ring cancels") {
    DeleteFixture f;
    f.askForTwo();
    f.key(Key::Tab);
    f.key(Key::Enter);
    CHECK_FALSE(f.open());
    CHECK(f.deleted().empty());
}

TEST_CASE("After a click on the body of a dialog Enter runs the default button again") {
    DeleteFixture f;
    f.askForTwo();
    f.key(Key::Tab);
    // In the card, above the button.
    const Rect cancel = f.rectOf("button", "0");
    f.click({cancel.x, cancel.y - 4});
    f.key(Key::Enter);
    CHECK(f.deleted().size() == 1);
}

TEST_CASE("Nine downloads are listed as eight names and one more") {
    Snapshot nine = mockSnapshot();
    Row row = nine.folders[0].rows.back();
    for (uint8_t i = 1; i <= 2; ++i) {
        row.id.bytes[0] = i;
        row.name = "extra-" + std::to_string(i) + ".bin";
        nine.folders[0].rows.push_back(row);
    }
    DeleteFixture f;
    f.show(nine);
    f.key(Key::A, false, true);
    f.key(Key::Delete);
    std::vector<std::string> texts;
    for (const DrawCall& call : f.canvas.calls) {
        if (call.type == DrawCall::Type::Text) texts.push_back(call.text);
    }
    // The dialog is drawn last: its title, the names, the note and the two buttons.
    const auto title = std::ranges::find(texts, "Delete 9 downloads?");
    REQUIRE(texts.end() - title == 13);
    CHECK(*(title + 8) == "extra-1.bin");
    CHECK(*(title + 9) == "and 1 more");
}

TEST_CASE("A download that is gone meanwhile is left out of the delete") {
    DeleteFixture f;
    f.askForTwo();
    Snapshot without = f.data;
    without.folders[0].rows.erase(without.folders[0].rows.begin() + 3);
    f.show(without);
    f.key(Key::Enter);
    REQUIRE(f.deleted().size() == 1);
    CHECK(f.deleted().front().targets == std::vector{f.id(5)});
}

TEST_CASE("The question of a delete closes when all of its downloads are gone") {
    DeleteFixture f;
    f.askForTwo();
    Snapshot without = f.data;
    without.folders[0].rows.resize(3);
    f.show(without);
    CHECK_FALSE(f.open());
}

TEST_CASE("Delete all items of the menu of a folder asks for that folder") {
    DeleteFixture f;
    f.rightClick("folder", "k2");
    f.click("menu", "5");
    REQUIRE(f.shows("Delete all items in Music?"));
    CHECK(f.shows("Delete 2 items"));
    f.key(Key::Enter);
    const auto sent = f.host.sent<intent::DeleteFolderTasks>();
    REQUIRE(sent.size() == 1);
    CHECK(sent.front().folder == "k2");
}

TEST_CASE("The question of Delete all closes when the folder is empty") {
    DeleteFixture f;
    f.rightClick("folder", "k2");
    f.click("menu", "5");
    Snapshot emptied = f.data;
    emptied.folders[1].rows.clear();
    f.show(emptied);
    CHECK_FALSE(f.open());
}

}  // namespace
}  // namespace dwso
