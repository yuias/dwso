#include <algorithm>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

#include "ui/look_icons.h"
#include "window_fixture.h"

namespace dwso {
namespace {

bool drawsIcon(const WindowFixture& f, IconName name) {
    return std::ranges::any_of(f.canvas.calls, [&](const DrawCall& call) { return call.icon == &iconOf(name); });
}

// Clicks the box of the limit and types, which replaces what was in it.
void type(WindowFixture& f, std::string_view text) {
    f.click("limit");
    REQUIRE(f.window.focusedField() != nullptr);
    f.window.focusedField()->insertText(text);
    f.draw();
}

std::string box(const WindowFixture& f) {
    // The text of the field starts inside it.
    const std::vector<std::string> shown = f.textsIn(f.rectOf("limit"));
    REQUIRE(shown.size() == 1);
    return shown[0];
}

TEST_CASE("The buttons and the limit are where the mock has them") {
    WindowFixture f(mockSnapshot());
    // Buttons of 36 in a bar of 48 under the 40 of the title, 8 from the edges and 4 apart.
    CHECK(f.rectOf("tool", "gui-cmd-add") == Rect{8, 46, 36, 36});
    CHECK(f.rectOf("tool", "gui-cmd-paste") == Rect{48, 46, 36, 36});
    // Behind a separator of 1 with 8 on each side.
    CHECK(f.rectOf("tool", "gui-cmd-resume-all") == Rect{149, 46, 36, 36});
    CHECK(f.rectOf("tool", "gui-cmd-settings") == Rect{1076, 46, 36, 36});
    // After four separators, the label of five characters and its margin.
    CHECK(f.rectOf("limit") == Rect{516, 50, 56, 28});
}

TEST_CASE("The buttons of what is not there yet are shown and off") {
    WindowFixture f(mockSnapshot());
    for (const char* const name : {"gui-cmd-add", "gui-cmd-new-folder", "gui-cmd-delete", "gui-cmd-settings"}) {
        const Element* const element = f.find("tool", name);
        REQUIRE(element != nullptr);
        CHECK_FALSE(element->enabled);
    }
}

TEST_CASE("A click on a button runs its command") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    f.click("tool", "gui-cmd-resume-all");
    CHECK(f.host.sent<intent::ResumeAll>().size() == 1);
}

TEST_CASE("Start or pause shows what it would do to the focused row") {
    WindowFixture f(mockSnapshot());
    f.click("folder", "k1");
    f.click("row", mockSnapshot().folders[0].rows[5].id.text());
    CHECK(drawsIcon(f, IconName::Start));
    CHECK_FALSE(drawsIcon(f, IconName::Pause));
    f.click("row", mockSnapshot().folders[0].rows[0].id.text());
    CHECK(drawsIcon(f, IconName::Pause));
}

TEST_CASE("A number typed as the limit is sent once, on Enter, and shown until a snapshot has it") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    type(f, "5");
    f.key(Key::Enter);
    CHECK(f.window.focusedField() == nullptr);
    CHECK(box(f) == "5");
    // A snapshot from before the change.
    f.show(mockSnapshot());
    CHECK(box(f) == "5");
    f.click("tool", "gui-cmd-pause-all");
    REQUIRE(f.host.sent<intent::SetMaxConcurrent>().size() == 1);
    CHECK(f.host.sent<intent::SetMaxConcurrent>()[0].limit == 5);

    // Another limit than the one before the change wins.
    Snapshot other = mockSnapshot();
    other.limit = 4;
    f.show(other);
    CHECK(box(f) == "4");
}

TEST_CASE("Escape gives the box of the limit back what it had") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    type(f, "5");
    f.key(Key::Escape);
    CHECK(box(f) == "3");
    CHECK(f.host.intents.empty());
}

TEST_CASE("A text that is no number from 1 up gives way to the limit") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    type(f, "0");
    f.key(Key::Enter);
    CHECK(box(f) == "3");
    CHECK(f.host.intents.empty());
}

TEST_CASE("Leaving the box of the limit sends the number") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    type(f, "5");
    // On the title of the tree.
    f.click(Point{100, 100});
    REQUIRE(f.host.sent<intent::SetMaxConcurrent>().size() == 1);
}

TEST_CASE("A window that is no longer in use gives the box of the limit its number back and sends nothing") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    type(f, "5");
    f.window.setShellState({.active = false});
    f.draw();
    CHECK(f.window.focusedField() == nullptr);
    CHECK(box(f) == "3");
    CHECK(f.host.intents.empty());
}

TEST_CASE("A limit that was refused is not shown any longer") {
    WindowFixture f(mockSnapshot());
    type(f, "5");
    f.key(Key::Enter);
    f.window.onEvent(ui_event::Noticed{.notice = notice::Failed{}});
    f.draw();
    CHECK(box(f) == "3");
}

}  // namespace
}  // namespace dwso
