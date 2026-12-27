#include "ui/view/menu.h"

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ui/look_tokens.h"
#include "window_fixture.h"

namespace dwso {
namespace {

// The label of each line with its key after a tab; "--" for a separator.
std::vector<std::string> entriesOf(MenuKind kind) {
    FakeWindowHost host;
    ViewState state{host};
    state.folder = "k1";
    Menu menu{.kind = std::move(kind)};
    refreshMenu(menu, state, mockSnapshot());
    std::vector<std::string> entries;
    for (const PanelLine& line : menu.panel.lines) {
        std::string entry = line.separator ? "--" : line.label;
        if (!line.key.empty()) entry += "\t" + line.key;
        entries.push_back(std::move(entry));
    }
    return entries;
}

// The window shows the default folder at first. The page of the mock shows the first one.
struct FirstFolder : WindowFixture {
    FirstFolder() : FirstFolder(mockSnapshot()) {}
    explicit FirstFolder(Snapshot snapshot) : WindowFixture(std::move(snapshot)) { click("folder", "k1"); }
};

// The first folder with its row of the error selected.
struct SelectedRow : FirstFolder {
    SelectedRow() { click("row", id); }
    std::string id = mockSnapshot().folders[0].rows.back().id.text();
};

TEST_CASE("Each menu has its entries in order, with the keys that run them") {
    using Entries = std::vector<std::string>;
    CHECK(entriesOf(MenuBarItem::File) == Entries{"Add download…\tCtrl+N", "Paste links\tCtrl+V", "New folder", "--",
                                                  "Settings…\tCtrl+,", "--", "Quit\tCtrl+Q"});
    CHECK(entriesOf(MenuBarItem::Edit) ==
          Entries{"Undo\tCtrl+Z", "--", "Edit…\tF2", "Copy URL\tCtrl+C", "Open download folder", "Change folder",
                  "Delete…\tDelete", "--", "Move up\tAlt+Up", "Move down\tAlt+Down", "Move to top", "Move to bottom",
                  "--", "Select all\tCtrl+A", "Clear selection\tEsc"});
    CHECK(entriesOf(MenuBarItem::View) == Entries{"Details", "Log"});
    CHECK(entriesOf(MenuBarItem::Run) == Entries{"Start or pause\tSpace", "Retry", "--", "Resume all", "Pause all"});
    CHECK(entriesOf(MenuBarItem::Help) == Entries{"Keyboard shortcuts\tF1", "About dwso"});
    CHECK(entriesOf(RowMenu{}) == Entries{"Start or pause\tSpace", "Retry", "--", "Edit…\tF2", "Change folder",
                                          "Copy URL\tCtrl+C", "Open download folder", "--", "Delete…\tDelete"});
    CHECK(entriesOf(FolderMenu{.folder = "k1"}) ==
          Entries{"Start pending", "Stop all", "--", "New folder", "--", "Delete all items…"});
    CHECK(entriesOf(HistoryMenu{}) == Entries{"Clear history"});
}

TEST_CASE("The menu bar has five parts of the title bar") {
    const WindowFixture f(mockSnapshot());
    const std::vector<Rect>& items = f.window.titleZones().items;
    REQUIRE(items.size() == 5);
    // After the icon and its gap.
    CHECK(items.front().x == 48);
}

TEST_CASE("Details of the View menu brings a closed pane back") {
    WindowFixture f(mockSnapshot());
    f.click("close", "details");
    REQUIRE(f.find("close", "details") == nullptr);
    f.click("menu-bar", "2");
    f.click("menu", "0");
    CHECK(f.find("close", "details") != nullptr);
    CHECK_FALSE(f.window.menuOpen());
}

TEST_CASE("The pointer that moves to another item of the bar opens its menu") {
    WindowFixture f(mockSnapshot());
    f.click("menu-bar", "0");
    REQUIRE(f.linesOf("menu").front() == "Add download…");
    f.move(WindowFixture::centreOf(f.rectOf("menu-bar", "1")));
    CHECK(f.linesOf("menu").front() == "Undo");
}

TEST_CASE("The menu of a folder that is not shown starts that folder") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    f.rightClick("folder", "k2");
    f.click("menu", "0");
    REQUIRE(f.host.intents.size() == 1);
    CHECK(f.host.sent<intent::StartFolder>().front().folder == "k2");
    CHECK(f.find("folder", "k3")->selected);
}

TEST_CASE("New folder of the menu of a folder asks for a folder") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    f.rightClick("folder", "k2");
    f.click("menu", "3");
    CHECK(f.host.sent<intent::CreateFolder>().size() == 1);
}

TEST_CASE("A menu whose row is gone stays open with every entry off") {
    SelectedRow f;
    f.rightClick("row", f.id);
    Snapshot without = mockSnapshot();
    without.folders[0].rows.pop_back();
    f.show(without);
    REQUIRE(f.window.menuOpen());
    for (const Element& element : f.window.elements()) {
        if (element.id.kind == "menu") CHECK_FALSE(element.enabled);
    }
}

TEST_CASE("Shift+F10 in the tree opens the menu of the folder") {
    WindowFixture f(mockSnapshot());
    f.key(Key::Tab, true);  // from the list back to the tree
    f.key(Key::F10, true);
    REQUIRE(f.linesOf("menu").front() == "Start pending");
    f.host.intents.clear();
    f.key(Key::Enter);
    CHECK(f.host.sent<intent::StartFolder>().front().folder == "k3");
}

TEST_CASE("The menu key in the list opens the menu of the focused row below it") {
    SelectedRow f;
    f.key(Key::Menu);
    REQUIRE(f.linesOf("menu").front() == "Start or pause");
    const Rect row = f.rectOf("row", f.id);
    // The first line is inside the border and the padding of a menu that starts at the lower edge of the row.
    CHECK(f.rectOf("menu", "0").y == row.y + row.height + 7);
}

TEST_CASE("A click beside a menu closes it and reaches no row") {
    FirstFolder f;
    f.click("menu-bar", "0");
    f.host.intents.clear();
    const std::string row = mockSnapshot().folders[0].rows.front().id.text();
    const Rect area = f.rectOf("row", row);
    f.click({area.x + area.width - 20, area.y + area.height / 2});
    CHECK_FALSE(f.window.menuOpen());
    CHECK(f.host.intents.empty());
    CHECK_FALSE(f.find("row", row)->selected);
}

TEST_CASE("The wheel over an open menu leaves the list where it is") {
    Snapshot long_list = mockSnapshot();
    for (uint8_t i = 1; i <= 30; ++i) {
        Row row = long_list.folders[0].rows.front();
        row.id.bytes[0] = i;
        long_list.folders[0].rows.push_back(row);
    }
    FirstFolder f(long_list);
    const std::string first = long_list.folders[0].rows.front().id.text();
    const Rect before = f.rectOf("row", first);
    f.click("menu-bar", "0");
    const Rect entry = f.rectOf("menu", "1");
    f.window.wheel({.position = WindowFixture::centreOf(entry), .x = 0, .y = -1, .ctrl = false});
    f.draw();
    CHECK(f.rectOf("row", first) == before);
}

TEST_CASE("End in a menu that is higher than the window reaches its last entry") {
    SelectedRow f;
    f.area.height = 240;
    f.draw();
    f.click("menu-bar", "1");
    REQUIRE(f.find("menu", "14") == nullptr);
    f.key(Key::End);
    const Rect last = f.rectOf("menu", "14");
    CHECK(last.height == tokens::kComfortable.menu_item_height);
    CHECK(last.y + last.height <= 240);
}

TEST_CASE("Right and Left change the menu of the bar, and open and close the submenu") {
    SelectedRow f;
    f.key(Key::F10);
    f.key(Key::Right);
    REQUIRE(f.linesOf("menu").front() == "Undo");
    f.key(Key::Home);
    for (int i = 0; i < 4; ++i) f.key(Key::Down);  // to Change folder
    f.key(Key::Right);
    CHECK(f.linesOf("submenu") == std::vector<std::string>{"Movies", "Music", "default"});
    f.key(Key::Left);
    CHECK(f.linesOf("submenu").empty());
    f.key(Key::Left);
    CHECK(f.linesOf("menu").front() == "Add download…");
    f.key(Key::Escape);
    CHECK_FALSE(f.window.menuOpen());
}

TEST_CASE("A folder of the submenu is the one that was drawn, also when the folders changed since") {
    SelectedRow f;
    f.click("menu-bar", "1");
    f.click("menu", "5");
    Snapshot reordered = mockSnapshot();
    std::swap(reordered.folders[1], reordered.folders[2]);
    f.window.onEvent(ui_event::SnapshotChanged{.snapshot = std::make_shared<const Snapshot>(reordered)});
    f.click("submenu", "1");
    const auto sent = f.host.sent<intent::ChangeFolder>();
    REQUIRE(sent.size() == 1);
    CHECK(sent.front().folder == "k2");
    CHECK(sent.front().targets.size() == 1);
}

TEST_CASE("Enter after F10 runs the first entry that is on") {
    WindowFixture f(mockSnapshot());
    f.key(Key::F10);
    f.key(Key::Enter);
    CHECK(f.find("add-url") != nullptr);
    CHECK_FALSE(f.window.menuOpen());
}

}  // namespace
}  // namespace dwso
