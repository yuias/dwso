#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>

#include "contract/snapshot.h"
#include "support/mock_data.h"
#include "tui/screen_fixture.h"

namespace dwso::tui_test {
namespace {

// The mock data with the download that has an error, headers and a log as the focused one.
Snapshot failedSnapshot() {
    Snapshot snapshot = mockSnapshot();
    snapshot.focused = mockFocus(snapshot.folders[0].rows.back());
    return snapshot;
}

TEST_CASE("The details have the error before the address and the log with the newest entry first") {
    Fixture f;
    f.show(failedSnapshot());
    f.showMovies();
    f.press(U'G');
    f.draw(120, 70);

    const std::optional<Place> error = f.find("HTTP 404 - Not Found");
    const std::optional<Place> url = f.find("https://cdn.example.com/videos/sample-video-4k.mkv");
    const std::optional<Place> newest = f.find("Max retries (3) exceeded");
    const std::optional<Place> older = f.find("Download failed (attempt 3)");
    REQUIRE((error && url && newest && older));
    CHECK(error->y < url->y);
    CHECK(url->y < newest->y);
    CHECK(newest->y < older->y);
    CHECK(f.find("<redacted>"));
    CHECK_FALSE(f.find("7f3a9c0b"));
}

TEST_CASE("On 120 by 30 the list is above the details, beside the tree") {
    Fixture f;
    f.show(failedSnapshot());
    f.showMovies();
    f.press(U'G');
    f.draw(120, 30);

    INFO(f.text());
    CHECK(f.find("Folders").value().y == 0);
    CHECK(f.find("Movies 7").value().y == 0);
    CHECK(f.find("Details").value().y == 18);
    CHECK(f.line(29).find("Speed") != std::string::npos);
}

TEST_CASE("Log entries that arrive do not move a text that shows older ones") {
    Fixture f;
    Snapshot snapshot = failedSnapshot();
    f.show(snapshot);
    f.showMovies();
    f.press(U'G');
    f.press(KeyCode::Tab);
    f.draw(120, 30);
    f.press(KeyCode::End);
    f.draw(120, 30);
    f.press(U'k');
    f.draw(120, 30);
    CHECK_FALSE(f.find("Download task created"));  // the oldest entry, scrolled one line past
    const int before = f.find("Starting download").value().y;

    snapshot.focused->task.logs.push_back({.message = "arrived later"});
    f.show(snapshot);
    f.draw(120, 30);
    CHECK(f.find("Starting download").value().y == before);
    CHECK_FALSE(f.find("arrived later"));
}

}  // namespace
}  // namespace dwso::tui_test
