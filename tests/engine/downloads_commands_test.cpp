#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/file.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/fake_attempts.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/messages.h"
#include "model/task.h"

namespace dwso {
namespace {

using testing::Fixture;
using testing::makeTask;
using namespace std::chrono_literals;
using Kind = DownloadEvent::Kind;

AddReport added(Fixture& f, AddRequest request) {
    auto report = f.complete(f.downloads->add(std::move(request)));
    REQUIRE(report.has_value());
    return std::move(*report);
}

std::vector<std::string> urls(const AddReport& report) {
    std::vector<std::string> urls;
    for (const AddedTask& task : report.added) urls.push_back(task.url);
    return urls;
}

std::vector<Uuid> order(const Fixture& f, std::string_view folder) {
    std::vector<Uuid> ids;
    for (const DownloadTask& task : f.downloads->tasks(folder)) ids.push_back(task.id);
    return ids;
}

void updateConfig(Fixture& f, std::function<void(Config&)> change) {
    const auto updated = f.complete(
            f.downloads->updateConfig([edit = std::move(change)](Config& config) -> std::expected<void, ConfigError> {
                edit(config);
                return {};
            }));
    REQUIRE(updated.has_value());
}

// Changes config.toml as a user with an editor would: the engine does not know of it until it reads the file.
void editConfigFile(Fixture& f, const std::function<void(Config&)>& change) {
    Config config = f.downloads->config();
    change(config);
    ConfigFile file(f.directory.configFile(), pathText(f.temp.path()));
    file.load();
    REQUIRE(file.save(config));
}

// What an attempt stores for the file that it writes.
void settle(DownloadTask& task) {
    task.filename_settled = true;
    task.downloaded = 10;
    task.size = 20;
    task.etag = "\"tag\"";
    task.last_modified = "Wed, 21 Oct 2015 07:28:00 GMT";
}

bool hasPart(const DownloadTask& task) {
    return task.filename_settled && task.downloaded == 10 && task.size == 20 && task.etag && task.last_modified;
}

bool forgotten(const DownloadTask& task) {
    return !task.filename_settled && task.downloaded == 0 && !task.size && !task.etag && !task.last_modified;
}

// A paused task with a part, as an earlier attempt left it.
Uuid addSettled(Fixture& f, const std::string& name, const std::string& folder = "a",
                const std::function<void(DownloadTask&)>& change = {}) {
    const Uuid id = f.add("http://host.test/" + name, folder);
    DownloadTask task = *f.remove(id);
    settle(task);
    task.status = DownloadStatus::Paused;
    if (change) change(task);
    REQUIRE(f.complete(f.downloads->addTask(task)).added.size() == 1);
    return id;
}

// Adding.

TEST_CASE("A range in a URL adds one task for each number") {
    Fixture f;

    const AddReport report = added(f, {.urls = {"http://host.test/f[1-3].zip"}, .folder_id = "a"});

    CHECK(report.skipped.empty());
    CHECK(urls(report) ==
          std::vector<std::string>{"http://host.test/f1.zip", "http://host.test/f2.zip", "http://host.test/f3.zip"});
    CHECK(f.downloads->tasks().size() == 3);
    f.flush();
    CHECK(f.lastWrite().size() == 3);
}

TEST_CASE("Without expansion the brackets stay, and the folder's defaults give way to the request") {
    Fixture f({.configure = [](Config& config) {
        config.folders["a"].default_headers = {{"X-Default", "1"}, {"x-test", "folder"}, {"Referer", "folder"}};
    }});

    const AddReport report = added(f, {.urls = {"http://host.test/f[1-3].zip"},
                                       .folder_id = "a",
                                       .referrer = "https://example.org/",
                                       .headers = {{"X-Test", "1"}, {"referer", "header"}},
                                       .expand = false});

    REQUIRE(report.added.size() == 1);
    CHECK(report.added[0].url == "http://host.test/f[1-3].zip");
    CHECK(report.added[0].folder_id == "a");
    CHECK_FALSE(report.added[0].started);
    CHECK_FALSE(report.added[0].start_error);
    CHECK(f.task(report.added[0].id).headers ==
          std::map<std::string, std::string>{{"Referer", "https://example.org/"}, {"X-Default", "1"}, {"X-Test", "1"}});
}

TEST_CASE("A text that is no URL, and a range that cannot be expanded, are skipped") {
    Fixture f;

    const AddReport report =
            added(f, {.urls = {"not a url", "http://host.test/[5-1]", "http://host.test/ok"}, .folder_id = "a"});

    CHECK(urls(report) == std::vector<std::string>{"http://host.test/ok"});
    CHECK(report.skipped ==
          std::vector<SkippedUrl>{{"not a url", "invalid_url"}, {"http://host.test/[5-1]", "invalid_url"}});
    CHECK(f.downloads->tasks().size() == 1);
}

TEST_CASE("A folder is given by key or name, and none is the folder named default") {
    Fixture f;
    const std::string folder = GENERATE("b", "other");

    CHECK(added(f, {.urls = {"http://host.test/1"}, .folder_id = folder}).added.at(0).folder_id == "b");
    CHECK(added(f, {.urls = {"http://host.test/2"}}).added.at(0).folder_id == "a");
}

TEST_CASE("Without a folder named default, a URL goes to the first folder by name") {
    Fixture f({.configure = [](Config& config) {
        config.folders["a"].name = "zoo";
        config.folders["b"].name = "ark";
    }});

    CHECK(added(f, {.urls = {"http://host.test/1"}}).added.at(0).folder_id == "b");
}

TEST_CASE("An unknown folder adds nothing") {
    Fixture f;

    const auto report = f.complete(f.downloads->add({.urls = {"http://host.test/1"}, .folder_id = "none"}));

    REQUIRE_FALSE(report.has_value());
    CHECK(report.error().message == "unknown folder");
    CHECK(f.downloads->tasks().empty());
}

TEST_CASE("A folder that prevents duplicates skips a URL that it has, whatever the status") {
    Fixture f({.configure = [](Config& config) { config.folders["a"].prevent_duplicate_url = true; }});
    const std::string url = "http://host.test/f.zip";

    const Uuid first = added(f, {.urls = {url}, .folder_id = "a"}).added.at(0).id;
    f.start(first);
    f.succeed(first);
    // A finished one is not in the folder any more.
    const Uuid second = added(f, {.urls = {url}, .folder_id = "a"}).added.at(0).id;
    f.pause(second);
    const AddReport again = added(f, {.urls = {url}, .folder_id = "a"});
    CHECK(again.added.empty());
    CHECK(again.skipped == std::vector<SkippedUrl>{{url, "duplicate"}});
    CHECK(added(f, {.urls = {url}, .folder_id = "b"}).added.size() == 1);
    CHECK(added(f, {.urls = {url}, .folder_id = "b"}).added.size() == 1);
}

TEST_CASE("A new task is started when the request or its folder asks for it") {
    const bool immediate = GENERATE(false, true);
    const bool auto_start = GENERATE(false, true);
    Fixture f({.configure = [&](Config& config) { config.folders["a"].auto_start_downloads = auto_start; }});

    const AddReport report = added(f, {.urls = {"http://host.test/f"}, .folder_id = "a", .immediate = immediate});

    const AddedTask& entry = report.added.at(0);
    CHECK(entry.started == (immediate || auto_start));
    CHECK_FALSE(entry.start_error);
    CHECK(f.task(entry.id).status == (entry.started ? DownloadStatus::Downloading : DownloadStatus::Pending));
    CHECK(f.countEvents(Kind::Started, entry.id) == (entry.started ? 1 : 0));
}

TEST_CASE("Nothing that is added is started when the request does not allow it") {
    Fixture f({.configure = [](Config& config) { config.folders["a"].auto_start_downloads = true; }});

    const AddReport report =
            added(f, {.urls = {"http://host.test/f"}, .folder_id = "a", .immediate = true, .may_start = false});

    CHECK_FALSE(report.added.at(0).started);
    CHECK(f.task(report.added.at(0).id).status == DownloadStatus::Pending);
    CHECK_FALSE(f.downloads->hasRuns());
}

// Five tasks of one host fail, which pauses the host.
void pauseHost(Fixture& f) {
    for (int i = 0; i < 5; ++i) {
        const Uuid id = f.add("http://failing.test/" + std::to_string(i));
        f.start(id);
        f.finish(id, {.error = "boom"});
        f.until([&] { return !f.downloads->hasRuns(); });
    }
}

TEST_CASE("A refused start keeps the new task and says why") {
    Fixture f;
    pauseHost(f);
    updateConfig(f, [](Config& config) { config.folders["a"].auto_start_downloads = true; });

    const AddReport report = added(f, {.urls = {"http://failing.test/new"}, .folder_id = "a"});

    const AddedTask& entry = report.added.at(0);
    CHECK_FALSE(entry.started);
    CHECK(entry.start_error == "Circuit breaker open for domain 'failing.test'. Too many consecutive failures.");
    CHECK(f.task(entry.id).status == DownloadStatus::Pending);
}

// Records that come back.

TEST_CASE("Records that were removed come back as they were, except that none of them is running") {
    const std::vector<DownloadStatus> statuses{DownloadStatus::Pending, DownloadStatus::Paused, DownloadStatus::Error,
                                               DownloadStatus::Pending};
    std::vector<DownloadTask> tasks;
    for (const DownloadStatus status : statuses) {
        tasks.push_back(makeTask("http://host.test/" + std::to_string(tasks.size())));
        tasks.back().status = status;
    }
    Fixture f({.tasks = tasks});
    f.start(tasks[3].id);
    DownloadTask finished = makeTask("http://host.test/done");
    finished.status = DownloadStatus::Completed;
    f.downloads->addToHistory(finished);
    std::vector<Uuid> ids;
    for (const DownloadTask& task : tasks) ids.push_back(task.id);

    auto removed = f.complete(f.downloads->remove(ids));
    std::vector<DownloadTask> batch;
    for (auto& each : removed) {
        REQUIRE(each.has_value());
        REQUIRE(each->has_value());
        batch.push_back(**each);
        DownloadTask entry = **each;
        entry.status = DownloadStatus::Deleted;
        f.downloads->addToHistory(entry);
    }
    CHECK(batch[3].status == DownloadStatus::Downloading);
    for (const Uuid id : ids) CHECK(f.downloads->historyTask(id)->status == DownloadStatus::Deleted);

    for (const DownloadTask& task : batch) {
        REQUIRE(f.complete(f.downloads->addTask(task)).added.size() == 1);
        CHECK(f.downloads->removeFromHistory(task.id));
    }

    const std::vector<DownloadStatus> expected{DownloadStatus::Pending, DownloadStatus::Paused, DownloadStatus::Error,
                                               DownloadStatus::Paused};
    for (size_t i = 0; i < ids.size(); ++i) CHECK(f.task(ids[i]).status == expected[i]);
    CHECK(f.downloads->history().size() == 1);
    f.flush();
    CHECK(f.lastWrite().size() == 4);
}

TEST_CASE("A record of a folder that is gone goes to the default folder, and one that is there is not added twice") {
    Fixture f;
    DownloadTask task = makeTask("http://host.test/f", "gone");
    task.status = DownloadStatus::Completed;
    task.filename = "a/b";

    const AddReport first = f.complete(f.downloads->addTask(task));
    const AddReport second = f.complete(f.downloads->addTask(task));

    CHECK(first.added.size() == 1);
    CHECK(f.task(task.id).folder_id == "a");
    CHECK(f.task(task.id).status == DownloadStatus::Pending);
    CHECK(f.task(task.id).filename == "a_b");
    CHECK(second.added.empty());
    CHECK(second.skipped.size() == 1);
    CHECK(f.downloads->tasks().size() == 1);
}

TEST_CASE("A record that comes back is skipped when its folder prevents duplicates and has the URL") {
    Fixture f({.configure = [](Config& config) { config.folders["a"].prevent_duplicate_url = true; }});
    const Uuid id = f.add("http://host.test/f");
    const DownloadTask removed = *f.remove(id);
    f.add("http://host.test/f");

    const AddReport report = f.complete(f.downloads->addTask(removed));

    CHECK(report.added.empty());
    CHECK(report.skipped == std::vector<SkippedUrl>{{"http://host.test/f", "duplicate"}});
    CHECK(f.downloads->task(id) == nullptr);
}

TEST_CASE("A record that comes back to a folder that starts by itself is started with its count of retries") {
    Fixture f({.attempts = 5, .configure = [](Config& config) { config.folders["a"].auto_start_downloads = true; }});
    DownloadTask task = makeTask();
    task.status = DownloadStatus::Error;
    task.retry_count = 3;

    const AddReport report = f.complete(f.downloads->addTask(task));

    CHECK(report.added.at(0).started);
    CHECK(f.task(task.id).status == DownloadStatus::Downloading);
    CHECK(f.task(task.id).retry_count == 3);
}

TEST_CASE("The part of a record that comes back is forgotten when it could be the file of another one") {
    enum class Meanwhile { Nothing, NameQueued, NameCompleted, OtherDirectoryOfTheName, DirectoryChanged };
    const Meanwhile meanwhile = GENERATE(Meanwhile::Nothing, Meanwhile::NameQueued, Meanwhile::NameCompleted,
                                         Meanwhile::OtherDirectoryOfTheName, Meanwhile::DirectoryChanged);
    CAPTURE(static_cast<int>(meanwhile));
    Fixture f;
    const Uuid id = addSettled(f, "file.bin");
    const DownloadTask removed = *f.remove(id);

    switch (meanwhile) {
        case Meanwhile::Nothing: break;
        case Meanwhile::NameQueued: addSettled(f, "FILE.BIN"); break;
        case Meanwhile::NameCompleted: {
            const Uuid other = addSettled(f, "file.bin");
            f.start(other);
            f.succeed(other);
            break;
        }
        case Meanwhile::OtherDirectoryOfTheName: addSettled(f, "file.bin", "b"); break;
        case Meanwhile::DirectoryChanged:
            updateConfig(f, [](Config& config) { config.folders["a"].auto_date_directory = true; });
            break;
    }
    REQUIRE(f.complete(f.downloads->addTask(removed)).added.size() == 1);

    const bool kept = meanwhile == Meanwhile::Nothing || meanwhile == Meanwhile::OtherDirectoryOfTheName;
    CHECK(hasPart(f.task(id)) == kept);
    CHECK(forgotten(f.task(id)) == !kept);
}

TEST_CASE("A record that was refused as a duplicate is still checked when it comes back later") {
    Fixture f;
    const Uuid id = addSettled(f, "file.bin");
    const DownloadTask removed = *f.remove(id);
    updateConfig(f, [](Config& config) {
        config.folders["a"].auto_date_directory = true;
        config.folders["a"].prevent_duplicate_url = true;
    });
    const Uuid other = f.add("http://host.test/file.bin");
    REQUIRE(f.complete(f.downloads->addTask(removed)).added.empty());
    (void)f.remove(other);

    REQUIRE(f.complete(f.downloads->addTask(removed)).added.size() == 1);

    CHECK(forgotten(f.task(id)));
}

// Batches.

TEST_CASE("Starting all tasks when there is none to start does nothing") {
    Fixture f;

    const BatchCounts counts =
            f.complete(f.downloads->startAll({.statuses = {DownloadStatus::Pending, DownloadStatus::Paused}}));

    CHECK(counts.done == 0);
    CHECK(counts.refused == 0);
    CHECK(counts.busy == 0);
}

TEST_CASE("Starting all tasks follows the order of the line and not that of the folders") {
    const DownloadTask first = makeTask("http://host.test/1", "b");
    const DownloadTask second = makeTask("http://host.test/2", "a");
    Fixture f({.total = 1, .tasks = {first, second}});

    CHECK(f.complete(f.downloads->startAll({.statuses = {DownloadStatus::Pending}})).done == 2);
    f.until([&] { return f.attempts.running(first.id) != nullptr; });

    CHECK(f.waits(second.id));
}

TEST_CASE("A batch starts the tasks of its folder and statuses, as a user does, and never a finished one") {
    const std::optional<std::string> folder = GENERATE(std::optional<std::string>{}, std::optional<std::string>{"a"});
    std::vector<DownloadTask> tasks;
    for (const char* each : {"a", "b"}) {
        for (const DownloadStatus status : {DownloadStatus::Pending, DownloadStatus::Paused, DownloadStatus::Error,
                                            DownloadStatus::Completed, DownloadStatus::Deleted}) {
            tasks.push_back(makeTask("http://host.test/f", each));
            tasks.back().status = status;
            tasks.back().retry_count = 2;
        }
    }
    Fixture f({.total = 20, .tasks = tasks});

    const BatchCounts counts =
            f.complete(f.downloads->startAll({.folder_id = folder,
                                              .statuses = {DownloadStatus::Paused, DownloadStatus::Error,
                                                           DownloadStatus::Completed, DownloadStatus::Deleted}}));

    CHECK(counts.done == (folder ? 2 : 4));
    for (const DownloadTask& task : tasks) {
        const bool chosen = (!folder || task.folder_id == *folder) &&
                            (task.status == DownloadStatus::Paused || task.status == DownloadStatus::Error);
        CHECK(f.task(task.id).status == (chosen ? DownloadStatus::Downloading : task.status));
        CHECK(f.task(task.id).retry_count == (chosen ? 0 : 2));
    }
}

TEST_CASE("A batch counts refused starts and runs that are stopping, and not those that run already") {
    Fixture f({.attempts = 2});
    f.attempts.stubborn = true;
    // Failures that end in Error pause the host of these.
    for (int i = 0; i < 5; ++i) {
        const Uuid id = f.add("http://failing.test/" + std::to_string(i));
        f.start(id);
        f.finish(id, {.error = "boom"});
        f.until([&] { return f.downloads->runState(id) == RunState::RetryBackoff; });
        f.pause(id);
        f.start(id);
        f.finish(id, {.error = "boom"});
        f.until([&] { return f.downloads->runState(id) == RunState::RetryBackoff; });
        f.pause(id);
    }
    updateConfig(f, [](Config&) {});
    const Uuid waiting_for_retry = f.add("http://a.test/1");
    f.start(waiting_for_retry);
    f.finish(waiting_for_retry, {.error = "boom"});
    f.until([&] { return f.downloads->runState(waiting_for_retry) == RunState::RetryBackoff; });
    const Uuid stopping = f.add("http://b.test/1");
    f.start(stopping);
    f.until([&] { return f.attempts.running(stopping) != nullptr; });
    const auto pausing = f.spawn(f.downloads->pause(stopping));
    f.until([&] { return f.downloads->runState(stopping) == RunState::Stopping; });

    const BatchCounts counts = f.complete(f.downloads->startAll(
            {.statuses = {DownloadStatus::Pending, DownloadStatus::Paused, DownloadStatus::Downloading}}));

    CHECK(counts.done == 5);
    CHECK(counts.refused == 0);
    CHECK(counts.busy == 1);
    f.end(stopping, {});
    f.until([&] { return pausing->has_value(); });
}

TEST_CASE("A batch skips the tasks whose host is paused and counts them") {
    Fixture f;
    pauseHost(f);
    f.add("http://failing.test/new");
    f.add("http://working.test/new");

    const BatchCounts counts = f.complete(f.downloads->startAll({.statuses = {DownloadStatus::Pending}}));

    CHECK(counts.done == 1);
    CHECK(counts.refused == 1);
}

TEST_CASE("Pausing all tasks pauses every run and leaves the tasks without one") {
    const std::optional<std::string> folder = GENERATE(std::optional<std::string>{}, std::optional<std::string>{"a"});
    Fixture f({.attempts = 3, .total = 3});
    const Uuid backoff = f.add("http://a.test/1");
    const Uuid other = f.add("http://b.test/2", "b");
    const Uuid attempt = f.add("http://c.test/3");
    const Uuid waiting = f.add("http://d.test/4");
    for (const Uuid id : {backoff, other, attempt, waiting}) f.start(id);
    f.finish(backoff, {.error = "boom"});
    const Uuid pending = f.add("http://e.test/5");
    f.until([&] { return f.downloads->runState(backoff) == RunState::RetryBackoff; });

    const BatchCounts counts = f.complete(f.downloads->pauseAll(folder));

    CHECK(counts.done == (folder ? 3 : 4));
    CHECK(counts.busy == 0);
    for (const Uuid id : {backoff, attempt, waiting}) CHECK(f.task(id).status == DownloadStatus::Paused);
    CHECK(f.task(other).status == (folder ? DownloadStatus::Downloading : DownloadStatus::Paused));
    CHECK(f.downloads->hasRuns() == folder.has_value());
    CHECK(f.task(pending).status == DownloadStatus::Pending);
}

TEST_CASE("Pausing several tasks reports false for one without a run, and leaves it as it is") {
    DownloadTask failed = makeTask();
    failed.status = DownloadStatus::Error;
    const DownloadTask pending = makeTask("http://host.test/2");
    Fixture f({.tasks = {failed, pending}});
    const Uuid running = f.add("http://host.test/3");
    f.start(running);

    const auto paused = f.complete(f.downloads->pauseRunning({failed.id, pending.id, running, Uuid::random()}));

    REQUIRE(paused.size() == 4);
    CHECK(paused[0].value() == false);
    CHECK(paused[1].value() == false);
    CHECK(paused[2].value() == true);
    CHECK(paused[3].value() == false);
    CHECK(f.task(failed.id).status == DownloadStatus::Error);
    CHECK(f.task(pending.id).status == DownloadStatus::Pending);
}

TEST_CASE("Runs of a batch that do not end are each answered with Busy, and stop later") {
    const bool removing = GENERATE(false, true);
    Fixture f({.claim_wait = 1ms});
    f.attempts.stubborn = true;
    std::vector<Uuid> ids;
    for (int i = 0; i < 3; ++i) {
        ids.push_back(f.add("http://host.test/" + std::to_string(i)));
        f.start(ids.back());
    }
    f.until([&] { return f.attempts.calls.size() == 3; });

    if (removing) {
        for (const auto& result : f.complete(f.downloads->remove(ids))) CHECK_FALSE(result.has_value());
    } else {
        for (const auto& result : f.complete(f.downloads->pauseRunning(ids))) CHECK_FALSE(result.has_value());
    }

    for (const Uuid id : ids) {
        CHECK(f.downloads->runState(id) == RunState::Stopping);
        f.end(id, {});
    }
    f.until([&] { return !f.downloads->hasRuns(); });
}

TEST_CASE("A download whose remove was given up goes to History as deleted when it is removed") {
    Fixture f({.claim_wait = 1ms});
    f.attempts.stubborn = true;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });
    REQUIRE_FALSE(f.complete(f.downloads->remove({id})).at(0).has_value());
    CHECK(f.downloads->historyTask(id) == nullptr);

    f.end(id, {});
    f.until([&] { return !f.downloads->hasRuns(); });

    CHECK(f.downloads->task(id) == nullptr);
    REQUIRE(f.downloads->historyTask(id) != nullptr);
    CHECK(f.downloads->historyTask(id)->status == DownloadStatus::Deleted);
}

TEST_CASE("A running download that is removed in time is left out of History for the caller") {
    Fixture f;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });

    CHECK(f.remove(id).value().id == id);

    CHECK(f.downloads->historyTask(id) == nullptr);
}

TEST_CASE("A remove of several tasks gives their records in the order of the ids") {
    Fixture f({.total = 1});
    const Uuid running = f.add("http://host.test/1");
    const Uuid waiting = f.add("http://host.test/2");
    const Uuid idle = f.add("http://host.test/3");
    const Uuid unknown = Uuid::random();
    f.start(running);
    f.start(waiting);
    f.until([&] { return f.attempts.running(running) != nullptr; });

    const auto removed = f.complete(f.downloads->remove({waiting, unknown, idle, running, idle}));

    REQUIRE(removed.size() == 5);
    for (const auto& each : removed) REQUIRE(each.has_value());
    CHECK((*removed[0])->id == waiting);
    CHECK_FALSE(removed[1]->has_value());
    CHECK((*removed[2])->id == idle);
    CHECK((*removed[3])->id == running);
    CHECK_FALSE(removed[4]->has_value());
    CHECK(f.downloads->tasks().empty());
    CHECK_FALSE(f.downloads->hasRuns());
    CHECK(f.attempts.count(waiting) == 0);
}

// Order.

TEST_CASE("Moving a task within its folder changes its place in the queue and in the line") {
    const int command = GENERATE(0, 1, 2);
    Fixture f({.total = 1});
    const Uuid blocker = f.add("http://host.test/0", "b");
    const Uuid first = f.add("http://host.test/1");
    const Uuid second = f.add("http://host.test/2");
    const Uuid third = f.add("http://host.test/3");
    for (const Uuid id : {blocker, first, second, third}) f.start(id);

    if (command == 0) {
        REQUIRE(f.downloads->moveToTop(third).has_value());
    } else if (command == 1) {
        REQUIRE(f.downloads->moveToBottom(first).has_value());
    } else {
        REQUIRE(f.downloads->moveBefore(third, second).has_value());
    }

    const std::vector<std::vector<Uuid>> expected{
            {third, first, second}, {second, third, first}, {first, third, second}};
    CHECK(order(f, "a") == expected[static_cast<size_t>(command)]);
    CHECK(f.countEvents(Kind::Changed, command == 1 ? first : third) == 1);
    f.flush();
    std::vector<Uuid> saved;
    for (const DownloadTask& task : f.lastWrite()) {
        if (task.folder_id == "a") saved.push_back(task.id);
    }
    CHECK(saved == expected[static_cast<size_t>(command)]);

    f.pause(blocker);
    f.until([&] { return f.attempts.running(expected[static_cast<size_t>(command)][0]) != nullptr; });
}

TEST_CASE("A move that cannot be made is an error and changes nothing") {
    Fixture f;
    const Uuid first = f.add("http://host.test/1");
    const Uuid second = f.add("http://host.test/2");
    const Uuid other = f.add("http://host.test/3", "b");
    const Uuid unknown = Uuid::random();
    const std::vector<Uuid> before = order(f, "a");
    f.flush();
    const size_t writes = f.writeCount();

    for (const auto& moved : {f.downloads->moveToTop(unknown), f.downloads->moveToBottom(unknown),
                              f.downloads->moveBefore(second, unknown), f.downloads->moveBefore(second, second),
                              f.downloads->moveBefore(second, other), f.downloads->setPriority(unknown, 1)}) {
        REQUIRE_FALSE(moved.has_value());
        CHECK(moved.error().message == "Download not found");
    }

    CHECK(order(f, "a") == before);
    CHECK(f.task(first).priority == 0);
    f.flush();
    CHECK(f.writeCount() == writes);
}

TEST_CASE("The priority of a task is stored and changes no order") {
    Fixture f({.total = 1});
    const Uuid blocker = f.add("http://host.test/0");
    const Uuid first = f.add("http://host.test/1");
    const Uuid second = f.add("http://host.test/2");
    for (const Uuid id : {blocker, first, second}) f.start(id);

    REQUIRE(f.downloads->setPriority(second, 100).has_value());

    CHECK(f.task(second).priority == 100);
    CHECK(order(f, "a") == std::vector{blocker, first, second});
    f.flush();
    CHECK(f.saved(second)->priority == 100);
    f.pause(blocker);
    f.until([&] { return f.attempts.running(first) != nullptr; });
    CHECK(f.waits(second));
}

// Moves to another folder.

TEST_CASE("A move to the folder that the task is in leaves its run alone") {
    Fixture f;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });
    const DownloadTask before = f.task(id);

    REQUIRE(f.complete(f.downloads->moveToFolder(id, "a")).has_value());

    CHECK(f.task(id) == before);
    CHECK(f.downloads->runState(id) == RunState::Active);
}

TEST_CASE("A move of an unknown task, or to an unknown folder, is an error") {
    Fixture f;
    const Uuid id = f.add();
    f.start(id);

    const auto unknown = f.complete(f.downloads->moveToFolder(Uuid::random(), "b"));
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().message == "Task not found");
    const auto nowhere = f.complete(f.downloads->moveToFolder(id, "none"));
    REQUIRE_FALSE(nowhere.has_value());
    CHECK(nowhere.error().message == "Folder 'none' not found");
    CHECK(f.task(id).folder_id == "a");
    CHECK(f.downloads->runState(id) == RunState::Active);
}

TEST_CASE("A move that the run does not obey in time is Busy, and is made later") {
    Fixture f({.claim_wait = 50ms});
    f.attempts.stubborn = true;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });

    const auto moved = f.complete(f.downloads->moveToFolder(id, "b"));

    REQUIRE_FALSE(moved.has_value());
    CHECK(moved.error().message == Busy{id}.message());
    CHECK(f.task(id).folder_id == "a");
    f.end(id, {});
    f.until([&] { return !f.downloads->hasRuns(); });
    CHECK(f.task(id).folder_id == "b");
    CHECK(f.task(id).status == DownloadStatus::Pending);
}

TEST_CASE("A move replaces a pause, which then marks the moved task, and a remove replaces a move") {
    const int other = GENERATE(0, 1, 2);
    Fixture f;
    f.attempts.stubborn = true;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });

    if (other == 0) {
        const auto paused = f.spawn(f.downloads->pause(id));
        const auto moved = f.spawn(f.downloads->moveToFolder(id, "b"));
        f.poll();
        f.end(id, {});
        f.until([&] { return paused->has_value() && moved->has_value(); });
        CHECK((**paused).has_value());
        CHECK((**moved).has_value());
        CHECK(f.task(id).folder_id == "b");
        CHECK(f.task(id).status == DownloadStatus::Paused);
    } else if (other == 1) {
        const auto paused = f.spawn(f.downloads->pauseRunning({id}));
        const auto moved = f.spawn(f.downloads->moveToFolder(id, "b"));
        f.poll();
        f.end(id, {});
        f.until([&] { return paused->has_value() && moved->has_value(); });
        CHECK((**paused).at(0).value() == true);
        CHECK(f.task(id).status == DownloadStatus::Paused);
    } else {
        const auto moved = f.spawn(f.downloads->moveToFolder(id, "b"));
        const auto removed = f.spawn(f.downloads->remove({id}));
        f.poll();
        f.end(id, {});
        f.until([&] { return removed->has_value() && moved->has_value(); });
        REQUIRE_FALSE((**moved).has_value());
        CHECK((**moved).error().message == "Task not found");
        CHECK((**removed).at(0)->value().folder_id == "a");
    }
}

TEST_CASE("Two moves to different folders are made one after the other") {
    Fixture f({.configure = [](Config& config) { config.folders["c"] = {.name = "third", .save_path = "c"}; }});
    f.attempts.stubborn = true;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });

    const auto first = f.spawn(f.downloads->moveToFolder(id, "b"));
    const auto second = f.spawn(f.downloads->moveToFolder(id, "c"));
    f.poll();
    f.end(id, {});
    f.until([&] { return first->has_value() && second->has_value(); });

    CHECK((**first).has_value());
    CHECK((**second).has_value());
    CHECK(f.task(id).folder_id == "c");
}

TEST_CASE("A move keeps the part when the directory stays the same, and forgets it when it changes") {
    const bool same = GENERATE(true, false);
    Fixture f({.configure = [&](Config& config) {
        if (same) config.folders["b"].save_path = config.folders["a"].save_path;
    }});
    const Uuid id = addSettled(f, "file.bin");

    REQUIRE(f.complete(f.downloads->moveToFolder(id, "b")).has_value());

    CHECK(f.task(id).status == DownloadStatus::Paused);
    CHECK(hasPart(f.task(id)) == same);
    CHECK(forgotten(f.task(id)) == !same);
    f.flush();
    CHECK(f.saved(id) == f.task(id));
}

// Edits.

TEST_CASE("The headers and the save path of a task are changed") {
    Fixture f;
    const Uuid id = f.add();

    const auto edited = f.downloads->editHeaders(id, {.referrer = "https://a.example/"});
    REQUIRE(edited.has_value());
    REQUIRE(f.downloads->setSavePath(id, "moved").has_value());

    CHECK(edited->headers.at("Referer") == "https://a.example/");
    CHECK(f.task(id).headers.at("Referer") == "https://a.example/");
    CHECK(f.task(id).save_path == "moved");
    CHECK(f.countEvents(Kind::Changed, id) == 2);
    f.flush();
    CHECK(f.saved(id) == f.task(id));
}

TEST_CASE("Edits of a task that is not there say so") {
    Fixture f;
    const Uuid unknown = Uuid::random();

    const auto headers = f.downloads->editHeaders(unknown, {.referrer = "r"});
    const auto path = f.downloads->setSavePath(unknown, "p");
    const auto name = f.downloads->setUserFilename(unknown, "mine.bin");

    REQUIRE_FALSE(headers.has_value());
    REQUIRE_FALSE(path.has_value());
    REQUIRE_FALSE(name.has_value());
    CHECK(headers.error().kind == EditError::Kind::NotFound);
    CHECK(path.error().kind == EditError::Kind::NotFound);
    CHECK(name.error().kind == EditError::Kind::NotFound);
    CHECK(name.error().message == "Download not found");
}

TEST_CASE("Edits of a task with a run are refused at once") {
    const int phase = GENERATE(0, 1, 2);
    Fixture f({.attempts = 2, .total = 1});
    if (phase == 0) f.start(f.add("http://blocker.test/x"));
    const Uuid id = f.add();
    f.start(id);
    if (phase == 2) {
        f.finish(id, {.error = "boom"});
        f.until([&] { return f.downloads->runState(id) == RunState::RetryBackoff; });
    }
    const DownloadTask before = f.task(id);

    const auto headers = f.downloads->editHeaders(id, {.referrer = "r"});
    const auto path = f.downloads->setSavePath(id, "moved");
    const auto name = f.downloads->setUserFilename(id, "mine.bin");

    REQUIRE_FALSE(headers.has_value());
    REQUIRE_FALSE(path.has_value());
    REQUIRE_FALSE(name.has_value());
    CHECK(headers.error().kind == EditError::Kind::Busy);
    CHECK(headers.error().message == "download " + id.text() + " is downloading; pause the download first");
    CHECK(path.error().kind == EditError::Kind::Busy);
    CHECK(path.error().message == "download " + id.text() + " is busy; pause the download first");
    CHECK(name.error().kind == EditError::Kind::Busy);
    CHECK(f.task(id) == before);
}

TEST_CASE("A file name can be chosen only while the download has not started") {
    enum class Started { Never, Paused, Downloaded, Settled, Failed };
    const Started started =
            GENERATE(Started::Never, Started::Paused, Started::Downloaded, Started::Settled, Started::Failed);
    DownloadTask task = makeTask();
    if (started == Started::Paused) task.status = DownloadStatus::Paused;
    if (started == Started::Downloaded) task.downloaded = 10;
    if (started == Started::Settled) task.filename_settled = true;
    if (started == Started::Failed) task.status = DownloadStatus::Error;
    Fixture f({.tasks = {task}});

    const auto set = f.downloads->setUserFilename(task.id, "mine.bin");

    CHECK(set.has_value() == (started == Started::Never));
    if (set.has_value()) {
        CHECK(f.task(task.id).filename == "mine.bin");
        CHECK(f.task(task.id).user_filename == "mine.bin");
        f.flush();
        CHECK(f.saved(task.id)->user_filename == "mine.bin");
    } else {
        CHECK(set.error().kind == EditError::Kind::AlreadyStarted);
        CHECK(set.error().message == "the file name cannot be changed once the download has started");
        CHECK(f.task(task.id) == task);
    }
}

TEST_CASE("A file name that is not a bare and safe name is refused") {
    Fixture f;
    const Uuid id = f.add();

    for (const char* bad : {"", "a/b.bin", "..\\x", "trailing.", "NUL"}) {
        const auto set = f.downloads->setUserFilename(id, bad);
        REQUIRE_FALSE(set.has_value());
        CHECK(set.error().kind == EditError::Kind::InvalidName);
        CHECK(set.error().message == "invalid file name");
    }
    CHECK_FALSE(f.task(id).user_filename);
}

TEST_CASE("A changed save path forgets the part, and an equal one changes nothing") {
    Fixture f;
    const Uuid id = addSettled(f, "file.bin");
    const DownloadTask before = f.task(id);
    f.flush();
    const size_t writes = f.writeCount();
    const size_t events = f.events.size();

    REQUIRE(f.downloads->setSavePath(id, before.save_path + "/").has_value());
    CHECK(f.task(id) == before);
    f.flush();
    CHECK(f.writeCount() == writes);
    CHECK(f.events.size() == events);

    REQUIRE(f.downloads->setSavePath(id, before.save_path + "/elsewhere").has_value());
    CHECK(forgotten(f.task(id)));
}

TEST_CASE("The save path of a finished task cannot be changed") {
    const DownloadStatus status = GENERATE(DownloadStatus::Completed, DownloadStatus::Deleted);
    DownloadTask task = makeTask();
    task.status = status;
    Fixture f({.tasks = {task}});

    const auto set = f.downloads->setSavePath(task.id, "moved");

    REQUIRE_FALSE(set.has_value());
    CHECK(set.error().kind == EditError::Kind::InvalidStatus);
    CHECK(set.error().message == "cannot change path of an active or completed download");
    CHECK(f.task(task.id) == task);
}

// History.

TEST_CASE("History takes records, gives them back and is cleared, each time announced as Changed") {
    Fixture f;
    DownloadTask first = makeTask();
    first.status = DownloadStatus::Deleted;
    const DownloadTask second = makeTask();

    f.downloads->addToHistory(first);
    f.downloads->addToHistory(second);
    f.downloads->addToHistory(first);

    CHECK(f.downloads->history().size() == 2);
    CHECK(f.countEvents(Kind::Changed, first.id) == 1);
    CHECK(f.downloads->removeFromHistory(first.id) == first);
    CHECK_FALSE(f.downloads->removeFromHistory(first.id));
    CHECK(f.countEvents(Kind::Changed, first.id) == 2);
    f.downloads->clearHistory();
    CHECK(f.downloads->history().empty());
    CHECK(f.countEvents(Kind::Changed, Uuid{}) == 1);
}

// The configuration.

TEST_CASE("A raised limit starts waiting downloads at once, and a lowered one stops none") {
    const bool of_folder = GENERATE(false, true);
    Fixture f({.total = 3, .configure = [&](Config& config) {
                   if (of_folder) {
                       config.folders["a"].max_concurrent = 1;
                   } else {
                       config.download.max_concurrent = 1;
                   }
               }});
    const Uuid first = f.add("http://host.test/1");
    const Uuid second = f.add("http://host.test/2");
    f.start(first);
    f.start(second);
    f.until([&] { return f.attempts.running(first) != nullptr; });
    CHECK(f.waits(second));
    const auto limit = [of_folder](Config& config, uint32_t value) {
        if (of_folder) {
            config.folders["a"].max_concurrent = value;
        } else {
            config.download.max_concurrent = value;
        }
    };

    updateConfig(f, [limit](Config& config) { limit(config, 2); });
    f.until([&] { return f.attempts.running(second) != nullptr; });
    CHECK(f.downloads->limits().total == (of_folder ? 3 : 2));
    CHECK(f.task(second).started_at);

    updateConfig(f, [limit](Config& config) { limit(config, 1); });
    f.poll();
    CHECK(f.attempts.running(first));
    CHECK(f.attempts.running(second));
    CHECK(f.countEvents(Kind::Changed, Uuid{}) == 2);
}

TEST_CASE("A change of the configuration that is refused changes nothing") {
    Fixture f;
    const Config before = f.downloads->config();
    const Uuid id = addSettled(f, "file.bin");

    const auto updated = f.complete(f.downloads->updateConfig([](Config& config) -> std::expected<void, ConfigError> {
        config.folders["a"].auto_date_directory = true;
        return std::unexpected(ConfigError{.message = "no"});
    }));

    REQUIRE_FALSE(updated.has_value());
    CHECK(updated.error().message == "no");
    CHECK(f.downloads->config() == before);
    CHECK(hasPart(f.task(id)));
}

TEST_CASE("A reload is refused while a download has a run") {
    Fixture f;
    f.start(f.add());
    const Config before = f.downloads->config();
    editConfigFile(f, [](Config& config) { config.download.max_concurrent = 5; });

    const auto reloaded = f.complete(f.downloads->reloadConfig());

    REQUIRE_FALSE(reloaded);
    CHECK(reloaded.error().kind == ConfigError::Kind::Busy);
    CHECK(f.downloads->config() == before);
}

TEST_CASE("A reload takes up the limit of the file") {
    Fixture f;
    editConfigFile(f, [](Config& config) { config.download.max_concurrent = 5; });

    REQUIRE(f.complete(f.downloads->reloadConfig()));

    CHECK(f.downloads->config().download.max_concurrent == 5);
    CHECK(f.downloads->limits().total == 5);
}

TEST_CASE("A reload of a file that cannot be used changes nothing") {
    Fixture f;
    const Config before = f.downloads->config();
    REQUIRE(writeAtomic(f.directory.configFile(), "not toml [[["));

    const auto reloaded = f.complete(f.downloads->reloadConfig());

    REQUIRE_FALSE(reloaded);
    CHECK(reloaded.error().kind == ConfigError::Kind::Refused);
    CHECK(f.downloads->config() == before);
}

TEST_CASE("At the start the downloads of a folder that is not there go to the default folder") {
    const DownloadTask stray = makeTask("http://host.test/a.bin", "gone");
    const DownloadTask other = makeTask("http://host.test/b.bin", "b");

    Fixture f({.tasks = {stray, other}});

    CHECK(f.task(stray.id).folder_id == "a");
    CHECK(f.task(other.id).folder_id == "b");
    CHECK(f.messages == std::vector<std::string>{"moved 1 download(s) of folders that config.toml does not have to the "
                                                 "default folder"});
}

TEST_CASE("A reload moves the downloads of a folder that the file no longer has to the default folder") {
    Fixture f;
    const Uuid id = addSettled(f, "file.bin", "b");
    editConfigFile(f, [](Config& config) { config.folders.erase("b"); });

    REQUIRE(f.complete(f.downloads->reloadConfig()));
    f.flush();

    CHECK(f.task(id).folder_id == "a");
    CHECK(hasPart(f.task(id)));  // it is still saved where it was
    CHECK(f.saved(id)->folder_id == "a");
    CHECK(f.messages == std::vector<std::string>{"moved 1 download(s) of folders that config.toml does not have to the "
                                                 "default folder"});
}

TEST_CASE("The reload after a start without a readable config.toml forgets no part") {
    // What stands in for the file knows nothing of the folder, so it puts the part elsewhere than the file does.
    DownloadTask task = makeTask("http://host.test/file.bin", "c");
    task.save_path = "videos";
    settle(task);
    Fixture f({.tasks = {task}, .folders_known = false});
    editConfigFile(f, [](Config& config) {
        config.folders["c"] = {.name = "videos", .save_path = "videos", .auto_date_directory = true};
    });

    REQUIRE(f.complete(f.downloads->reloadConfig()));

    CHECK(f.task(task.id).folder_id == "c");
    CHECK(hasPart(f.task(task.id)));
}

TEST_CASE("A new default directory forgets the part of a task whose directory changes with it, and no other") {
    Fixture f;
    // With the default directory as its path, a task of another folder is in the directory of that folder, and keeps
    // the old default directory as its own once that is not the default any more.
    const std::string directory = f.downloads->config().download.default_directory;
    const Uuid moved = addSettled(f, "1.bin", "b", [&](DownloadTask& task) { task.save_path = directory; });
    const Uuid kept = addSettled(f, "2.bin", "b");
    const Uuid own = addSettled(f, "3.bin", "b", [](DownloadTask& task) { task.save_path = "of its own"; });

    updateConfig(f, [](Config& config) { config.download.default_directory = "new"; });

    CHECK(forgotten(f.task(moved)));
    CHECK(hasPart(f.task(kept)));
    CHECK(hasPart(f.task(own)));
    f.flush();
    CHECK(forgotten(*f.saved(moved)));
}

TEST_CASE("A changed directory forgets the part of a task that waits, or that waits for a retry, at once") {
    const bool backoff = GENERATE(false, true);
    Fixture f({.attempts = 2, .total = 1});
    if (!backoff) f.start(f.add("http://blocker.test/x", "b"));
    const Uuid id = addSettled(f, "file.bin");
    f.start(id);
    if (backoff) {
        f.finish(id, {.error = "boom"});
        f.until([&] { return f.downloads->runState(id) == RunState::RetryBackoff; });
    }

    updateConfig(f, [](Config& config) { config.folders["a"].auto_date_directory = true; });

    CHECK(forgotten(f.task(id)));
}

TEST_CASE("A directory that changes during an attempt forgets the part when the attempt ends without completing") {
    enum class End { Error, LastError, Stop, Complete };
    const End end = GENERATE(End::Error, End::LastError, End::Stop, End::Complete);
    CAPTURE(static_cast<int>(end));
    Fixture f({.attempts = end == End::LastError ? 1U : 2U});
    // Not settled when the change comes: the attempt takes its name afterwards, in the directory that it began with.
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });

    updateConfig(f, [](Config& config) { config.folders["a"].auto_date_directory = true; });
    settle(f.attempts.running(id)->access->task(id));
    CHECK(hasPart(f.task(id)));

    switch (end) {
        case End::Error:
            f.finish(id, {.error = "boom"});
            f.until([&] { return f.downloads->runState(id) == RunState::RetryBackoff; });
            break;
        case End::LastError:
            f.finish(id, {.error = "boom"});
            f.until([&] { return !f.downloads->hasRuns(); });
            break;
        case End::Stop: f.pause(id); break;
        case End::Complete: f.succeed(id); break;
    }

    if (end == End::Complete) {
        CHECK(f.downloads->historyTask(id)->filename_settled);
    } else {
        CHECK(forgotten(f.task(id)));
    }
}

TEST_CASE("A directory that changes during one attempt does not forget the part of the next one") {
    Fixture f({.attempts = 3, .second = 1ms});
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });
    updateConfig(f, [](Config& config) { config.folders["a"].auto_date_directory = true; });
    f.finish(id, {.error = "boom"});
    f.until([&] { return f.attempts.count(id) == 2; });
    settle(f.attempts.running(id)->access->task(id));

    f.finish(id, {.error = "boom"});
    f.until([&] { return f.attempts.count(id) == 3; });

    CHECK(hasPart(f.task(id)));
}

// Auto start.

TEST_CASE("The periodic work starts the pending tasks of the folders that start by themselves") {
    const bool auto_start = GENERATE(false, true);
    std::vector<DownloadTask> tasks{makeTask("http://host.test/1", "a"), makeTask("http://host.test/2", "b"),
                                    makeTask("http://host.test/3", "a", DownloadStatus::Paused),
                                    makeTask("http://host.test/4", "a", DownloadStatus::Error),
                                    makeTask("http://host.test/5", "a")};
    for (DownloadTask& task : tasks) task.retry_count = 2;
    Fixture f({.total = 1, .auto_start = auto_start, .tasks = tasks, .configure = [](Config& config) {
                   config.folders["a"].auto_start_downloads = true;
               }});

    f.downloads->tick();
    f.poll();

    CHECK(f.task(tasks[0].id).status == (auto_start ? DownloadStatus::Downloading : DownloadStatus::Pending));
    CHECK(f.task(tasks[0].id).retry_count == 2);
    CHECK(f.task(tasks[1].id).status == DownloadStatus::Pending);
    CHECK(f.task(tasks[2].id).status == DownloadStatus::Paused);
    CHECK(f.task(tasks[3].id).status == DownloadStatus::Error);
    CHECK(f.downloads->hasRuns() == auto_start);
    if (auto_start) {
        // In the order of the line.
        f.until([&] { return f.attempts.running(tasks[0].id) != nullptr; });
        CHECK(f.waits(tasks[4].id));
    }
}

TEST_CASE("The first periodic work also starts the recovered tasks of such folders, and the later ones do not") {
    const DownloadTask recovered = makeTask("http://host.test/1", "a", DownloadStatus::Downloading);
    const DownloadTask elsewhere = makeTask("http://host.test/2", "b", DownloadStatus::Downloading);
    Fixture f({.auto_start = true, .tasks = {recovered, elsewhere}, .configure = [](Config& config) {
                   config.folders["a"].auto_start_downloads = true;
               }});

    f.downloads->tick();
    f.poll();
    CHECK(f.task(recovered.id).status == DownloadStatus::Downloading);
    CHECK(f.task(elsewhere.id).status == DownloadStatus::Paused);

    f.pause(recovered.id);
    f.downloads->tick();
    f.poll();
    CHECK(f.task(recovered.id).status == DownloadStatus::Paused);
}

TEST_CASE("After a task has completed, failed or been removed, pending ones are started") {
    const int end = GENERATE(0, 1, 2, 3);
    CAPTURE(end);
    Fixture f({.auto_start = true});
    // Added before the folder starts by itself, so that only the sweep can start them.
    const Uuid first = f.add("http://a.test/1");
    const Uuid pending = f.add("http://b.test/2");
    if (end != 3) f.start(first);
    updateConfig(f, [](Config& config) { config.folders["a"].auto_start_downloads = true; });
    f.poll();
    CHECK(f.task(pending).status == DownloadStatus::Pending);

    if (end == 0) {
        f.succeed(first);
    } else if (end == 1) {
        f.finish(first, {.error = "boom"});
    } else {
        CHECK(f.remove(first));
    }

    f.until([&] { return f.attempts.running(pending) != nullptr; });
}

}  // namespace
}  // namespace dwso
