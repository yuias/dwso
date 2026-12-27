#include "ui/dialogs/info.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <vector>

#include "window_fixture.h"

namespace dwso {
namespace {

TEST_CASE("The shortcuts are 18 lines of a key and what it does") {
    WindowFixture f(mockSnapshot());
    f.key(Key::F1);
    std::vector<std::string> texts;
    for (const DrawCall& call : f.canvas.calls) {
        if (call.type == DrawCall::Type::Text) texts.push_back(call.text);
    }
    // The dialog is drawn last: its title, the lines and the button.
    REQUIRE(texts.size() > 38);
    const std::vector<std::string> shown(texts.end() - 38, texts.end());
    CHECK(shown == std::vector<std::string>{"Keyboard shortcuts",
                                            "Ctrl+N",
                                            "Add download",
                                            "Ctrl+V",
                                            "Paste links",
                                            "Space",
                                            "Start or pause",
                                            "Delete",
                                            "Delete",
                                            "Ctrl+Z",
                                            "Undo",
                                            "F2",
                                            "Edit",
                                            "Ctrl+C",
                                            "Copy URL",
                                            "Alt+Up",
                                            "Move up",
                                            "Alt+Down",
                                            "Move down",
                                            "Ctrl+A",
                                            "Select all",
                                            "Esc",
                                            "Clear selection, close a dialog",
                                            "Tab",
                                            "Next pane",
                                            "Ctrl+,",
                                            "Settings",
                                            "F1",
                                            "Keyboard shortcuts",
                                            "Ctrl+Q",
                                            "Quit",
                                            "Arrows",
                                            "Move in the list",
                                            "Home, End",
                                            "First or last row",
                                            "Page Up, Down",
                                            "Move by a page",
                                            "Close"});
}

TEST_CASE("About of the Help menu shows the version and the control pipe") {
    WindowFixture f(mockSnapshot());
    f.click("menu-bar", "4");
    f.click("menu", "1");
    CHECK(f.shows("1.2.3 (abcdef0)"));
    CHECK(f.shows(R"(\\.\pipe\dwso-test)"));
}

}  // namespace
}  // namespace dwso
