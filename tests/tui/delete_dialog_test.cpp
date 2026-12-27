#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "base/uuid.h"
#include "contract/intent.h"
#include "support/mock_data.h"
#include "tui/screen_fixture.h"

namespace dwso::tui_test {
namespace {

using Ids = std::vector<Uuid>;

TEST_CASE("Delete sends the ids of its opening although the cursor is on another row by now") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    const Uuid first = snapshot.folders[2].rows[0].id;
    f.show(snapshot);
    f.press(U' ');
    f.press(U'j');
    f.press(U' ');
    f.press(U'd');
    f.draw(100, 30);
    INFO(f.text());
    CHECK(f.find("Delete 2 downloads?"));

    // The row under the cursor goes, so that the cursor is on one that was not marked.
    snapshot.folders[2].rows.erase(snapshot.folders[2].rows.begin() + 1);
    f.show(snapshot);
    f.press(KeyCode::Enter);

    const auto deleted = f.sent<intent::Delete>();
    REQUIRE(deleted.size() == 1);
    CHECK(deleted[0].targets == Ids{first});
}

TEST_CASE("Delete closes when all of its downloads are gone") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    f.show(snapshot);
    f.press(U'd');
    snapshot.folders[2].rows.erase(snapshot.folders[2].rows.begin());
    f.show(snapshot);
    f.draw();
    CHECK_FALSE(f.find("Delete this download?"));
    f.press(KeyCode::Enter);

    CHECK(f.sent<intent::Delete>().empty());
}

TEST_CASE("Delete all of a folder asks before it deletes") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'h');
    f.press(U'm');
    f.press(U'd');
    f.draw();
    CHECK(f.find("Delete all items in default?"));
    CHECK(f.find("3 items move to History."));
    f.press(U'n');
    f.draw();
    CHECK_FALSE(f.find("Delete all items in default?"));
    CHECK(f.sent<intent::DeleteFolderTasks>().empty());

    f.press(U'm');
    f.press(U'd');
    f.press(U'y');
    const auto deleted = f.sent<intent::DeleteFolderTasks>();
    REQUIRE(deleted.size() == 1);
    CHECK(deleted[0].folder == "k3");
}

TEST_CASE("The sentence about Undo has its configured key, and is left out when it has none") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    snapshot.keybindings = {{"undo", {"u"}}};
    f.show(snapshot);
    f.press(U'd');
    f.draw();
    CHECK(f.find("Moves to History."));
    CHECK(f.find("u restores them."));

    snapshot.keybindings = {{"undo", {}}};
    f.show(snapshot);
    f.draw();
    CHECK(f.find("Moves to History."));
    CHECK_FALSE(f.find("restores them"));
}

TEST_CASE("Delete lists 8 names and counts the rest") {
    Fixture f;
    f.show(longSnapshot(10));
    f.press(U'V');
    f.press(U'd');
    f.draw();

    CHECK(f.find("Delete 10 downloads?"));
    CHECK(f.find("│ file-0007.bin"));
    CHECK_FALSE(f.find("│ file-0008.bin"));
    CHECK(f.find("and 2 more"));
}

}  // namespace
}  // namespace dwso::tui_test
