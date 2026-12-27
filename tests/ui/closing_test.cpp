#include "ui/closing.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <optional>
#include <string>

#include "support/mock_data.h"

namespace dwso {
namespace {

using enum CloseSource;
using enum CloseAction;

TEST_CASE("With the setting exit both ways of closing quit, also while downloads run") {
    CHECK(closeAction(OnClose::Exit, 3, WindowButton, true) == Quit);
    CHECK(closeAction(OnClose::Exit, 3, QuitCommand, false) == Quit);
}

TEST_CASE("With the setting ask a request to close asks while a download has a run") {
    CHECK(closeAction(OnClose::Ask, 1, WindowButton, false) == Ask);
    CHECK(closeAction(OnClose::Ask, 1, QuitCommand, false) == Ask);
}

TEST_CASE("With the setting ask a request to close quits when nothing runs") {
    CHECK(closeAction(OnClose::Ask, 0, WindowButton, false) == Quit);
}

TEST_CASE("With the setting tray the close button hides the window") {
    CHECK(closeAction(OnClose::Tray, 3, WindowButton, true) == Hide);
}

TEST_CASE("With the setting tray and no icon the close button does what it does with ask") {
    CHECK(closeAction(OnClose::Tray, 1, WindowButton, false) == Ask);
    CHECK(closeAction(OnClose::Tray, 0, WindowButton, false) == Quit);
}

TEST_CASE("With the setting tray the command to quit quits") {
    CHECK(closeAction(OnClose::Tray, 3, QuitCommand, true) == Quit);
}

TEST_CASE("There is an icon only with the setting tray") {
    Snapshot snapshot = mockSnapshot();
    snapshot.gui.on_close = "ask";
    CHECK(trayWanted(snapshot, true) == std::nullopt);
}

TEST_CASE("The icon says how many downloads download, and has the entries of its menu") {
    Snapshot snapshot = mockSnapshot();
    snapshot.gui.on_close = "tray";
    // It has a run and waits for a slot.
    snapshot.folders.front().rows.front().waiting = true;

    CHECK(trayWanted(snapshot, true) == TrayContent{.tip = "dwso: 2 downloading",
                                                    .labels = {"Open dwso", "Resume all", "Pause all", "Quit"},
                                                    .dark = true});
}

}  // namespace
}  // namespace dwso
