#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "window_fixture.h"

namespace dwso {
namespace {

constexpr Rect kLower{217, 404, 903, 264};
const std::string kCookie = "sid=7f3a9c0b51d2e8a4";

// The row of the mock whose server answered 404.
const Row& failedRow(const Snapshot& snapshot) { return snapshot.folders[0].rows[6]; }

// The window with that row clicked, and then the snapshot that has its task.
void focusRow(WindowFixture& f, Snapshot snapshot, const Row& row, FocusedTask focused) {
    f.click("folder", "k1");
    f.click("row", row.id.text());
    snapshot.focused = std::move(focused);
    f.show(std::move(snapshot));
}

TEST_CASE(
        "A status of an error has its title and advice, a secret header is nowhere, and the save path is the "
        "directory of the file") {
    WindowFixture f;
    // Narrow, so that texts are cut and are also in tooltips.
    f.area = {0, 0, 720, 700};
    const Snapshot snapshot = mockSnapshot();
    f.show(snapshot);
    FocusedTask focused = mockFocus(failedRow(snapshot));
    REQUIRE(focused.task.headers.at("Cookie") == kCookie);
    focused.task.save_path = R"(\\example-nas\media\Movies)";
    focused.directory = R"(\\example-nas\media\Movies\2026-12-21)";
    focusRow(f, snapshot, failedRow(snapshot), focused);
    // To the end of the pane, where the headers are.
    f.window.wheel({.position = {300, 600}, .x = 0, .y = -100, .ctrl = false});
    f.draw();

    CHECK(f.shows("HTTP 404 - Not Found  The file no longer exists at this URL."));
    CHECK(f.shows(focused.directory));
    CHECK_FALSE(f.shows(focused.task.save_path));
    CHECK(f.shows("Cookie: <redacted>"));
    for (const DrawCall& call : f.canvas.calls) CHECK_FALSE(call.text.contains(kCookie));
    for (const Element& element : f.window.elements()) {
        CHECK_FALSE(element.name.contains(kCookie));
        CHECK_FALSE(element.tooltip.contains(kCookie));
    }
    CHECK(std::ranges::any_of(f.window.elements(),
                              [](const Element& element) { return element.tooltip == "Cookie: <redacted>"; }));
}

TEST_CASE("An error without a status of an error is shown by its message") {
    const Snapshot snapshot = mockSnapshot();
    WindowFixture f(snapshot);
    FocusedTask focused = mockFocus(failedRow(snapshot));
    focused.task.last_status_code = 200;
    focused.task.error_message = "Connection was reset";
    focusRow(f, snapshot, failedRow(snapshot), focused);
    CHECK(f.shows("Connection was reset"));
}

TEST_CASE("A download that waits for a slot says so, and one without a referrer has that of the policy") {
    Snapshot snapshot = mockSnapshot();
    snapshot.folders[0].rows[1].waiting = true;
    const Row& row = snapshot.folders[0].rows[1];
    WindowFixture f(snapshot);
    focusRow(f, snapshot, row, mockFocus(row));
    const std::vector<std::string> shown = f.textsIn(kLower);
    CHECK(std::ranges::find(shown, "Waiting for a free slot") != shown.end());
    CHECK(std::ranges::find(shown, "(referrer policy)") != shown.end());
    // It has none.
    CHECK(std::ranges::find(shown, "Headers") == shown.end());
}

TEST_CASE("Details and log show nothing of a download that no longer has the focus") {
    const Snapshot snapshot = mockSnapshot();
    WindowFixture f(snapshot);
    focusRow(f, snapshot, failedRow(snapshot), mockFocus(failedRow(snapshot)));
    REQUIRE(f.textsIn(kLower).size() > 2);

    // The snapshot still has the task of the row before.
    f.click("row", snapshot.folders[0].rows[0].id.text());
    CHECK(f.textsIn(kLower) == std::vector<std::string>{"Details", "Log"});
}

TEST_CASE("Closing a pane gives its width to the other") {
    WindowFixture f(mockSnapshot());
    CHECK_FALSE(f.fills(kLower, tokens::kDark.field));
    f.click("close", "details");
    CHECK(f.fills(kLower, tokens::kDark.field));
    CHECK(f.find("close", "details") == nullptr);
}

}  // namespace
}  // namespace dwso
