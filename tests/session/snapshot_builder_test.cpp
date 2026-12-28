#include "session/snapshot_builder.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <map>
#include <string>
#include <vector>

#include "base/file.h"
#include "base/time.h"
#include "base/uuid.h"
#include "engine/fake_attempts.h"
#include "model/settings.h"
#include "model/task.h"

namespace dwso {
namespace {

using testing::Fixture;
using testing::makeTask;
using namespace std::chrono_literals;

TEST_CASE("a snapshot has the folders by name, with what runs, waits and was completed") {
    Fixture fixture({.total = 1, .configure = [](Config& config) { config.folders["c"] = {.name = "Archive"}; }});
    const Uuid running = fixture.add("http://host.test/one.bin");
    const Uuid waiting = fixture.add("http://host.test/two.bin");
    DownloadTask done = makeTask("http://host.test/done.bin", "a", DownloadStatus::Completed);
    done.started_at = done.created_at + 10s;
    done.completed_at = done.created_at + 70s;
    fixture.downloads->addToHistory(done);
    fixture.start(running);
    fixture.start(waiting);
    fixture.until([&] { return fixture.attempts.running(running) != nullptr; });
    TaskAccess& access = *fixture.attempts.running(running)->access;
    access.task(running).size = 10'000;
    fixture.clock += 10s;
    access.progress(running, 1000);

    BuildCounts counts;
    const Snapshot snapshot = buildSnapshot(
            *fixture.downloads, {.undo_batches = 2, .now = *fixture.task(running).started_at + 75s}, counts);

    REQUIRE(snapshot.folders.size() == 3);
    CHECK(snapshot.folders[0].name == "Archive");
    CHECK(snapshot.folders[1].name == "default");
    CHECK(snapshot.folders[1].is_default);
    CHECK(snapshot.folders[2].name == "other");
    CHECK(snapshot.limit == 1);
    CHECK(snapshot.active);
    CHECK(snapshot.undo_batches == 2);

    REQUIRE(snapshot.folders[1].rows.size() == 2);
    const Row& one = snapshot.folders[1].rows[0];
    CHECK(one.id == running);
    CHECK(one.shownStatus() == DownloadStatus::Downloading);
    CHECK(one.in_flight);
    CHECK(one.downloaded == 1000);
    CHECK(one.speed == 100.0);
    CHECK(one.remaining == 90);
    CHECK(one.elapsed == 75);
    const Row& two = snapshot.folders[1].rows[1];
    CHECK(two.id == waiting);
    CHECK(two.waiting);
    CHECK(two.shownStatus() == DownloadStatus::Pending);
    CHECK(two.in_flight);
    CHECK_FALSE(two.speed);
    CHECK_FALSE(two.remaining);
    CHECK_FALSE(two.elapsed);

    REQUIRE(snapshot.history.size() == 1);
    CHECK(snapshot.history[0].id == done.id);
    CHECK_FALSE(snapshot.history[0].in_flight);
    CHECK(snapshot.history[0].elapsed == 60);
    CHECK_FALSE(snapshot.focused);
    CHECK(counts.task_copies == 0);
}

TEST_CASE("the retries of a row are those that were made, not the failed attempts") {
    DownloadTask failed = makeTask("http://host.test/failed.bin", "a", DownloadStatus::Error);
    failed.retry_count = 4;
    // A file can say this, although no run ends so.
    const DownloadTask untried = makeTask("http://host.test/untried.bin", "a", DownloadStatus::Error);
    DownloadTask paused = makeTask("http://host.test/paused.bin", "a", DownloadStatus::Paused);
    paused.retry_count = 2;
    Fixture fixture({.tasks = {failed, untried, paused}});

    BuildCounts counts;
    const Snapshot snapshot = buildSnapshot(*fixture.downloads, {}, counts);

    REQUIRE_FALSE(snapshot.folders.empty());
    const std::vector<Row>& rows = snapshot.folders.front().rows;
    REQUIRE(rows.size() == 3);
    CHECK(rows[0].retries == 3);
    CHECK(rows[1].retries == 0);
    CHECK(rows[2].retries == 2);
}

TEST_CASE("only the focused download is copied, with its log and the directory of its file") {
    DownloadTask first = makeTask();
    first.logs.push_back({.timestamp = first.created_at, .message = "first"});
    DownloadTask second = makeTask("http://host.test/other.bin");
    second.logs.push_back({.timestamp = second.created_at, .message = "second"});
    std::string folder;
    Fixture fixture({.tasks = {first, second}, .configure = [&](Config& config) {
                         config.folders["a"].auto_date_directory = true;
                         folder = config.folders["a"].save_path;
                     }});
    // As a record of the folder has it, so that the file goes into the directory of the day.
    REQUIRE(fixture.downloads->setSavePath(second.id, folder));

    BuildCounts counts;
    const Snapshot snapshot = buildSnapshot(*fixture.downloads, {.focus = second.id}, counts);

    REQUIRE(snapshot.focused);
    CHECK(snapshot.focused->task.logs == second.logs);
    CHECK(snapshot.focused->directory == pathText(saveDirectory(fixture.downloads->config(), fixture.task(second.id))));
    // With the date directory, which the folder alone does not name.
    CHECK(snapshot.focused->directory.size() > folder.size());
    CHECK(snapshot.focused->directory.starts_with(folder));
    CHECK(counts.builds == 1);
    CHECK(counts.task_copies == 1);
}

TEST_CASE("a snapshot has the keybindings of the configuration") {
    Fixture fixture({.configure = [](Config& config) { config.keybindings = {{"quit", {"x"}}, {"undo", {}}}; }});
    BuildCounts counts;

    const Snapshot snapshot = buildSnapshot(*fixture.downloads, {}, counts);

    CHECK(snapshot.keybindings == std::map<std::string, std::vector<std::string>>{{"quit", {"x"}}, {"undo", {}}});
}

}  // namespace
}  // namespace dwso
