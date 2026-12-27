// The window of the icon is never shown, and a fake stands for the notification area. No menu is opened.

#include "shell/windows/tray.h"

#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "fake_area.h"

namespace dwso {
namespace {

struct Icon {
    FakeArea area;
    std::vector<TrayCommand> posted;
    Tray tray{area.notify(), [this](TrayCommand command) { posted.push_back(command); }};

    // Explorer restarted: its area is empty, and it says that there is a taskbar again.
    void restartExplorer() {
        area.has = false;
        ::SendMessageW(tray.hwnd(), ::RegisterWindowMessageW(L"TaskbarCreated"), 0, 0);
    }
};

TEST_CASE("An icon that was refused is added when it is asked about") {
    Icon icon;
    icon.area.takes = false;
    icon.tray.show({.tip = "dwso"});
    CHECK(icon.posted == std::vector{TrayCommand::IconGone});

    icon.area.takes = true;

    CHECK(icon.tray.ready());
    CHECK(icon.area.has);
}

TEST_CASE("A restart of Explorer adds the icon again") {
    Icon icon;
    icon.tray.show({.tip = "dwso"});

    icon.restartExplorer();

    CHECK(icon.area.has);
    CHECK(icon.posted.empty());
}

TEST_CASE("An icon that cannot be added again after a restart of Explorer is told as gone") {
    Icon icon;
    icon.tray.show({.tip = "dwso"});
    icon.area.takes = false;

    icon.restartExplorer();

    CHECK(icon.posted == std::vector{TrayCommand::IconGone});
}

TEST_CASE("A click on the icon asks to open the window") {
    Icon icon;
    icon.tray.show({.tip = "dwso"});
    ::SendMessageW(icon.tray.hwnd(), Tray::kCallbackMessage, 0, MAKELPARAM(NIN_SELECT, 1));
    CHECK(icon.posted == std::vector{TrayCommand::Open});
}

}  // namespace
}  // namespace dwso
