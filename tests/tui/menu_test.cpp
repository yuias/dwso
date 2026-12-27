#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <vector>

#include "base/uuid.h"
#include "contract/intent.h"
#include "support/mock_data.h"
#include "tui/screen_fixture.h"

namespace dwso::tui_test {
namespace {

using Ids = std::vector<Uuid>;

TEST_CASE("In History the entries that are off are skipped") {
    Fixture f;
    f.show(mockSnapshot());
    f.showHistory();
    f.press(U'm');
    // The highlight starts at Copy URL, goes to Open folder and stays there at the end.
    f.press(U'j');
    f.press(U'j');
    f.press(KeyCode::Enter);

    const auto opened = f.sent<intent::OpenFolder>();
    REQUIRE(opened.size() == 1);
    CHECK(opened[0].id == mockSnapshot().history[0].id);

    f.press(U'm');
    f.press(U'k');
    f.press(KeyCode::Enter);
    CHECK(f.host.written == mockSnapshot().history[0].url);
}

TEST_CASE("A menu shows the configured key, which runs the entry") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    snapshot.keybindings = {{"toggle_download", {"z"}}};
    f.show(snapshot);
    f.showMovies();
    f.press(U'm');
    f.draw(100, 30);
    INFO(f.text());

    const std::optional<Place> entry = f.find("Start or pause");
    REQUIRE(entry);
    const std::string line = f.line(entry->y);
    CHECK(line.find("z │", line.find("Start or pause")) != std::string::npos);
    f.press(U'z');
    CHECK(f.sent<intent::Toggle>().size() == 1);
    f.draw(100, 30);
    CHECK_FALSE(f.find("Start or pause"));
}

TEST_CASE("`f` in the menu of a row moves the marked rows to the folder that is picked") {
    Fixture f;
    f.show(mockSnapshot());
    const Ids rows{mockSnapshot().folders[2].rows[0].id, mockSnapshot().folders[2].rows[1].id};
    f.press(U' ');
    f.press(U'j');
    f.press(U' ');
    f.press(U'm');
    f.draw(100, 30);
    INFO(f.text());
    f.press(U'f');
    // The picker starts at the folder of the rows.
    f.press(U'k');
    f.press(KeyCode::Enter);

    const auto moved = f.sent<intent::ChangeFolder>();
    REQUIRE(moved.size() == 1);
    CHECK(moved[0].targets == rows);
    CHECK(moved[0].folder == "k2");
}

TEST_CASE("A menu closes when its row is gone") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    f.show(snapshot);
    f.press(U'm');
    f.draw();
    REQUIRE(f.find("Copy URL"));

    snapshot.folders[2].rows.erase(snapshot.folders[2].rows.begin());
    f.show(snapshot);
    f.draw();
    CHECK_FALSE(f.find("Copy URL"));
}

TEST_CASE("A right click on a row that is not marked keeps the marks, and its menu acts on that row") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U' ');
    f.draw();
    f.mouse(input::Mouse::Kind::Right, f.find("broken-link.iso").value());
    f.press(U'r');

    const auto retried = f.sent<intent::Retry>();
    REQUIRE(retried.size() == 1);
    CHECK(retried[0].targets == Ids{mockSnapshot().folders[2].rows[2].id});
    f.draw();
    CHECK(f.find("default 1/3"));
}

TEST_CASE("A click runs the entry that is drawn there, and a click beside a menu closes it") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'm');
    f.draw();
    f.mouse(input::Mouse::Kind::Left, f.find("Copy URL").value());
    CHECK(f.host.written == mockSnapshot().folders[2].rows[0].url);

    f.press(U'm');
    f.draw();
    f.mouse(input::Mouse::Kind::Left, {.x = 110, .y = 35});
    f.draw();
    CHECK_FALSE(f.find("Copy URL"));
}

TEST_CASE("The menu of a folder that is clicked with the right button shows it and acts on it") {
    Fixture f;
    f.show(mockSnapshot());
    f.draw();
    f.mouse(input::Mouse::Kind::Right, f.find("Movies").value());
    f.press(U'p');

    CHECK(f.sent<intent::SelectFolder>().back().folder == "k1");
    const auto stopped = f.sent<intent::StopFolder>();
    REQUIRE(stopped.size() == 1);
    CHECK(stopped[0].folder == "k1");
}

TEST_CASE("A paste does nothing while a menu is open") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'm');
    f.screen.onInput(input::Paste{.text = "https://example.com/a"});

    CHECK(f.sent<intent::Register>().empty());
}

TEST_CASE("The picker scrolls to the 30th of 40 folders") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    snapshot.folders.clear();
    for (int i = 10; i < 50; ++i) {
        snapshot.folders.push_back(
                {.id = "id" + std::to_string(i), .name = "f" + std::to_string(i), .is_default = i == 10});
    }
    f.show(snapshot);
    f.press(U'F');
    f.draw(120, 20);
    for (int i = 0; i < 29; ++i) f.press(U'j');
    f.draw(120, 20);

    // The row of the picker, which is in the middle, and not that of the tree.
    const std::optional<Place> picked = f.find("│   f39");
    REQUIRE(picked);
    CHECK(f.frame.CellAt(picked->x + 4, picked->y).inverted);
    f.press(KeyCode::Enter);
    CHECK(f.sent<intent::SelectFolder>().back().folder == "id39");
}

TEST_CASE("Switch folder shows the folder and tells the core") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'F');
    f.press(U'k');
    f.press(KeyCode::Enter);

    CHECK(f.sent<intent::SelectFolder>().back().folder == "k2");
    f.draw();
    CHECK(f.find("Music 2"));
}

}  // namespace
}  // namespace dwso::tui_test
