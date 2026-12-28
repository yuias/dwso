#include "engine/downloads.h"

#include <algorithm>
#include <asio/post.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "base/paths.h"
#include "base/uuid.h"
#include "engine/fake_attempts.h"
#include "model/config.h"
#include "model/task.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

using testing::Fixture;
using testing::makeTask;
using testing::readFile;
using namespace std::chrono_literals;
using Kind = DownloadEvent::Kind;

bool logged(const DownloadTask& task, const std::string& message) {
    return std::ranges::contains(task.logs, message, &LogEntry::message);
}

constexpr auto kError = DownloadStatus::Error;

// A run of a task in one of the phases that a command can stop.
enum class Phase { Waiting, Attempt, Backoff };

struct Running {
    std::unique_ptr<Fixture> fixture;
    Uuid id;
};

Running runIn(Phase phase) {
    auto f = std::make_unique<Fixture>(testing::FixtureOptions{.attempts = 3, .total = 1});
    if (phase == Phase::Waiting) f->start(f->add("http://blocker.test/x"));
    const Uuid id = f->add();
    f->start(id);
    if (phase == Phase::Backoff) f->finish(id, {.error = "boom"});
    f->until([&] {
        switch (phase) {
            case Phase::Waiting: return f->waits(id);
            case Phase::Attempt: return f->attempts.running(id) != nullptr;
            case Phase::Backoff: return f->downloads->runState(id) == RunState::RetryBackoff;
        }
        return false;
    });
    f->flush();
    return {std::move(f), id};
}

// The rule table of the state of a task, one case for each line.

TEST_CASE("A URL that is added becomes a Pending task named from the URL, is announced as Added and is saved") {
    Fixture f;

    const Uuid id = f.add("http://host.test/dir/archive.zip?key=1");

    const DownloadTask task = f.task(id);
    CHECK(task.status == DownloadStatus::Pending);
    CHECK(task.filename == "archive.zip");
    CHECK(task.folder_id == "a");
    CHECK(task.url == "http://host.test/dir/archive.zip?key=1");
    CHECK(f.downloads->runState(id) == RunState::Idle);
    CHECK(f.countEvents(Kind::Added, id) == 1);
    f.flush();
    CHECK(f.saved(id) == task);
}

TEST_CASE("A started Pending, Paused or Error task is Downloading afresh, is announced as Started and is saved") {
    const DownloadStatus before = GENERATE(DownloadStatus::Pending, DownloadStatus::Paused, DownloadStatus::Error);
    DownloadTask task = makeTask();
    task.status = before;
    task.retry_count = 7;
    task.error_message = "old";
    task.started_at = Timestamp{1h};
    Fixture f({.tasks = {task}});

    CHECK(f.start(task.id) == StartOutcome::Started);

    const DownloadTask started = f.task(task.id);
    CHECK(started.status == DownloadStatus::Downloading);
    CHECK(started.retry_count == 0);
    CHECK_FALSE(started.error_message);
    CHECK(started.started_at != task.started_at);
    CHECK(logged(started, "Starting download: http://host.test/file.bin"));
    CHECK_FALSE(logged(started, "Waiting for a free download slot"));
    CHECK(f.countEvents(Kind::Started, task.id) == 1);
    CHECK(f.lastEvent(Kind::Started, task.id).record->status == DownloadStatus::Downloading);
    f.flush();
    CHECK(f.saved(task.id) == started);
}

TEST_CASE(
        "A start without a free slot leaves the task Downloading with no start time, and its log says that it waits") {
    DownloadTask second = makeTask();
    second.started_at = Timestamp{1h};
    Fixture f({.total = 1, .tasks = {second}});
    f.start(f.add("http://blocker.test/x"));

    CHECK(f.start(second.id) == StartOutcome::Started);

    const DownloadTask waiting = f.task(second.id);
    CHECK(waiting.status == DownloadStatus::Downloading);
    CHECK_FALSE(waiting.started_at);
    CHECK(logged(waiting, "Waiting for a free download slot"));
    CHECK(f.downloads->runState(second.id) == RunState::Active);
    f.flush();
    CHECK(f.saved(second.id) == waiting);
    CHECK(f.attempts.count(second.id) == 0);
}

TEST_CASE("The slot that the line gives makes a waiting run an attempt with a start time, which is saved") {
    Fixture f({.total = 1});
    const Uuid first = f.add("http://blocker.test/x");
    const Uuid second = f.add();
    f.start(first);
    f.start(second);
    f.flush();
    REQUIRE_FALSE(f.saved(second)->started_at);

    f.pause(first);
    f.until([&] { return f.attempts.running(second) != nullptr; });

    CHECK(f.task(second).started_at);
    CHECK(f.task(second).status == DownloadStatus::Downloading);
    f.downloads->tick();
    f.flush();
    CHECK(f.saved(second)->started_at == f.task(second).started_at);
}

TEST_CASE(
        "An error with attempts left leaves the task Paused between the attempts, saved with the next periodic save") {
    Fixture f({.attempts = 3});
    const Uuid id = f.add();
    f.start(id);
    f.flush();
    const size_t writes = f.writeCount();

    f.finish(id, {.error = "boom"});
    f.until([&] { return f.downloads->runState(id) == RunState::RetryBackoff; });

    const DownloadTask task = f.task(id);
    CHECK(task.status == DownloadStatus::Paused);
    CHECK(task.retry_count == 1);
    CHECK(task.error_message == "boom");
    CHECK(logged(task, "Download failed (attempt 1): boom"));
    CHECK(logged(task, "Retrying in 5 seconds..."));
    CHECK(f.lastEvent(Kind::Changed, id).state == RunState::RetryBackoff);
    CHECK(f.countEvents(Kind::Failed, id) == 0);
    f.flush();
    CHECK(f.writeCount() == writes);
    f.downloads->tick();
    f.flush();
    CHECK(f.saved(id) == task);
}

TEST_CASE("After the delay the task is Downloading again without its error, saved with the next periodic save") {
    Fixture f({.attempts = 3, .second = 1ms});
    const Uuid id = f.add();
    f.start(id);
    f.flush();
    const size_t writes = f.writeCount();

    f.finish(id, {.error = "boom"});
    f.until([&] { return f.attempts.count(id) == 2; });

    const DownloadTask task = f.task(id);
    CHECK(task.status == DownloadStatus::Downloading);
    CHECK_FALSE(task.error_message);
    CHECK(task.retry_count == 1);
    CHECK(f.downloads->runState(id) == RunState::Active);
    f.flush();
    CHECK(f.writeCount() == writes);
    f.downloads->tick();
    f.flush();
    CHECK(f.saved(id) == task);
}

TEST_CASE(
        "An error with no attempt left makes the task Error without a run, is announced as Failed and saved at once") {
    Fixture f({.attempts = 2, .total = 1, .second = 1ms});
    const Uuid id = f.add();
    const Uuid next = f.add("http://other.test/x");
    f.start(id);
    f.start(next);
    bool slot_free = false;
    f.on_event = [&](const DownloadEvent& event) {
        if (event.kind == Kind::Failed) slot_free = f.task(next).started_at.has_value();
    };

    f.finish(id, {.error = "first"});
    f.finish(id, {.error = "second"});
    f.until([&] { return f.countEvents(Kind::Failed, id) == 1; });

    const DownloadTask task = f.task(id);
    CHECK(task.status == kError);
    CHECK(task.retry_count == 2);
    CHECK(task.error_message == "second");
    CHECK(logged(task, "Download failed (attempt 2): second"));
    CHECK(logged(task, "Max retries (1) exceeded"));
    const testing::Seen& failed = f.lastEvent(Kind::Failed, id);
    CHECK(failed.event.error == "second");
    CHECK(failed.state == RunState::Idle);
    CHECK(failed.record == task);
    CHECK(slot_free);
    f.flush();
    CHECK(f.saved(id) == task);
}

TEST_CASE("A complete file is written to the completion log, then out of the queue file, and then moved to History") {
    DownloadTask before = makeTask();
    before.downloaded = 42;
    Fixture f({.tasks = {before}});
    const Uuid id = before.id;
    f.start(id);
    std::string log_at_write;
    f.on_gated = [&] {
        for (const auto& file : std::filesystem::directory_iterator(f.directory.logsDir())) {
            log_at_write += readFile(file.path());
        }
    };
    f.closeGate(id);

    f.finish(id, {.complete = true});
    f.until([&] {
        const std::scoped_lock lock(f.writes_mutex);
        return !f.gated;
    });

    // The queue is being written, and nothing has been moved yet.
    const DownloadTask finishing = f.task(id);
    CHECK(finishing.status == DownloadStatus::Completed);
    CHECK(finishing.completed_at);
    CHECK(finishing.size == 42);
    CHECK(logged(finishing, "Download completed successfully: file.bin"));
    CHECK(f.downloads->historyTask(id) == nullptr);
    CHECK(f.countEvents(Kind::Completed, id) == 0);
    CHECK(f.downloads->runState(id) == RunState::Active);
    CHECK(log_at_write.contains(id.text()));
    CHECK_FALSE(f.saved(id));

    f.openGate();
    f.until([&] { return f.countEvents(Kind::Completed, id) == 1; });

    const testing::Seen& completed = f.lastEvent(Kind::Completed, id);
    CHECK_FALSE(completed.record);
    CHECK(completed.finished == finishing);
    CHECK(completed.state == RunState::Idle);
    CHECK_FALSE(f.downloads->hasRuns());
    CHECK(f.downloads->history().size() == 1);
}

TEST_CASE("A pause ends a run that waits, transfers or waits for a retry with a Paused task, announced and saved") {
    const Phase phase = GENERATE(Phase::Waiting, Phase::Attempt, Phase::Backoff);
    auto [f, id] = runIn(phase);
    const uint32_t failures = f->task(id).retry_count;

    f->pause(id);

    CHECK(f->task(id).status == DownloadStatus::Paused);
    CHECK(f->task(id).retry_count == failures);
    CHECK(f->downloads->runState(id) == RunState::Idle);
    CHECK(f->attempts.running(id) == nullptr);
    CHECK(f->countEvents(Kind::Paused, id) == 1);
    const testing::Seen& paused = f->lastEvent(Kind::Paused, id);
    CHECK(paused.state == RunState::Idle);
    CHECK(paused.record->status == DownloadStatus::Paused);
    f->flush();
    CHECK(f->saved(id) == f->task(id));
}

TEST_CASE("A pause of one task without a run makes it Paused, whatever its status was") {
    const DownloadStatus before = GENERATE(DownloadStatus::Pending, kError, DownloadStatus::Completed);
    DownloadTask task = makeTask();
    task.status = before;
    Fixture f({.tasks = {task}});

    f.pause(task.id);

    CHECK(f.task(task.id).status == DownloadStatus::Paused);
    CHECK(f.countEvents(Kind::Paused, task.id) == 1);
    f.flush();
    CHECK(f.saved(task.id)->status == DownloadStatus::Paused);
}

TEST_CASE("A move to another folder ends a run with a Pending task there, which is saved") {
    const Phase phase = GENERATE(Phase::Waiting, Phase::Attempt, Phase::Backoff);
    auto [f, id] = runIn(phase);

    REQUIRE(f->complete(f->downloads->moveToFolder(id, "b")));

    const DownloadTask task = f->task(id);
    CHECK(task.status == DownloadStatus::Pending);
    CHECK(task.folder_id == "b");
    CHECK(logged(task, "Re-queued as pending after moving to folder 'other'"));
    CHECK(f->downloads->runState(id) == RunState::Idle);
    CHECK(f->attempts.running(id) == nullptr);
    CHECK(f->lastEvent(Kind::Changed, id).record->folder_id == "b");
    CHECK(f->countEvents(Kind::Paused, id) == 0);
    f->flush();
    CHECK(f->saved(id) == task);
}

TEST_CASE("A remove takes a task in any phase out of the queue, gives its record and leaves its file") {
    const std::optional<Phase> phase = GENERATE(std::optional<Phase>{}, std::optional(Phase::Waiting),
                                                std::optional(Phase::Attempt), std::optional(Phase::Backoff));
    std::unique_ptr<Fixture> f;
    Uuid id;
    if (phase) {
        Running running = runIn(*phase);
        f = std::move(running.fixture);
        id = running.id;
    } else {
        f = std::make_unique<Fixture>();
        id = f->add();
    }
    const std::filesystem::path file = f->temp.file(u8"file.bin");
    std::ofstream(file) << "part";
    const DownloadTask before = f->task(id);

    const std::optional<DownloadTask> removed = f->remove(id);

    CHECK(removed == before);
    CHECK(f->downloads->task(id) == nullptr);
    CHECK(f->downloads->historyTask(id) == nullptr);
    CHECK(f->downloads->runState(id) == RunState::Idle);
    CHECK(f->attempts.running(id) == nullptr);
    CHECK(f->countEvents(Kind::Removed, id) == 1);
    CHECK(std::filesystem::exists(file));
    f->flush();
    CHECK_FALSE(f->saved(id));
}

TEST_CASE("A shutdown ends every run and leaves the statuses, which a last save writes") {
    Fixture f({.attempts = 3, .total = 2});
    const Uuid backoff = f.add("http://a.test/1");
    const Uuid attempt = f.add("http://b.test/2");
    const Uuid waiting = f.add("http://c.test/3");
    for (const Uuid id : {backoff, attempt, waiting}) f.start(id);
    f.finish(backoff, {.error = "boom"});
    f.until([&] {
        return f.downloads->runState(backoff) == RunState::RetryBackoff && f.attempts.running(attempt) != nullptr;
    });
    f.flush();
    const size_t events = f.events.size();
    const size_t writes = f.writeCount();

    f.complete(f.downloads->shutdown(10s));

    CHECK_FALSE(f.downloads->hasRuns());
    CHECK(f.task(backoff).status == DownloadStatus::Paused);
    CHECK(f.task(attempt).status == DownloadStatus::Downloading);
    CHECK(f.task(waiting).status == DownloadStatus::Downloading);
    CHECK(f.events.size() == events);
    f.flush();
    CHECK(f.writeCount() == writes);
    CHECK(f.attempts.count(waiting) == 0);
    CHECK(f.complete(f.downloads->save()));
    CHECK(f.saved(backoff)->status == DownloadStatus::Paused);
    CHECK(f.saved(attempt)->status == DownloadStatus::Downloading);
    CHECK(f.saved(waiting)->status == DownloadStatus::Downloading);
    const auto refused = f.complete(f.downloads->start(backoff));
    CHECK_FALSE(refused);
}

TEST_CASE("What an attempt stored before a shutdown is written by the next periodic save") {
    Fixture f;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });
    f.flush();
    f.attempts.running(id)->access->task(id).etag = "\"tag\"";

    f.complete(f.downloads->shutdown(10s));
    f.downloads->tick();
    f.flush();

    CHECK(f.saved(id)->etag == "\"tag\"");
}

TEST_CASE("A task that was downloading in the file is Paused and listed as recovered, and nothing is written") {
    DownloadTask interrupted = makeTask();
    interrupted.status = DownloadStatus::Downloading;
    const DownloadTask pending = makeTask();
    Fixture f({.tasks = {interrupted, pending}});

    CHECK(f.task(interrupted.id).status == DownloadStatus::Paused);
    CHECK(f.task(pending.id).status == DownloadStatus::Pending);
    CHECK(std::ranges::equal(f.downloads->recovered(), std::vector{interrupted.id}));
    CHECK_FALSE(f.downloads->hasRuns());
    f.downloads->tick();
    f.flush();
    CHECK(f.writeCount() == 0);
}

// Starts.

TEST_CASE("Starting a task that has a run does nothing") {
    const Phase phase = GENERATE(Phase::Waiting, Phase::Attempt, Phase::Backoff);
    auto [f, id] = runIn(phase);
    const DownloadTask before = f->task(id);
    const size_t events = f->events.size();

    CHECK(f->start(id) == StartOutcome::AlreadyRunning);

    CHECK(f->task(id) == before);
    CHECK(f->events.size() == events);
}

TEST_CASE("Two starts of one task at once make one run") {
    Fixture f;
    const Uuid id = f.add();

    const auto first = f.spawn(f.downloads->start(id));
    const auto second = f.spawn(f.downloads->start(id));
    f.until([&] { return *first && *second && f.attempts.running(id) != nullptr; });

    CHECK(**first == StartOutcome::Started);
    CHECK(**second == StartOutcome::AlreadyRunning);
    CHECK(f.countEvents(Kind::Started, id) == 1);
    CHECK(f.attempts.count(id) == 1);
}

TEST_CASE("A task that is not there cannot be started, and can be paused and removed without an error") {
    Fixture f;
    const Uuid unknown = Uuid::random();

    const auto started = f.complete(f.downloads->start(unknown));
    REQUIRE_FALSE(started);
    CHECK(started.error().message == "Task not found");
    f.pause(unknown);
    CHECK_FALSE(f.remove(unknown));
    CHECK_FALSE(f.downloads->hasRuns());
    CHECK(f.events.empty());
}

TEST_CASE("A start during a stop is Busy") {
    Fixture f;
    f.attempts.stubborn = true;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });

    const auto paused = f.spawn(f.downloads->pause(id));
    f.until([&] { return f.downloads->runState(id) == RunState::Stopping; });

    CHECK(f.start(id) == StartOutcome::Busy);
    f.end(id, {});
    f.until([&] { return paused->has_value(); });
    CHECK(f.task(id).status == DownloadStatus::Paused);
}

// Stops.

TEST_CASE("A stop that a run does not obey in time is answered with Busy and takes effect later") {
    const bool removing = GENERATE(false, true);
    Fixture f({.claim_wait = 50ms});
    f.attempts.stubborn = true;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });
    f.flush();

    if (removing) {
        const auto removed = f.complete(f.downloads->remove({id}));
        REQUIRE_FALSE(removed.at(0));
        CHECK(removed.at(0).error().id == id);
        CHECK(removed.at(0).error().message() ==
              "download " + id.text() + " is busy (being started or modified); retry in a moment");
    } else {
        const auto paused = f.complete(f.downloads->pause(id));
        REQUIRE_FALSE(paused);
        CHECK(paused.error().id == id);
    }

    CHECK(f.task(id).status == DownloadStatus::Downloading);
    CHECK(f.downloads->runState(id) == RunState::Stopping);
    f.end(id, {.error = "late"});
    f.until([&] { return !f.downloads->hasRuns(); });
    f.flush();
    if (removing) {
        CHECK(f.downloads->task(id) == nullptr);
        CHECK_FALSE(f.saved(id));
    } else {
        CHECK(f.task(id).status == DownloadStatus::Paused);
        CHECK(f.task(id).retry_count == 0);
        CHECK(f.saved(id)->status == DownloadStatus::Paused);
    }
}

TEST_CASE("A complete result wins over a stop that arrives with it") {
    const int command = GENERATE(0, 1, 2);
    Fixture f;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });

    if (command == 0) {
        CHECK(f.endWith(id, {.complete = true}, f.downloads->pause(id)).has_value());
    } else if (command == 1) {
        const auto removed = f.endWith(id, {.complete = true}, f.downloads->remove({id}));
        REQUIRE(removed.at(0).has_value());
        CHECK_FALSE(removed.at(0)->has_value());
    } else {
        const auto moved = f.endWith(id, {.complete = true}, f.downloads->moveToFolder(id, "b"));
        REQUIRE_FALSE(moved.has_value());
        CHECK(moved.error().message == "Task not found");
    }

    f.until([&] { return !f.downloads->hasRuns(); });
    CHECK(f.downloads->task(id) == nullptr);
    REQUIRE(f.downloads->historyTask(id));
    CHECK(f.downloads->historyTask(id)->status == DownloadStatus::Completed);
    CHECK(f.countEvents(Kind::Completed, id) == 1);
    CHECK(f.countEvents(Kind::Paused, id) + f.countEvents(Kind::Removed, id) == 0);
}

TEST_CASE("A stop wins over an error that arrives with it") {
    Fixture f({.attempts = 3});
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });

    CHECK(f.endWith(id, {.error = "boom"}, f.downloads->pause(id)).has_value());

    CHECK(f.task(id).status == DownloadStatus::Paused);
    CHECK(f.task(id).retry_count == 0);
    CHECK_FALSE(f.task(id).error_message);
    CHECK_FALSE(f.downloads->hasRuns());
}

TEST_CASE("A pause that comes before the run has begun ends it without an attempt") {
    Fixture f;
    const Uuid id = f.add();

    const auto started = f.spawn(f.downloads->start(id));
    const auto paused = f.spawn(f.downloads->pause(id));
    f.until([&] { return started->has_value() && paused->has_value(); });

    CHECK(**started == StartOutcome::Started);
    CHECK(f.task(id).status == DownloadStatus::Paused);
    CHECK(f.attempts.calls.empty());
    CHECK_FALSE(f.downloads->hasRuns());
}

TEST_CASE("A remove replaces a pause that was asked for in the same step, in either order") {
    const bool pause_first = GENERATE(false, true);
    Fixture f;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });

    std::shared_ptr<std::optional<std::expected<void, Busy>>> paused;
    if (pause_first) paused = f.spawn(f.downloads->pause(id));
    const auto removed = f.spawn(f.downloads->remove({id}));
    if (!pause_first) paused = f.spawn(f.downloads->pause(id));
    f.until([&] { return removed->has_value() && paused->has_value(); });

    CHECK((**paused).has_value());
    REQUIRE((**removed).at(0));
    CHECK((**removed).at(0)->has_value());
    CHECK(f.downloads->task(id) == nullptr);
    CHECK(f.countEvents(Kind::Removed, id) == 1);
    CHECK(f.countEvents(Kind::Paused, id) == 0);
}

TEST_CASE("Commands for a task that is being recorded wait, and then do not find it") {
    Fixture f;
    const Uuid id = f.add();
    f.start(id);
    f.closeGate(id);
    f.finish(id, {.complete = true});
    f.until([&] {
        const std::scoped_lock lock(f.writes_mutex);
        return !f.gated;
    });

    const auto paused = f.spawn(f.downloads->pause(id));
    const auto removed = f.spawn(f.downloads->remove({id}));
    const auto started = f.spawn(f.downloads->start(id));
    const auto moved = f.spawn(f.downloads->moveToFolder(id, "b"));
    f.poll();
    CHECK_FALSE(paused->has_value());
    CHECK_FALSE(removed->has_value());
    CHECK_FALSE(started->has_value());
    CHECK_FALSE(moved->has_value());
    f.openGate();
    f.until([&] { return *paused && *removed && *started && *moved; });

    CHECK((**paused).has_value());
    REQUIRE((**removed).at(0));
    CHECK_FALSE((**removed).at(0)->has_value());
    REQUIRE_FALSE((**started).has_value());
    CHECK((**started).error().message == "Task not found");
    REQUIRE_FALSE((**moved).has_value());
    CHECK((**moved).error().message == "Task not found");
    REQUIRE(f.downloads->historyTask(id));
    CHECK(f.downloads->historyTask(id)->status == DownloadStatus::Completed);
    CHECK(f.downloads->historyTask(id)->folder_id == "a");
}

TEST_CASE("Commands for a task whose recording takes too long are Busy, and the download completes all the same") {
    Fixture f({.claim_wait = 50ms});
    const Uuid id = f.add();
    f.start(id);
    f.closeGate(id);
    f.finish(id, {.complete = true});
    f.until([&] {
        const std::scoped_lock lock(f.writes_mutex);
        return !f.gated;
    });

    CHECK_FALSE(f.complete(f.downloads->pause(id)));
    CHECK(f.start(id) == StartOutcome::Busy);
    CHECK_FALSE(f.complete(f.downloads->remove({id})).at(0));
    CHECK(f.downloads->runState(id) == RunState::Active);

    f.openGate();
    f.until([&] { return !f.downloads->hasRuns(); });
    CHECK(f.downloads->historyTask(id));
    CHECK(f.downloads->task(id) == nullptr);
}

// The line.

TEST_CASE("One line serves all folders in the order in which the tasks were made") {
    std::vector<DownloadTask> tasks;
    for (const char* folder : {"a", "a", "b", "a", "b", "b"}) tasks.push_back(makeTask("http://h.test/f", folder));
    Fixture f({.tasks = tasks, .configure = [](Config& config) {
                   config.folders["a"].max_concurrent = 1;
                   config.folders["b"].max_concurrent = 2;
               }});
    for (const DownloadTask& task : tasks) f.start(task.id);
    const auto running = [&] {
        std::vector<bool> flags;
        for (const DownloadTask& task : tasks) flags.push_back(f.attempts.running(task.id) != nullptr);
        return flags;
    };

    f.until([&] { return running() == std::vector<bool>{true, false, true, false, true, false}; });
    for (const DownloadTask& task : tasks) CHECK(f.task(task.id).status == DownloadStatus::Downloading);

    f.pause(tasks[0].id);
    f.until([&] { return running() == std::vector<bool>{false, true, true, false, true, false}; });
}

TEST_CASE("A listener of Completed that starts the next task finds the slot free") {
    Fixture f({.total = 1});
    const Uuid first = f.add("http://a.test/1");
    const Uuid next = f.add("http://b.test/2");
    f.start(first);
    std::shared_ptr<std::optional<std::expected<StartOutcome, Error>>> started;
    f.on_event = [&](const DownloadEvent& event) {
        if (event.kind == Kind::Completed) started = f.spawn(f.downloads->start(next));
    };

    f.succeed(first);
    f.until([&] { return started && started->has_value() && f.attempts.running(next) != nullptr; });

    CHECK(**started == StartOutcome::Started);
    CHECK_FALSE(logged(f.task(next), "Waiting for a free download slot"));
}

// Retries and hosts.

TEST_CASE("Each retry waits twice as long as the one before, until no attempt is left") {
    Fixture f({.attempts = 4, .second = 1ms});
    const Uuid id = f.add();
    f.start(id);

    for (size_t attempt = 1; attempt <= 4; ++attempt) {
        f.until([&] { return f.attempts.count(id) == attempt && f.attempts.running(id) != nullptr; });
        f.end(id, {.error = "boom"});
    }
    f.until([&] { return !f.downloads->hasRuns(); });

    const DownloadTask task = f.task(id);
    CHECK(task.status == kError);
    CHECK(task.retry_count == 4);
    CHECK(f.attempts.count(id) == 4);
    std::vector<std::string> waits;
    for (const LogEntry& entry : task.logs) {
        if (entry.message.starts_with("Retrying")) waits.push_back(entry.message);
    }
    CHECK(waits == std::vector<std::string>{"Retrying in 5 seconds...", "Retrying in 10 seconds...",
                                            "Retrying in 20 seconds..."});
    CHECK(logged(task, "Max retries (3) exceeded"));
}

TEST_CASE("Without retries one failure ends the download") {
    Fixture f({.attempts = 1});
    const Uuid id = f.add();
    f.start(id);

    f.finish(id, {.error = "boom"});
    f.until([&] { return !f.downloads->hasRuns(); });

    CHECK(f.task(id).status == kError);
    CHECK(f.attempts.count(id) == 1);
    CHECK(logged(f.task(id), "Max retries (0) exceeded"));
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

TEST_CASE("A paused host refuses starts, lets one through after a minute, and gets the trial back from a stop") {
    Fixture f;
    pauseHost(f);
    const Uuid first = f.add("http://failing.test/a");
    const Uuid second = f.add("http://failing.test:8080/b");
    const DownloadTask before = f.task(first);

    const auto refused = f.complete(f.downloads->start(first));
    REQUIRE_FALSE(refused);
    CHECK(refused.error().message == "Circuit breaker open for domain 'failing.test'. Too many consecutive failures.");
    CHECK(f.task(first) == before);
    CHECK_FALSE(f.downloads->hasRuns());

    f.clock += 60s;
    CHECK(f.start(first) == StartOutcome::Started);
    CHECK_FALSE(f.complete(f.downloads->start(second)));
    f.pause(first);
    CHECK(f.start(second) == StartOutcome::Started);
    f.succeed(second);
    CHECK(f.start(first) == StartOutcome::Started);
}

TEST_CASE("A failing trial pauses the host again") {
    Fixture f;
    pauseHost(f);
    f.clock += 60s;
    const Uuid trial = f.add("http://failing.test/a");
    f.start(trial);

    f.finish(trial, {.error = "boom"});
    f.until([&] { return !f.downloads->hasRuns(); });

    CHECK_FALSE(f.complete(f.downloads->start(trial)));
    f.clock += 60s;
    CHECK(f.start(trial) == StartOutcome::Started);
}

TEST_CASE("A run that is stopped does not count against its host") {
    Fixture f({.attempts = 3});
    const Uuid id = f.add();

    for (int i = 0; i < 6; ++i) {
        f.start(id);
        f.finish(id, {.error = "boom"});
        f.until([&] { return f.downloads->runState(id) == RunState::RetryBackoff; });
        f.pause(id);
    }

    CHECK(f.start(id) == StartOutcome::Started);
}

// Ways out of a run.

TEST_CASE("An exception from an attempt goes on, and the slot and the trial are given back") {
    Fixture f({.total = 1});
    pauseHost(f);
    f.clock += 60s;
    const Uuid trial = f.add("http://failing.test/a");
    const Uuid next = f.add("http://failing.test/b");
    f.start(trial);
    f.until([&] { return f.attempts.running(trial) != nullptr; });
    testing::FakeAttempts::Call* call = f.attempts.running(trial);
    call->raise = true;
    call->wake.cancel();

    CHECK_THROWS_AS(f.until([] { return false; }), std::runtime_error);

    CHECK(f.downloads->runState(trial) == RunState::Idle);
    CHECK_FALSE(f.downloads->hasRuns());
    CHECK(f.start(next) == StartOutcome::Started);
    f.until([&] { return f.attempts.running(next) != nullptr; });
}

TEST_CASE("The runs end with coroutines that are destroyed, and nothing is left behind") {
    // Before the downloads, as at the end of a program that did not stop them, or after them.
    const bool context_first = GENERATE(false, true);
    Fixture f({.attempts = 3, .total = 3});
    const Uuid backoff = f.add("http://a.test/1");
    const Uuid attempt = f.add("http://b.test/2");
    const Uuid finishing = f.add("http://c.test/3");
    const Uuid waiting = f.add("http://d.test/4");
    for (const Uuid id : {backoff, attempt, finishing, waiting}) f.start(id);
    f.finish(backoff, {.error = "boom"});
    f.closeGate(finishing);
    f.finish(finishing, {.complete = true});
    f.until([&] {
        const std::scoped_lock lock(f.writes_mutex);
        return !f.gated && f.attempts.running(attempt) != nullptr;
    });
    const auto paused = f.spawn(f.downloads->pause(finishing));
    f.poll();
    REQUIRE_FALSE(paused->has_value());

    f.openGate();
    if (context_first) {
        f.store.reset();
        // Their timers belong to the context; the coroutines keep theirs until the context destroys them.
        f.attempts.calls.clear();
        f.context.reset();
        CHECK_FALSE(f.downloads->hasRuns());
        CHECK(f.downloads->runState(attempt) == RunState::Idle);
    }
    // The fixture destroys the rest; the checks of AddressSanitizer are what count here.
}

// Events.

TEST_CASE("A listener may start, pause and remove its task from inside an event") {
    enum class Command { Start, Pause, Remove };
    const Command command = GENERATE(Command::Start, Command::Pause, Command::Remove);
    // One event of a download that runs, and one of a download whose run has just ended.
    const Kind kind = GENERATE(Kind::Progress, Kind::Failed);
    CAPTURE(static_cast<int>(command), static_cast<int>(kind));
    Fixture f({.attempts = 1, .total = 2});
    const Uuid id = f.add("http://a.test/1");
    bool done = false;
    std::vector<std::shared_ptr<bool>> commands;
    f.on_event = [&](const DownloadEvent& event) {
        if (done || event.kind != kind || event.id != id) return;
        done = true;
        const auto finished = std::make_shared<bool>(false);
        commands.push_back(finished);
        asio::co_spawn(
                *f.context,
                [&f, id, command, finished]() -> asio::awaitable<void> {
                    switch (command) {
                        case Command::Start: (void)co_await f.downloads->start(id); break;
                        case Command::Pause: (void)co_await f.downloads->pause(id); break;
                        case Command::Remove: (void)co_await f.downloads->remove({id}); break;
                    }
                    *finished = true;
                },
                [](const std::exception_ptr& error) {
                    if (error) std::rethrow_exception(error);
                });
    };

    // Brings about the event, from inside the engine where it is sent from there.
    f.start(id);
    if (kind == Kind::Progress) {
        f.until([&] { return f.attempts.running(id) != nullptr; });
        asio::post(*f.context, [&] { f.attempts.running(id)->access->progress(id, 10); });
    } else {
        f.finish(id, {.error = "boom"});
    }
    f.until([&] { return done && *commands.at(0); });

    // Whatever the command did, every slot is still counted once: with all runs stopped, two of three new tasks get
    // one.
    for (const DownloadTask& task : f.downloads->tasks()) f.pause(task.id);
    f.until([&] { return !f.downloads->hasRuns(); });
    std::vector<Uuid> fresh;
    for (int i = 0; i < 3; ++i) fresh.push_back(f.add("http://fresh.test/" + std::to_string(i)));
    for (const Uuid each : fresh) f.start(each);
    f.until([&] { return f.attempts.running(fresh[0]) != nullptr && f.attempts.running(fresh[1]) != nullptr; });
    CHECK(f.waits(fresh[2]));
}

TEST_CASE("A task that a listener starts again when it failed has a run and a slot of its own") {
    Fixture f({.total = 1});
    const Uuid id = f.add("http://a.test/1");
    const Uuid other = f.add("http://b.test/2");
    f.start(id);
    bool again = false;
    f.on_event = [&](const DownloadEvent& event) {
        if (event.kind != Kind::Failed || again) return;
        again = true;
        (void)f.spawn(f.downloads->start(id));
    };

    f.finish(id, {.error = "boom"});
    f.until([&] { return f.attempts.count(id) == 2 && f.attempts.running(id) != nullptr; });
    f.start(other);

    CHECK(f.downloads->runState(id) == RunState::Active);
    CHECK(f.task(id).status == DownloadStatus::Downloading);
    CHECK(f.waits(other));
}

TEST_CASE("An event that a listener causes reaches every listener after the one that caused it") {
    Fixture f;
    const Uuid id = f.add();
    std::vector<Kind> seen;
    f.on_event = [&](const DownloadEvent& event) {
        if (event.kind == Kind::Paused) (void)f.spawn(f.downloads->start(id));
    };
    const Subscription second = f.downloads->subscribe([&](const DownloadEvent& event) { seen.push_back(event.kind); });

    asio::post(*f.context, [&] { (void)f.spawn(f.downloads->pause(id)); });
    f.until([&] { return seen.size() == 2; });

    CHECK(seen == std::vector{Kind::Paused, Kind::Started});
}

TEST_CASE("A listener may subscribe and end subscriptions while it is called") {
    Fixture f;
    int first = 0;
    int second = 0;
    Subscription own;
    Subscription added;
    own = f.downloads->subscribe([&](const DownloadEvent&) {
        ++first;
        own.reset();
        added = f.downloads->subscribe([&](const DownloadEvent&) { ++second; });
    });

    f.add("http://a.test/1");
    f.add("http://a.test/2");

    CHECK(first == 1);
    CHECK(second == 1);
}

TEST_CASE("The reserved names of a directory are those of the other tasks that have created a file in it") {
    const testing::TempDir temp;
    const auto settled = [&](std::string name, const std::filesystem::path& directory) {
        DownloadTask task = makeTask();
        task.filename = std::move(name);
        task.save_path = pathText(directory);
        task.filename_settled = true;
        task.status = DownloadStatus::Paused;
        return task;
    };
    DownloadTask own = settled("own.bin", temp.path() / "Files");
    DownloadTask unsettled = settled("unsettled.bin", temp.path() / "Files");
    unsettled.filename_settled = false;
    Fixture f({.tasks = {own, settled("one.bin", temp.path() / "Files"), settled("two.bin", temp.path() / "files"),
                         settled("elsewhere.bin", temp.path() / "other"), unsettled}});
    f.start(own.id);
    f.until([&] { return f.attempts.running(own.id) != nullptr; });

    const TaskAccess& access = *f.attempts.running(own.id)->access;

    CHECK(access.reservedNames(own.id, temp.path() / "Files") == std::vector<std::string>{"one.bin", "two.bin"});
}

TEST_CASE("Progress is announced with the speed of this attempt, without what the file had before") {
    Fixture f;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });
    TaskAccess& access = *f.attempts.running(id)->access;
    access.task(id).downloaded = 1000;
    access.task(id).size = 9000;
    f.clock += 2s;

    access.progress(id, 3000);
    f.clock += 2s;
    access.progress(id, 5000);

    const DownloadEvent& event = f.lastEvent(Kind::Progress, id).event;
    CHECK(event.downloaded == 5000);
    CHECK(event.total == 9000);
    CHECK(event.speed == 1000);
    CHECK(f.task(id).downloaded == 5000);
    f.downloads->tick();
    f.flush();
    CHECK(f.saved(id)->downloaded == 5000);
}

TEST_CASE("The speed of an attempt is that of the bytes that it received itself, over the time since it began") {
    Fixture f;
    const Uuid id = f.add();
    f.start(id);
    f.until([&] { return f.attempts.running(id) != nullptr; });
    TaskAccess& access = *f.attempts.running(id)->access;
    access.task(id).downloaded = 1000;
    access.progress(id, 1000);
    CHECK_FALSE(f.downloads->speed(id));
    access.progress(id, 7000);

    f.clock += 3s;

    CHECK(f.downloads->speed(id) == 2000);
}

TEST_CASE("A download has no speed while it waits for a slot, nor between two attempts") {
    Fixture f({.attempts = 3, .total = 1});
    const Uuid first = f.add("http://blocker.test/x");
    const Uuid second = f.add();
    f.start(first);
    f.start(second);
    f.until([&] { return f.attempts.running(first) != nullptr; });
    f.attempts.running(first)->access->progress(first, 4000);
    f.clock += 2s;

    CHECK_FALSE(f.downloads->speed(second));

    f.finish(first, {.error = "boom"});
    f.until([&] { return f.downloads->runState(first) == RunState::RetryBackoff; });
    CHECK_FALSE(f.downloads->speed(first));
}

}  // namespace
}  // namespace dwso
