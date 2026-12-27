// What the downloads ask of scripts, and what they make of the answers.

#include <algorithm>
#include <asio/post.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/fake_attempts.h"
#include "model/config.h"
#include "model/settings.h"
#include "model/task.h"
#include "script/events.h"

namespace dwso {
namespace {

using testing::Fixture;
using testing::makeTask;
using namespace std::chrono_literals;
using Kind = DownloadEvent::Kind;
using Headers = std::map<std::string, std::string>;

bool logged(const DownloadTask& task, const std::string& message) {
    return std::ranges::contains(task.logs, message, &LogEntry::message);
}

// A task with what a script can change.
DownloadTask taskWithHeaders() {
    DownloadTask task = makeTask();
    task.headers = {{"X-Old", "1"}, {"referer", "http://old.test/"}};
    return task;
}

// The call of beforeRequest with this number, counted from 0, when it has come.
std::shared_ptr<testing::FakeHooks::Call<BeforeRequestEvent>> asked(Fixture& f, size_t number = 0) {
    f.until([&] { return f.hooks.before_requests.size() > number; });
    return f.hooks.before_requests[number];
}

// Answers as if no handler had run.
void pass(Fixture& f, size_t number = 0) {
    const auto call = asked(f, number);
    call->reply(call->event, 0);
}

void untilAttempt(Fixture& f, Uuid id) {
    f.until([&] { return f.attempts.running(id) != nullptr; });
}

TEST_CASE("The changes of beforeRequest are in the record when the attempt begins, and saved") {
    const DownloadTask before = taskWithHeaders();
    Fixture f({.tasks = {before}, .scripts = true});
    f.start(before.id);
    const auto call = asked(f);
    CHECK(call->event.url == before.url);
    CHECK(call->event.headers == before.headers);
    CHECK_FALSE(call->event.user_agent);
    CHECK(call->event.download_id == before.id.text());
    CHECK(f.attempts.count(before.id) == 0);

    BeforeRequestEvent changed = call->event;
    changed.url = "http://other.test/new";
    changed.headers = {{"Referer", "http://new.test/"}};
    changed.user_agent = "agent";
    call->reply(changed);
    untilAttempt(f, before.id);

    const DownloadTask task = f.task(before.id);
    CHECK(task.url == "http://other.test/new");
    CHECK(task.headers == Headers{{"Referer", "http://new.test/"}});
    CHECK(task.user_agent == "agent");
    CHECK(logged(task, "beforeRequest hook executed"));
    f.flush();
    CHECK(f.saved(before.id)->url == "http://other.test/new");
}

TEST_CASE("A change of a script that cannot be sent is not taken over, and neither are the others") {
    enum class Bad { Url, HeaderName, HeaderValue, UserAgent };
    const Bad bad = GENERATE(Bad::Url, Bad::HeaderName, Bad::HeaderValue, Bad::UserAgent);
    const DownloadTask before = taskWithHeaders();
    Fixture f({.tasks = {before}, .scripts = true});
    f.start(before.id);
    const auto call = asked(f);

    BeforeRequestEvent changed = call->event;
    changed.url = "http://other.test/new";
    changed.headers["Authorization"] = "Bearer secret";
    std::string reason;
    switch (bad) {
        case Bad::Url:
            changed.url = "file:///secret";
            reason = "the URL cannot be downloaded";
            break;
        case Bad::HeaderName:
            changed.headers["Two words"] = "secret";
            reason = "invalid header name";
            break;
        case Bad::HeaderValue:
            changed.headers["X-New"] = "secret\r\nHost: other";
            reason = "invalid header value";
            break;
        case Bad::UserAgent:
            changed.user_agent = "secret\n";
            reason = "invalid User-Agent";
            break;
    }
    call->reply(changed);
    untilAttempt(f, before.id);

    const DownloadTask task = f.task(before.id);
    CHECK(task.url == before.url);
    CHECK(task.headers == before.headers);
    CHECK_FALSE(task.user_agent);
    CHECK(logged(task, "The changes of beforeRequest scripts are ignored: " + reason));
}

TEST_CASE("A waiting download is not asked about until it has its slot") {
    Fixture f({.total = 1, .scripts = true});
    const Uuid first = f.add("http://blocker.test/x");
    const Uuid second = f.add();
    f.start(first);
    f.start(second);
    pass(f);
    untilAttempt(f, first);
    f.poll();
    CHECK(f.hooks.before_requests.size() == 1);

    f.pause(first);

    CHECK(asked(f, 1)->event.download_id == second.text());
}

TEST_CASE("The scripts are asked once for a run of two attempts, and again after a pause and a start") {
    Fixture f({.attempts = 2, .second = 1ms, .scripts = true});
    const Uuid id = f.add();
    f.start(id);
    pass(f);

    f.finish(id, {.error = "boom"});
    f.until([&] { return f.attempts.count(id) == 2; });
    CHECK(f.hooks.before_requests.size() == 1);

    f.pause(id);
    f.start(id);
    CHECK(asked(f, 1)->event.download_id == id.text());
}

TEST_CASE("A stop while beforeRequest waits takes effect at once and leaves the record as it was") {
    enum class Command { Pause, Remove, Move };
    const Command command = GENERATE(Command::Pause, Command::Remove, Command::Move);
    const DownloadTask before = taskWithHeaders();
    Fixture f({.tasks = {before}, .scripts = true});
    const Uuid id = before.id;
    f.start(id);
    const auto call = asked(f);

    std::optional<DownloadTask> after;
    switch (command) {
        case Command::Pause:
            f.pause(id);
            after = f.task(id);
            CHECK(after->status == DownloadStatus::Paused);
            break;
        case Command::Remove: after = f.remove(id); break;
        case Command::Move:
            REQUIRE(f.complete(f.downloads->moveToFolder(id, "b")));
            after = f.task(id);
            CHECK(after->folder_id == "b");
            break;
    }

    CHECK(call->over);
    CHECK_FALSE(f.downloads->hasRuns());
    CHECK(f.attempts.count(id) == 0);
    REQUIRE(after);
    CHECK(after->url == before.url);
    CHECK(after->headers == before.headers);
}

TEST_CASE("An answer of beforeRequest that arrives together with a stop is not taken over") {
    const DownloadTask before = taskWithHeaders();
    Fixture f({.tasks = {before}, .scripts = true});
    f.start(before.id);
    const auto call = asked(f);
    BeforeRequestEvent changed = call->event;
    changed.url = "http://other.test/new";

    bool paused = false;
    asio::post(*f.context, [&] {
        // On the thread of the context, this runs the command up to its first wait.
        asio::co_spawn(*f.context, f.downloads->pause(before.id),
                       [&](const std::exception_ptr&, const std::expected<void, Busy>&) { paused = true; });
        call->reply(changed);
    });
    f.until([&] { return paused; });

    CHECK(f.task(before.id).url == before.url);
    CHECK(f.attempts.count(before.id) == 0);
}

TEST_CASE("The trial of a paused host is given back when a script changes the URL to another host") {
    Fixture f({.configure = [](Config& config) { config.folders["b"].scripts_enabled = false; }, .scripts = true});
    // Five failures pause the host. Those of the folder without scripts are not asked about.
    for (int i = 0; i < 5; ++i) {
        const Uuid id = f.add("http://failing.test/" + std::to_string(i), "b");
        f.start(id);
        f.finish(id, {.error = "boom"});
        f.until([&] { return !f.downloads->hasRuns(); });
    }
    f.clock += 60s;
    const Uuid trial = f.add("http://failing.test/a");
    const Uuid next = f.add("http://failing.test/b", "b");
    f.start(trial);
    const auto call = asked(f);

    BeforeRequestEvent changed = call->event;
    changed.url = "http://working.test/a";
    call->reply(changed);
    untilAttempt(f, trial);

    CHECK(f.start(next) == StartOutcome::Started);
}

TEST_CASE("The scripts of a folder with scripts_enabled = false are not asked about anything") {
    Fixture f({.configure = [](Config& config) { config.folders["b"].scripts_enabled = false; }, .scripts = true});
    const Uuid id = f.add("http://host.test/x", "b");
    f.start(id);
    untilAttempt(f, id);
    f.clock += 1s;
    f.attempts.running(id)->access->progress(id, 1);

    f.finish(id, {.error = "boom"});
    f.until([&] { return !f.downloads->hasRuns(); });

    CHECK(f.hooks.before_requests.empty());
    CHECK(f.hooks.progresses.empty());
    CHECK(f.hooks.errors.empty());
}

TEST_CASE("A switch that changes between two events counts for the second") {
    Fixture f({.configure = [](Config& config) { config.scripts.files = {{"a.js", false}}; }, .scripts = true});
    const Uuid id = f.add();
    f.start(id);
    CHECK(asked(f)->switches == ScriptSwitches{{"a.js", false}});
    pass(f);
    untilAttempt(f, id);

    REQUIRE(f.complete(f.downloads->updateConfig([](Config& config) -> std::expected<void, ConfigError> {
        config.scripts.files["a.js"] = true;
        return {};
    })));
    f.finish(id, {.error = "boom"});
    f.until([&] { return !f.downloads->hasRuns(); });

    REQUIRE(f.hooks.errors.size() == 1);
    CHECK(f.hooks.errors[0].switches == ScriptSwitches{{"a.js", true}});
}

TEST_CASE("The scripts hear of the progress at most every 500 ms, first 500 ms after the attempt began") {
    Fixture f({.scripts = true});
    const Uuid id = f.add();
    f.start(id);
    pass(f);
    untilAttempt(f, id);
    TaskAccess& access = *f.attempts.running(id)->access;
    access.task(id).size = 2000;
    const auto began = f.clock;

    for (const int at : {400, 600, 900, 1200}) {
        f.clock = began + std::chrono::milliseconds(at);
        access.progress(id, static_cast<uint64_t>(at));
    }

    REQUIRE(f.hooks.progresses.size() == 2);
    const ProgressEvent& first = f.hooks.progresses[0].event;
    CHECK(first.url == "http://host.test/file.bin");
    CHECK(first.filename == "file.bin");
    CHECK(first.downloaded == 600);
    CHECK(first.total == 2000);
    CHECK(first.speed == Catch::Approx(1000.0));
    CHECK(first.percentage == Catch::Approx(30.0));
    CHECK(f.hooks.progresses[1].event.downloaded == 1200);
}

TEST_CASE("The scripts hear of a failure after the last attempt, before the status is stored and Failed is sent") {
    Fixture f({.attempts = 2, .second = 1ms, .scripts = true});
    const Uuid id = f.add();
    f.start(id);
    pass(f);
    std::optional<DownloadStatus> status_then;
    size_t failed_then = 0;
    f.hooks.on_error = [&] {
        status_then = f.task(id).status;
        failed_then = f.countEvents(Kind::Failed, id);
    };

    f.finish(id, {.error = "first", .status = 500});
    f.finish(id, {.error = "second", .status = 503});
    f.until([&] { return f.countEvents(Kind::Failed, id) == 1; });

    REQUIRE(f.hooks.errors.size() == 1);
    const ErrorEvent& event = f.hooks.errors[0].event;
    CHECK(event.url == "http://host.test/file.bin");
    CHECK(event.filename == "file.bin");
    CHECK(event.error == "second");
    CHECK(event.retry_count == 2);
    CHECK(event.status_code == 503);
    CHECK(status_then == DownloadStatus::Downloading);
    CHECK(failed_then == 0);
}

TEST_CASE("A pause while a retry waits is no failure for the scripts") {
    Fixture f({.attempts = 3, .scripts = true});
    const Uuid id = f.add();
    f.start(id);
    pass(f);
    f.finish(id, {.error = "boom"});
    f.until([&] { return f.downloads->runState(id) == RunState::RetryBackoff; });

    f.pause(id);

    CHECK(f.hooks.errors.empty());
}

TEST_CASE("waitForRuns() waits for a run that a shutdown has left") {
    Fixture f;
    f.attempts.stubborn = true;
    const Uuid id = f.add();
    f.start(id);
    untilAttempt(f, id);
    f.complete(f.downloads->shutdown(1ms));
    REQUIRE(f.downloads->hasRuns());

    bool done = false;
    asio::co_spawn(*f.context, f.downloads->waitForRuns(1h), [&](const std::exception_ptr&) { done = true; });
    f.poll();
    CHECK_FALSE(done);
    f.end(id, {});
    f.until([&] { return done; });

    CHECK_FALSE(f.downloads->hasRuns());
}

}  // namespace
}  // namespace dwso
