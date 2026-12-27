#include "ui/main_window.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ui/look_tokens.h"
#include "window_fixture.h"

namespace dwso {
namespace {

using std::chrono::milliseconds;

TEST_CASE("Before the first snapshot the window has its title bar and nothing else") {
    WindowFixture f;
    f.draw();
    CHECK(f.window.elements().empty());
    CHECK(f.fills({0, 0, 1120, 40}, tokens::kDark.chrome));
    CHECK(f.window.titleZones().buttons[2] == Rect{1074, 0, 46, 40});
}

TEST_CASE("The fonts are set with the first look, also when the settings name none") {
    const WindowFixture f;
    CHECK(f.host.text_system.fonts == std::vector{FontChoice{}});
}

TEST_CASE("A snapshot with another theme changes the colours of the next frame") {
    WindowFixture f(mockSnapshot());
    CHECK(f.fills(f.area, tokens::kDark.frame));
    Snapshot light = mockSnapshot();
    light.gui.theme = "light";
    f.show(light);
    CHECK(f.fills(f.area, tokens::kLight.frame));
    CHECK_FALSE(f.window.isDark());
}

TEST_CASE("A font that is not installed is named in the status bar") {
    WindowFixture f(mockSnapshot());
    f.host.text_system.missing = {"Nowhere Sans"};
    Snapshot named = mockSnapshot();
    named.gui.font_family = "Nowhere Sans";
    f.show(named);
    CHECK(f.host.text_system.fonts.back() == FontChoice{.interface_family = "Nowhere Sans"});
    CHECK(f.shows("Font not found: Nowhere Sans"));
}

TEST_CASE("Snapshots that ask for the graphics card set the way of drawing once") {
    WindowFixture f(mockSnapshot());
    Snapshot card = mockSnapshot();
    card.gui.drawing = "gpu";
    f.show(card);
    f.show(card);
    CHECK(f.host.drawings == std::vector{Drawing::Gpu});
}

TEST_CASE("A way of drawing that cannot be used is told in the status bar") {
    WindowFixture f(mockSnapshot());
    f.host.drawing = std::unexpected("no card");
    Snapshot card = mockSnapshot();
    card.gui.drawing = "gpu";
    f.show(card);
    CHECK(f.shows("The graphics card cannot be used: no card"));
}

TEST_CASE("No row is lower than the line of the installed font") {
    WindowFixture f;
    f.host.text_system.line_height = 34;
    f.window.fontsChanged();
    f.show(mockSnapshot());
    CHECK(f.rectOf("folder", "k1").height == 34);
}

TEST_CASE("A splitter stops where a pane would be too narrow") {
    WindowFixture f(mockSnapshot());
    const Point line{216.5F, 300};
    f.window.pointerDown(Button::Left, {.position = line, .shift = false, .click_count = 1});
    f.window.pointerMove({0, 300});
    f.draw();
    CHECK(f.rectOf("folder", "k1").width == 120);

    // Two panes of 160 and the line between them stay beside the tree.
    f.window.pointerMove({1119, 300});
    f.draw();
    CHECK(f.rectOf("folder", "k1").width == 798);
}

TEST_CASE("The layout that the window is given is drawn, and a splitter that is dragged changes it") {
    WindowFixture f;
    f.window.setLayout({.panes = {.tree_width = 300.0F, .log = false}});
    f.show(mockSnapshot());
    CHECK(f.find("close", "log") == nullptr);
    const Point line = WindowFixture::centreOf(f.rectOf("splitter", "tree"));
    CHECK(line.x == 300.5F);

    f.window.pointerDown(Button::Left, {.position = line, .shift = false, .click_count = 1});
    f.window.pointerMove({line.x + 50, line.y});

    CHECK(f.window.layout() == WindowLayout{.panes = {.tree_width = 350.0F, .log = false}});
}

TEST_CASE("A tooltip is shown after 500 ms and goes with a key") {
    WindowFixture f(mockSnapshot());
    const std::string path = R"(\\example-nas\media\Movies)";
    f.window.pointerMove(WindowFixture::centreOf(f.rectOf("folder", "k1")));
    CHECK(f.window.untilNextFrame() == milliseconds(500));
    f.host.time += milliseconds(499);
    f.draw();
    CHECK_FALSE(f.shows(path));

    f.host.time += milliseconds(1);
    f.draw();
    CHECK(f.shows(path));
    CHECK_FALSE(f.window.untilNextFrame().has_value());

    f.key(Key::Other);
    CHECK_FALSE(f.shows(path));
}

TEST_CASE("Tab goes from the tree to the search field and on to the list in History") {
    WindowFixture f(mockSnapshot());
    f.click("history");
    CHECK(f.window.focusedField() == nullptr);
    f.key(Key::Tab);
    CHECK(f.window.focusedField() != nullptr);
    f.key(Key::Tab);
    CHECK(f.window.focusedField() == nullptr);
    CHECK(f.host.finishes == std::vector{CompositionEnd::Complete});
    // The ring of the list.
    bool ringed = false;
    for (const DrawCall& call : f.canvas.calls) {
        ringed = ringed || (call.type == DrawCall::Type::Stroke && call.rect == Rect{217, 124, 903, 279});
    }
    CHECK(ringed);
}

TEST_CASE("A window that stops being in use takes the focus from the field and draws its title faint") {
    WindowFixture f(mockSnapshot());
    f.click("history");
    f.click("search");
    REQUIRE(f.window.focusedField() != nullptr);
    f.window.setShellState({.active = false});
    f.draw();
    CHECK(f.window.focusedField() == nullptr);
    int faint = 0;
    for (const DrawCall& call : f.canvas.calls) {
        if (call.type == DrawCall::Type::Icon && call.rect.y < 40 && call.color == tokens::kDark.faint) ++faint;
    }
    // The icon of the program and the three buttons.
    CHECK(faint == 4);
}

TEST_CASE("A frame of a window that did not change asks for no other frame") {
    WindowFixture f(mockSnapshot());
    f.click("history");
    f.click("search");
    f.draw();
    const int asked = f.host.redraws;
    f.draw();
    CHECK(f.host.redraws == asked);
}

TEST_CASE("Ctrl+Q closes the window") {
    WindowFixture f(mockSnapshot());
    f.key(Key::Q, false, true);
    CHECK(f.host.closes == 1);
}

TEST_CASE("A quit from the core closes the window") {
    WindowFixture f(mockSnapshot());
    f.window.onEvent(ui_event::Quit{});
    CHECK(f.host.closes == 1);
}

// The mock with three downloads that have a run.
Snapshot closing(std::string on_close) {
    Snapshot snapshot = mockSnapshot();
    snapshot.gui.on_close = std::move(on_close);
    return snapshot;
}

TEST_CASE("The question before closing gives the number of runs, and Enter cancels it") {
    WindowFixture f(closing("ask"));
    f.window.requestClose();
    f.draw();
    CHECK(f.shows("3 downloads are running. They stop, and are paused at the next start."));

    f.key(Key::Enter);

    CHECK(f.host.closes == 0);
    CHECK(f.find("button", "0") == nullptr);
}

TEST_CASE("Quit in the question before closing closes the window") {
    WindowFixture f(closing("ask"));
    f.window.requestClose();
    f.draw();
    f.click("button", "1");
    CHECK(f.host.closes == 1);
}

TEST_CASE("A second request to close while the question is open changes nothing") {
    WindowFixture f(closing("ask"));
    f.window.requestClose();
    f.window.requestClose();
    f.draw();

    f.key(Key::Escape);

    CHECK(f.find("button", "0") == nullptr);
    CHECK(f.host.closes == 0);
}

TEST_CASE("The question before closing goes without quitting when no download runs any more") {
    WindowFixture f(closing("ask"));
    f.window.requestClose();
    f.draw();
    Snapshot over = closing("ask");
    for (FolderEntry& folder : over.folders) {
        for (Row& row : folder.rows) row.in_flight = false;
    }

    f.show(std::move(over));

    CHECK(f.find("button", "0") == nullptr);
    CHECK(f.host.closes == 0);
}

TEST_CASE("Hiding the window closes its dialog") {
    WindowFixture f(closing("tray"));
    f.key(Key::N, false, true);

    f.window.requestClose();
    f.draw();

    CHECK(f.host.hides == 1);
    CHECK(f.host.closes == 0);
    CHECK(f.find("button", "0") == nullptr);
    CHECK(f.window.focusedField() == nullptr);
}

TEST_CASE("A hidden window is shown when the setting is no longer tray") {
    WindowFixture f(closing("tray"));
    f.window.requestClose();

    f.show(closing("exit"));

    CHECK(f.host.shows == 1);
    REQUIRE_FALSE(f.host.trays.empty());
    CHECK(f.host.trays.back() == std::nullopt);
}

TEST_CASE("A hidden window is shown when its icon is gone") {
    WindowFixture f(closing("tray"));
    f.window.requestClose();

    f.window.trayCommand(TrayCommand::IconGone);

    CHECK(f.host.shows == 1);
}

TEST_CASE("Quit of the icon closes the window without a question") {
    WindowFixture f(closing("ask"));
    f.window.trayCommand(TrayCommand::Quit);
    f.draw();
    CHECK(f.host.closes == 1);
    CHECK(f.find("button", "0") == nullptr);
}

TEST_CASE("A drop on a folder row registers there without selecting the folder") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    f.window.drop(WindowFixture::centreOf(f.rectOf("folder", "k2")), DroppedData{.url = "https://example.com/a"});
    f.draw();
    REQUIRE(f.host.intents.size() == 1);
    CHECK(f.host.sent<intent::Register>().front().folder == "k2");
    CHECK(f.find("folder", "k3")->selected);
}

TEST_CASE("Nothing is dropped while a dialog is open") {
    WindowFixture f(mockSnapshot());
    f.key(Key::N, false, true);
    f.host.intents.clear();
    CHECK_FALSE(f.window.acceptsDrop());
    f.window.drop({.x = 400, .y = 300}, DroppedData{.url = "https://example.com/a"});
    CHECK(f.host.intents.empty());
}

}  // namespace
}  // namespace dwso
