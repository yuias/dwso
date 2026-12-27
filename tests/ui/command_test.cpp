#include "front/command.h"

#include <cstddef>
#include <expected>
#include <initializer_list>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "front/queue_view.h"
#include "window_fixture.h"

namespace dwso {
namespace {

using enum Command;

// The mock with its first folder shown. Its rows 0 to 2 run, 3 and 4 are pending, 5 is paused and 6 has failed.
struct Commands {
    FakeWindowHost host;
    ViewState state{host};
    Snapshot snapshot = mockSnapshot();

    Commands() { state.folder = "k1"; }

    Uuid id(size_t row) const { return snapshot.folders[0].rows[row].id; }

    // As a click on the first and clicks with Ctrl on the others, so that the last has the focus.
    void select(std::initializer_list<size_t> rows) {
        const std::vector<Uuid> ids = shownIds(snapshot, state);
        state.selection.clear();
        for (const size_t row : rows) state.selection.toggle(ids, id(row));
    }

    bool can(Command command) const { return canRun(command, state, snapshot); }
    void perform(Command command) { run(command, state, snapshot, host); }

    // The one intent that was sent since the last call.
    template <class T>
    T sentOne() {
        REQUIRE(host.intents.size() == 1);
        const T one = std::get<T>(host.intents.front());
        host.intents.clear();
        return one;
    }
};

TEST_CASE("Paste registers what the clipboard holds for the folder, once there is one") {
    Commands c;
    c.state.folder.clear();
    CHECK_FALSE(c.can(Paste));

    c.state.folder = "k1";
    c.host.urls = PastedData{.text = "https://example.com/a"};
    c.perform(Paste);
    const auto sent = c.sentOne<intent::Register>();
    CHECK(sent.folder == "k1");
    CHECK(std::get<PastedData>(sent.input).text == "https://example.com/a");
}

TEST_CASE("A clipboard that another program holds gives a notice and no intent") {
    Commands c;
    c.host.urls = std::unexpected(ClipboardError::InUse);
    c.perform(Paste);
    CHECK(c.host.intents.empty());
    REQUIRE(c.state.notice.has_value());
    CHECK(std::holds_alternative<notice::ClipboardBusy>(*c.state.notice));
}

TEST_CASE("A text in the clipboard that is too large has its own notice") {
    Commands c;
    c.host.urls = std::unexpected(ClipboardError::TooLarge);
    c.perform(Paste);
    REQUIRE(c.state.notice.has_value());
    CHECK(std::holds_alternative<notice::ClipboardTooLarge>(*c.state.notice));
}

TEST_CASE("Quit is left to the window") {
    Commands c;
    CHECK_FALSE(run(Quit, c.state, c.snapshot, c.host));
    CHECK(c.host.closes == 0);
}

TEST_CASE("A command of the menu of a folder acts on that folder, not on the one that is shown") {
    Commands c;
    CHECK(runIn("k2", StartFolder, c.state, c.snapshot, c.host));
    CHECK(c.sentOne<intent::StartFolder>().folder == "k2");
    // Nothing of Music runs.
    CHECK_FALSE(canRunIn("k2", StopFolder, c.snapshot));
    CHECK_FALSE(canRunIn("gone", StartFolder, c.snapshot));
}

TEST_CASE("Selected downloads move to another folder and not to their own") {
    Commands c;
    CHECK_FALSE(canChangeFolder(c.state, c.snapshot));
    c.select({4, 1});
    changeFolder("k1", c.state, c.snapshot, c.host);
    changeFolder("gone", c.state, c.snapshot, c.host);
    CHECK(c.host.intents.empty());

    changeFolder("k2", c.state, c.snapshot, c.host);
    const auto sent = c.sentOne<intent::ChangeFolder>();
    CHECK(sent.folder == "k2");
    CHECK(sent.targets == std::vector{c.id(1), c.id(4)});
}

TEST_CASE("Undo needs a deletion that it can bring back") {
    Commands c;
    c.snapshot.undo_batches = 0;
    CHECK_FALSE(c.can(Undo));

    c.snapshot.undo_batches = 1;
    c.perform(Undo);
    c.sentOne<intent::UndoDelete>();
}

TEST_CASE("Copy URL puts the URLs of the selected rows on the clipboard, in the order of the list") {
    Commands c;
    CHECK_FALSE(c.can(CopyUrl));

    c.select({4, 1});
    c.perform(CopyUrl);
    CHECK(c.host.clipboard == c.snapshot.folders[0].rows[1].url + "\n" + c.snapshot.folders[0].rows[4].url);
}

TEST_CASE("Open folder is for the focused row when it is selected, and else for the first that is") {
    Commands c;
    CHECK_FALSE(c.can(OpenFolder));

    c.select({1, 4});
    c.perform(OpenFolder);
    CHECK(c.sentOne<intent::OpenFolder>().id == c.id(4));

    // Taking a row out of the selection with Ctrl leaves the focus on it.
    c.state.selection.toggle(shownIds(c.snapshot, c.state), c.id(4));
    c.perform(OpenFolder);
    CHECK(c.sentOne<intent::OpenFolder>().id == c.id(1));
}

TEST_CASE("Rows move up past a row above them that is not selected") {
    Commands c;
    c.select({0, 1});
    CHECK_FALSE(c.can(MoveUp));
    CHECK_FALSE(c.can(MoveTop));

    c.select({4, 5});
    c.perform(MoveUp);
    const auto up = c.sentOne<intent::Reorder>();
    CHECK(up.to == ReorderTo::Up);
    CHECK(up.targets == std::vector{c.id(4), c.id(5)});
    c.perform(MoveTop);
    CHECK(c.sentOne<intent::Reorder>().to == ReorderTo::Top);
}

TEST_CASE("Rows move down past a row below them that is not selected") {
    Commands c;
    c.select({5, 6});
    CHECK_FALSE(c.can(MoveDown));
    CHECK_FALSE(c.can(MoveBottom));

    c.select({2});
    c.perform(MoveDown);
    CHECK(c.sentOne<intent::Reorder>().to == ReorderTo::Down);
    c.perform(MoveBottom);
    CHECK(c.sentOne<intent::Reorder>().to == ReorderTo::Bottom);
}

TEST_CASE("Select all needs rows, and clear selection needs a selected one") {
    Commands c;
    CHECK_FALSE(c.can(ClearSelection));
    c.perform(SelectAll);
    CHECK(c.state.selection.size() == 7);
    c.perform(ClearSelection);
    CHECK(c.state.selection.size() == 0);

    c.snapshot = emptyMockSnapshot();
    CHECK_FALSE(c.can(SelectAll));
}

// The window carries these out, so they are chosen in its View menu.
TEST_CASE("The commands of the panes hide them and show them again") {
    WindowFixture f(mockSnapshot());
    const auto choose = [&f](std::string_view line) {
        f.click("menu-bar", "2");
        f.click("menu", line);
    };
    choose("0");
    CHECK_FALSE(f.window.layout().panes.details);
    choose("1");
    CHECK_FALSE(f.window.layout().panes.log);
    choose("0");
    CHECK(f.window.layout().panes.details);
}

TEST_CASE("A toggle names the focused row and the selected ones") {
    Commands c;
    c.select({3, 5});
    c.perform(Toggle);
    const auto sent = c.sentOne<intent::Toggle>();
    CHECK(sent.reference == c.id(5));
    CHECK(sent.targets == std::vector{c.id(3), c.id(5)});
}

TEST_CASE("While the focused row runs, a toggle needs a selected row that runs") {
    Commands c;
    c.select({5, 0});
    CHECK(c.can(Toggle));
    // Ctrl takes the running row out and leaves the focus on it.
    c.state.selection.toggle(shownIds(c.snapshot, c.state), c.id(0));
    CHECK_FALSE(c.can(Toggle));
}

TEST_CASE("A row of History is not toggled") {
    Commands c;
    c.state.showHistory();
    c.perform(SelectAll);
    CHECK_FALSE(c.can(Toggle));
}

TEST_CASE("Retry needs a selected row that has failed") {
    Commands c;
    c.select({5});
    CHECK_FALSE(c.can(Retry));

    c.select({5, 6});
    c.perform(Retry);
    CHECK(c.sentOne<intent::Retry>().targets == std::vector{c.id(5), c.id(6)});
}

TEST_CASE("Resume all and pause all can always run") {
    Commands c;
    c.perform(ResumeAll);
    c.sentOne<intent::ResumeAll>();
    c.perform(PauseAll);
    c.sentOne<intent::PauseAll>();
}

TEST_CASE("Start pending needs a pending download in the folder, and stop all one that runs") {
    Commands c;
    c.perform(StartFolder);
    CHECK(c.sentOne<intent::StartFolder>().folder == "k1");
    c.perform(StopFolder);
    CHECK(c.sentOne<intent::StopFolder>().folder == "k1");

    // Only the paused one of "Music" is left.
    c.state.showFolder("k2");
    c.snapshot.folders[1].rows.erase(c.snapshot.folders[1].rows.begin());
    CHECK_FALSE(c.can(StartFolder));
    CHECK_FALSE(c.can(StopFolder));
}

TEST_CASE("Clear history needs an entry") {
    Commands c;
    c.perform(ClearHistory);
    c.sentOne<intent::ClearHistory>();

    c.snapshot.history.clear();
    CHECK_FALSE(c.can(ClearHistory));
}

TEST_CASE("Add needs a folder that the downloads can go to") {
    Commands c;
    CHECK(c.can(AddDialog));
    c.state.folder.clear();
    CHECK_FALSE(c.can(AddDialog));
}

TEST_CASE("Edit needs a focused row that is selected") {
    Commands c;
    CHECK_FALSE(c.can(Edit));
    c.select({3, 5});
    CHECK(c.can(Edit));
    // A click with Ctrl takes the row out of the selection and leaves the focus on it.
    c.state.selection.toggle(shownIds(c.snapshot, c.state), c.id(5));
    CHECK_FALSE(c.can(Edit));
}

TEST_CASE("Delete needs a selected row of a folder") {
    Commands c;
    CHECK_FALSE(c.can(Delete));
    c.select({5});
    CHECK_FALSE(run(Delete, c.state, c.snapshot, c.host));

    c.state.showHistory();
    c.perform(SelectAll);
    CHECK_FALSE(c.can(Delete));
}

TEST_CASE("Delete all needs a download in the folder") {
    Commands c;
    CHECK_FALSE(runIn("k2", DeleteFolderTasks, c.state, c.snapshot, c.host));
    c.snapshot = emptyMockSnapshot();
    CHECK_FALSE(c.can(DeleteFolderTasks));
    CHECK_FALSE(canRunIn("k2", DeleteFolderTasks, c.snapshot));
}

TEST_CASE("A row that is gone since it was selected is neither a target nor the reference") {
    Commands c;
    c.select({5, 6});
    const Uuid paused = c.id(5);
    c.snapshot.folders[0].rows.pop_back();
    c.perform(Toggle);
    const auto sent = c.sentOne<intent::Toggle>();
    CHECK_FALSE(sent.reference.has_value());
    CHECK(sent.targets == std::vector{paused});
}

TEST_CASE("A command that runs takes the notice away, and one that cannot leaves it") {
    Commands c;
    c.snapshot.undo_batches = 0;
    c.state.notice = notice::Skipped{.count = 1};
    c.perform(Undo);
    CHECK(c.state.notice.has_value());
    c.perform(PauseAll);
    CHECK_FALSE(c.state.notice.has_value());
}

}  // namespace
}  // namespace dwso
