#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "contract/event.h"
#include "contract/intent.h"
#include "contract/notice.h"
#include "support/mock_data.h"
#include "tui/screen_fixture.h"

namespace dwso::tui_test {
namespace {

using Ids = std::vector<Uuid>;

// The ids of the three downloads of the default folder of the mock data.
Ids defaultRows() {
    Ids ids;
    for (const Row& row : mockSnapshot().folders[2].rows) ids.push_back(row.id);
    return ids;
}

TEST_CASE("Behind a Japanese name the columns stand where they stand behind any other") {
    Fixture f;
    f.show(mockSnapshot());
    f.showMovies();
    f.draw(120, 40);

    const std::optional<Place> japanese = f.find("【公式配信】");
    const std::optional<Place> first_size = f.find("1.84 GB");
    const std::optional<Place> second_size = f.find("4.20 GB");
    REQUIRE((japanese && first_size && second_size));
    CHECK(first_size->y == japanese->y);
    CHECK(second_size->y == japanese->y + 1);
    CHECK(first_size->x == second_size->x);
    CHECK(f.line(japanese->y).find("….mp4") != std::string::npos);
    // The last column of the longest remaining time is there too.
    CHECK(f.line(japanese->y).find("0:15:44") != std::string::npos);
    const auto speedColumn = [&f](int y) {
        const auto [shown, columns] = f.lineAt(y);
        return columns.at(shown.find("MB/s"));
    };
    CHECK(speedColumn(japanese->y) == speedColumn(japanese->y + 1));
}

TEST_CASE("A narrower terminal leaves columns out from the right") {
    Fixture f;
    f.show(mockSnapshot());
    f.showMovies();

    f.draw(80, 30);
    const std::string at_80 = f.line(f.find("documentary").value().y);
    CHECK(at_80.find("4.20 GB") != std::string::npos);
    CHECK(at_80.find("24%") != std::string::npos);
    CHECK(at_80.find("MB/s") == std::string::npos);
    CHECK(at_80.find("0:28:40") == std::string::npos);

    f.draw(60, 30);
    const std::string at_60 = f.line(f.find("documentary").value().y);
    CHECK(at_60.find("Downloading") != std::string::npos);
    CHECK(at_60.find("4.20 GB") == std::string::npos);
    CHECK(at_60.find("24%") == std::string::npos);
}

TEST_CASE("A terminal of 20 by 5 shows what it has room for") {
    Fixture f;
    f.show(mockSnapshot());
    f.draw(20, 5);

    CHECK(f.line(0).find("default") != std::string::npos);
    CHECK(f.line(4).find("? Help") != std::string::npos);
}

TEST_CASE("Right after the first snapshot the cursor is on the first row, which `s` starts") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U's');

    const auto toggles = f.sent<intent::Toggle>();
    REQUIRE(toggles.size() == 1);
    CHECK(toggles[0].targets == Ids{defaultRows()[0]});
    CHECK(toggles[0].reference == defaultRows()[0]);
    REQUIRE(f.sent<intent::Focus>().size() == 1);
    CHECK(f.sent<intent::Focus>()[0].id == defaultRows()[0]);
}

TEST_CASE("The row under the cursor stays in view at the end of a list and on a smaller terminal") {
    Fixture f;
    f.show(longSnapshot(200));
    f.draw(120, 30);
    f.press(U'G');

    for (const int height : {30, 10}) {
        f.draw(120, height);
        const std::optional<Place> last = f.find("file-0199");
        REQUIRE(last);
        CHECK(f.frame.CellAt(last->x, last->y).inverted);
    }
}

TEST_CASE("Of some thousand rows and log entries only those that are seen are laid out") {
    Fixture f;
    Snapshot snapshot = longSnapshot(5000);
    FocusedTask focus = mockFocus(snapshot.folders[2].rows.back());
    for (int i = 0; i < 3000; ++i) focus.task.logs.push_back({.message = "entry " + std::to_string(i)});
    snapshot.focused = focus;
    f.show(snapshot);
    f.press(U'G');
    f.draw(120, 40);

    CHECK(f.screen.rowsLaidOut() <= 40);
    CHECK(f.screen.logEntriesLaidOut() <= 40);
    CHECK(f.find("entry 2999"));

    // The end of the text of the details, which is the oldest entry.
    f.press(KeyCode::Tab);
    f.press(U'G');
    f.draw(120, 40);
    CHECK(f.screen.logEntriesLaidOut() <= 40);
    CHECK(f.find("entry 0"));
}

TEST_CASE("Moving leaves the marks, and `s` acts on the marked rows or on the one under the cursor") {
    Fixture f;
    f.show(mockSnapshot());
    const Ids rows = defaultRows();
    f.press(U' ');
    f.press(U'j');
    f.press(U's');
    f.press(U'j');
    f.press(U' ');
    f.press(U's');

    const auto toggles = f.sent<intent::Toggle>();
    REQUIRE(toggles.size() == 2);
    CHECK(toggles[0].targets == Ids{rows[1]});
    CHECK(toggles[1].targets == Ids{rows[0], rows[2]});
    f.draw();
    CHECK(f.find("default 2/3"));
}

TEST_CASE("Another folder starts without marks and is told to the core") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U' ');
    f.press(U'h');
    f.press(U'k');

    const auto chosen = f.sent<intent::SelectFolder>();
    REQUIRE(chosen.size() == 2);  // the default folder of the first snapshot, then this one
    CHECK(chosen[1].folder == "k2");

    f.press(U'j');
    f.draw();
    CHECK(f.find("default 3"));
    CHECK_FALSE(f.find("default 1/3"));
}

TEST_CASE("A download that ends above the cursor leaves the cursor on its row") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    f.show(snapshot);
    f.press(U'G');
    snapshot.folders[2].rows.erase(snapshot.folders[2].rows.begin());
    f.show(snapshot);
    f.press(U's');

    const auto toggles = f.sent<intent::Toggle>();
    REQUIRE(toggles.size() == 1);
    CHECK(toggles[0].targets == Ids{defaultRows()[2]});
}

TEST_CASE("A click in a scrolled tree shows the folder that is drawn there") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    snapshot.folders.clear();
    for (int i = 10; i < 40; ++i) {
        snapshot.folders.push_back(
                {.id = "id" + std::to_string(i), .name = "f" + std::to_string(i), .is_default = i == 35});
    }
    f.show(snapshot);
    f.draw(120, 10);
    CHECK_FALSE(f.find("f10"));
    const std::optional<Place> above = f.find("f31");
    REQUIRE(above);
    f.mouse(input::Mouse::Kind::Left, *above);

    CHECK(f.sent<intent::SelectFolder>().back().folder == "id31");
    f.draw(120, 10);
    CHECK(f.find("f31 0"));  // the title of the list
}

TEST_CASE("A paste adds its links to the shown folder with one request") {
    Fixture f;
    f.show(mockSnapshot());
    f.screen.onInput(input::Paste{.text = "https://example.com/a\nhttps://example.com/b"});

    const auto pasted = f.sent<intent::Register>();
    REQUIRE(pasted.size() == 1);
    CHECK(pasted[0].folder == "k3");
    CHECK(std::get<PastedData>(pasted[0].input).text == "https://example.com/a\nhttps://example.com/b");
}

TEST_CASE("New keybindings of a snapshot take effect, and their warnings are told once") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    f.show(snapshot);
    snapshot.keybindings = {{"toggle_download", {"z"}}, {"no_such_action", {"y"}}};
    f.show(snapshot);
    f.show(snapshot);

    CHECK(f.warnings.size() == 1);
    f.press(U's');
    CHECK(f.sent<intent::Toggle>().empty());
    f.press(U'z');
    CHECK(f.sent<intent::Toggle>().size() == 1);
}

TEST_CASE("No control character of the data reaches a cell of the screen") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    const std::string hostile = "a\x1b]0;title\x07\x1b[2J\r\nb\tc";
    snapshot.folders[2].name = hostile;
    snapshot.folders[2].rows[0].name = hostile + ".zip";
    FocusedTask focus = mockFocus(snapshot.folders[2].rows[0]);
    focus.task.url = hostile;
    focus.task.error_message = hostile;
    focus.task.headers = {{hostile, hostile}};
    focus.task.logs = {{.message = hostile}};
    focus.directory = hostile;
    snapshot.focused = focus;
    f.show(snapshot);
    f.screen.onEvent(ui_event::Noticed{.notice = notice::OpenFailed{.path = hostile}});
    f.draw(120, 40);

    bool clean = true;
    for (int y = 0; y < f.frame.dimy(); ++y) {
        for (int x = 0; x < f.frame.dimx(); ++x) {
            for (const char c : f.frame.CellAt(x, y).character) {
                clean = clean && static_cast<unsigned char>(c) >= 0x20 && c != '\x7f';
            }
        }
    }
    CHECK(clean);
}

TEST_CASE("A click moves the cursor to its row, and a right click leaves the marks") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U' ');
    f.draw();
    f.mouse(input::Mouse::Kind::Left, f.find("scans-2026-03.zip").value());
    f.press(U's');
    f.mouse(input::Mouse::Kind::Right, f.find("broken-link.iso").value());
    f.press(U's');

    const auto toggles = f.sent<intent::Toggle>();
    REQUIRE(toggles.size() == 2);
    CHECK(toggles[0].targets == Ids{defaultRows()[1]});
    CHECK(toggles[1].targets == Ids{defaultRows()[2]});
    f.draw();
    CHECK(f.find("default 1/3"));
}

TEST_CASE("The wheel moves what is seen of the list and leaves the cursor") {
    Fixture f;
    f.show(longSnapshot(200));
    f.draw(120, 30);
    f.mouse(input::Mouse::Kind::WheelDown, f.find("file-0001").value());
    f.draw(120, 30);
    CHECK_FALSE(f.find("file-0002"));
    CHECK(f.find("file-0003"));

    // A snapshot does not bring the view back to a cursor that was scrolled away from.
    f.show(longSnapshot(200));
    f.draw(120, 30);
    CHECK_FALSE(f.find("file-0002"));
    f.press(U's');
    CHECK(f.sent<intent::Toggle>().back().targets == Ids{makeRow(0, "").id});
}

TEST_CASE("A click on Undo in the status line undoes") {
    Fixture f;
    f.show(mockSnapshot());
    f.draw();
    f.mouse(input::Mouse::Kind::Left, f.find("Undo 2").value());

    CHECK(f.sent<intent::UndoDelete>().size() == 1);
}

TEST_CASE("The details are beside the list only from 100 columns on") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'D');

    f.draw(120, 30);
    CHECK(f.find("Details").value().y == 0);
    f.draw(99, 30);
    CHECK(f.find("Details").value().y > 0);
    f.draw(100, 30);
    CHECK(f.find("Details").value().y == 0);
}

TEST_CASE("A notice is shown until the next command") {
    Fixture f;
    f.show(mockSnapshot());
    f.screen.onEvent(ui_event::Noticed{.notice = notice::ClipboardBusy{}});
    f.draw();
    CHECK(f.line(39).find("The clipboard is in use") != std::string::npos);

    f.press(U'S');
    f.draw();
    CHECK(f.line(39).find("clipboard") == std::string::npos);
}

}  // namespace
}  // namespace dwso::tui_test
