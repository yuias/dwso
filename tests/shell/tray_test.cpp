// The window of the icon is never shown, and a fake stands for the notification area. No menu is opened.

#include "shell/windows/tray.h"

#include <catch2/catch_test_macros.hpp>

#include <utility>
#include <vector>

#include "fake_area.h"

namespace dwso {
namespace {

struct Icon {
    FakeArea area;
    std::vector<TrayCommand> posted;
    bool drawable = true;
    std::vector<std::pair<bool, int>> drawn;  // the theme and size that each icon was asked for in
    Tray tray{area.notify(), [this](TrayCommand command) { posted.push_back(command); },
              [this](bool dark, int pixels) {
                  if (!drawable) return wil::unique_hicon();
                  drawn.emplace_back(dark, pixels);
                  // Any icon that is one of its own.
                  return wil::unique_hicon(::CopyIcon(::LoadIconW(nullptr, IDI_APPLICATION)));
              }};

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
    CHECK(icon.drawn.size() == 2);  // for a scaling that may be another one now
}

TEST_CASE("An icon that cannot be added again after a restart of Explorer is told as gone") {
    Icon icon;
    icon.tray.show({.tip = "dwso"});
    icon.area.takes = false;

    icon.restartExplorer();

    CHECK(icon.posted == std::vector{TrayCommand::IconGone});
}

TEST_CASE("A new scaling draws the icon again in its size") {
    Icon icon;
    icon.tray.show({.tip = "dwso"});
    const HICON before = icon.area.icon;

    ::SendMessageW(icon.tray.hwnd(), WM_DPICHANGED, MAKEWPARAM(144, 144), 0);

    CHECK(icon.drawn.back().second == 24);
    CHECK(icon.area.icon != before);
}

TEST_CASE("Another theme draws the icon again") {
    Icon icon;
    icon.tray.show({.tip = "dwso", .dark = false});
    const HICON before = icon.area.icon;

    icon.tray.show({.tip = "dwso", .dark = true});

    CHECK(icon.drawn.back().first);
    CHECK(icon.area.icon != before);
}

TEST_CASE("An icon that could not be drawn at first takes the place of that of Windows later") {
    Icon icon;
    icon.drawable = false;
    icon.tray.show({.tip = "dwso"});
    const HICON of_windows = icon.area.icon;
    icon.drawable = true;

    icon.tray.completeIcon();

    CHECK(icon.area.icon != of_windows);
}

TEST_CASE("A click on the icon asks to open the window") {
    Icon icon;
    icon.tray.show({.tip = "dwso"});
    ::SendMessageW(icon.tray.hwnd(), Tray::kCallbackMessage, 0, MAKELPARAM(NIN_SELECT, 1));
    CHECK(icon.posted == std::vector{TrayCommand::Open});
}

}  // namespace
}  // namespace dwso
