#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "window_fixture.h"

namespace dwso {
namespace {

constexpr Rect kSummary{217, 88, 903, 36};
constexpr Rect kStatusBar{0, 668, 1120, 32};

TEST_CASE("A download that waits for a slot counts as pending") {
    Snapshot snapshot = mockSnapshot();
    snapshot.folders[0].rows[1].waiting = true;
    WindowFixture f(snapshot);
    f.click("folder", "k1");
    CHECK(f.textsIn(kSummary) ==
          std::vector<std::string>{"Total", "7", "Downloading", "2", "Pending", "3", "Paused", "1", "Failed", "1"});
    // Nor does it count among those that run.
    const std::vector<std::string> status = f.textsIn(kStatusBar);
    CHECK(status == std::vector<std::string>{"Undo", "2", "Downloading", "2", "Limit", "3", "Speed", "3.4 MB/s"});
}

TEST_CASE("History counts what was completed and what was deleted and has a search field") {
    WindowFixture f(mockSnapshot());
    f.click("history");
    CHECK(f.textsIn({217, 88, 600, 36}) == std::vector<std::string>{"Total", "5", "Completed", "3", "Deleted", "2"});
    // At the end of the line, 240 wide, with the padding of the pane after it.
    CHECK(f.rectOf("search") == Rect{868, 90, 240, 32});
}

TEST_CASE("Undo in the status bar asks for the last deletion back") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    f.click("undo");
    REQUIRE(f.host.intents.size() == 1);
    CHECK(f.host.sent<intent::UndoDelete>().size() == 1);
}

TEST_CASE("A notice of an error is on the fill of errors") {
    WindowFixture f(mockSnapshot());
    f.window.onEvent(ui_event::Noticed{.notice = notice::Skipped{.count = 2}});
    f.draw();
    CHECK(f.shows("2 item(s) skipped: pause them first"));
    bool filled = false;
    for (const DrawCall& call : f.canvas.calls) {
        if (call.type == DrawCall::Type::Fill && call.color == tokens::kDark.error_soft) {
            filled = call.rect.x == 0 && call.rect.y == kStatusBar.y && call.rect.height == kStatusBar.height;
        }
    }
    CHECK(filled);
}

TEST_CASE("A drag over a folder row marks it and names it in the status bar") {
    WindowFixture f(mockSnapshot());
    f.window.dragOver(WindowFixture::centreOf(f.rectOf("folder", "k2")));
    f.draw();
    CHECK(f.fills({0, 150, 216, 30}, tokens::kDark.drop_target));
    CHECK(f.shows("Drop to add to Music"));

    f.window.dragLeave();
    f.draw();
    CHECK_FALSE(f.shows("Drop to add to Music"));
}

}  // namespace
}  // namespace dwso
