// The daemon in the test process: the control pipe, the writer lock and the request to end are those of the test.

#include "cli/daemon.h"

#include <algorithm>
#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <asio/co_spawn.hpp>
#include <asio/post.hpp>
#include <asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "cli/engine_fixture.h"
#include "cli/writer.h"
#include "model/messages.h"

namespace dwso {
namespace {

using testing::CliHome;
using testing::queuedTask;
using testing::ScriptedAttempts;
namespace fs = std::filesystem;

constexpr std::string_view kPipe = R"(\\.\pipe\dwso-test-daemon)";

// What the daemon did with its pipe, and when the queue was written.
struct Steps {
    void add(std::string step) {
        const std::scoped_lock lock(mutex);
        steps.push_back(std::move(step));
    }

    std::vector<std::string> all() {
        const std::scoped_lock lock(mutex);
        return steps;
    }

    std::mutex mutex;
    std::vector<std::string> steps;
};

class FakePipe : public ControlPipe {
public:
    explicit FakePipe(Steps& steps) : steps_(steps) {}

    std::expected<void, ClaimError> claim(std::string_view name) override {
        steps_.add("claim");
        claimed_name = std::string(name);
        if (refusal) return std::unexpected(*refusal);
        return {};
    }

    void serve(const asio::any_io_executor& engine, PipeHandlers handlers) override {
        steps_.add("serve");
        if (serving_fails) throw std::runtime_error("cannot serve");
        engine_ = engine;
        handlers_ = std::move(handlers);
    }

    asio::awaitable<void> stop(std::chrono::milliseconds /*limit*/) override {
        steps_.add("stop");
        co_return;
    }

    void release() override { steps_.add("release"); }

    // As a client of the pipe: the answer, and then the news that the reply was written.
    Response ask(const Request& request) {
        const Response reply = asio::co_spawn(engine_, handlers_.answer(request), asio::use_future).get();
        std::promise<void> told;
        asio::post(engine_, [this, &request, &told] {
            handlers_.answered(request);
            told.set_value();
        });
        told.get_future().get();
        return reply;
    }

    std::optional<ClaimError> refusal{};
    bool serving_fails = false;
    std::string claimed_name;

private:
    Steps& steps_;
    asio::any_io_executor engine_{};
    PipeHandlers handlers_{};
};

struct Daemon : CliHome {
    // Without scripts, a download has begun its attempt when a stop comes, and there is something to save. With them it
    // can still wait for the scripts to load.
    Daemon() { config.scripts.enabled = false; }

    int run(std::expected<std::string, Error> pipe_name = std::string(kPipe)) {
        EngineOptions options = engine();
        options.on_queue_write = [this](std::span<const DownloadTask>) { steps.add("save"); };
        return runDaemon({.engine = std::move(options),
                          .pipe_name = std::move(pipe_name),
                          .pipe = pipe,
                          .take_writer_lock = [this](std::chrono::milliseconds wait) { return takeLock(wait); },
                          .wait_for_stop =
                                  [this] {
                                      if (while_serving) while_serving();
                                  },
                          .request_stop = [this] { ++stop_requests; },
                          .version = "9.8.7",
                          .pid = 4321,
                          .log = log,
                          .io = streams()});
    }

    std::expected<WriterHold, Error> takeLock(std::chrono::milliseconds wait) {
        lock_wait = wait;
        if (while_locking) while_locking();
        if (!lock_free) {
            steps.add("busy");
            return WriterHold();
        }
        steps.add("lock");
        return WriterHold(this, [this, taker = std::this_thread::get_id()](Daemon* /*daemon*/) {
            steps.add(std::this_thread::get_id() == taker ? "unlock" : "unlock on another thread");
        });
    }

    Steps steps;
    FakePipe pipe{steps};
    bool lock_free = true;
    std::chrono::milliseconds lock_wait{};
    std::function<void()> while_locking;  // what another does while the daemon waits for the lock
    std::function<void()> while_serving;
    int stop_requests = 0;
};

// The steps end with the pipe stopping, the last save and the release of the name, in that order. A save that was
// under way when the pipe stopped can come in between. The writer lock is left out.
void checkEnd(std::vector<std::string> steps) {
    std::erase(steps, "unlock");
    const auto stop = std::ranges::find(steps, "stop");
    REQUIRE(stop != steps.end());
    REQUIRE(steps.size() >= 3);
    CHECK(steps.back() == "release");
    CHECK(steps[steps.size() - 2] == "save");
    CHECK(stop < steps.end() - 2);
}

TEST_CASE("The daemon serves until a shutdown request, and frees the name of the pipe after the last save") {
    Daemon daemon;
    daemon.config.folders["a"].auto_start_downloads = true;
    const DownloadTask task = queuedTask();
    daemon.write({task});
    daemon.while_serving = [&daemon] {
        const Response pong = daemon.pipe.ask(request::Ping{});
        REQUIRE(std::holds_alternative<response::Pong>(pong));
        CHECK(std::get<response::Pong>(pong).pid == 4321);
        CHECK(daemon.stop_requests == 0);
        CHECK(std::holds_alternative<response::Ok>(daemon.pipe.ask(request::Shutdown{})));
    };

    CHECK(daemon.run() == 0);
    CHECK(daemon.stop_requests == 1);
    CHECK(daemon.pipe.claimed_name == kPipe);
    CHECK(daemon.output == R"(dwso daemon running (pid 4321, pipe \\.\pipe\dwso-test-daemon))"
                           "\n");
    CHECK(daemon.errors.empty());
    const std::vector<std::string> steps = daemon.steps.all();
    checkEnd(steps);
    // The auto-start folder started it, and the next start takes it up.
    REQUIRE(daemon.queue().size() == 1);
    CHECK(daemon.queue().front().status == DownloadStatus::Downloading);
}

TEST_CASE("A taken name of the pipe ends the daemon with 4 before it loads anything") {
    Daemon daemon;
    std::ofstream(daemon.directory.configFile()) << "[download\n";
    daemon.pipe.refusal = ClaimError{.kind = ClaimError::Kind::AlreadyRunning, .pid = 77};
    CHECK(daemon.run() == 4);
    CHECK(daemon.errors == "Error: dwso is already running (pid 77) for this config directory\n");

    daemon.errors.clear();
    daemon.pipe.refusal = ClaimError{.kind = ClaimError::Kind::AlreadyRunning};
    CHECK(daemon.run() == 4);
    CHECK(daemon.errors == "Error: dwso is already running (pid unknown) for this config directory\n");
    CHECK(daemon.output.empty());
    CHECK(daemon.steps.all() == std::vector<std::string>{"lock", "claim", "unlock", "lock", "claim", "unlock"});
}

TEST_CASE("The daemon holds the writer lock from before it claims the pipe until it serves it, and then loads") {
    Daemon daemon;
    daemon.write();
    const DownloadTask task = queuedTask();
    // What a command that held the lock has written last.
    daemon.while_locking = [&daemon, &task] { daemon.write({task}); };
    Response listed;
    daemon.while_serving = [&] { listed = daemon.pipe.ask(request::List{}); };

    CHECK(daemon.run() == 0);
    CHECK(daemon.lock_wait == std::chrono::seconds(10));
    REQUIRE(std::holds_alternative<response::Tasks>(listed));
    REQUIRE(std::get<response::Tasks>(listed).tasks.size() == 1);
    CHECK(std::get<response::Tasks>(listed).tasks.front().id == task.id);
    std::vector<std::string> steps = daemon.steps.all();
    std::erase(steps, "save");
    CHECK(steps == std::vector<std::string>{"lock", "claim", "serve", "unlock", "stop", "release"});
}

TEST_CASE("A writer lock that another keeps ends the daemon with 4 before it claims or loads anything") {
    Daemon daemon;
    std::ofstream(daemon.directory.configFile()) << "[download\n";
    daemon.lock_free = false;

    CHECK(daemon.run() == 4);
    CHECK(daemon.errors == "Error: another dwso is working on this config directory; try again when it has ended\n");
    CHECK(daemon.output.empty());
    CHECK(daemon.steps.all() == std::vector<std::string>{"busy"});
}

TEST_CASE("A pipe override that names no pipe ends the daemon with 1, and nothing is claimed") {
    Daemon daemon;
    CHECK(daemon.run(std::unexpected(Error{"DWSO_PIPE: not a pipe"})) == 1);
    CHECK(daemon.errors == "Error: DWSO_PIPE: not a pipe\n");
    CHECK(daemon.steps.all().empty());
}

TEST_CASE("Files that do not load give warnings, refuse changes and stay as they are") {
    Daemon daemon;
    const std::string config = "[download]\nretry_count = = 1\n";
    const std::string queue = R"({"version": 2, "tasks": []})";
    REQUIRE(writeAtomic(daemon.directory.configFile(), config));
    REQUIRE(writeAtomic(daemon.directory.queueFile(), queue));
    Response reply;
    daemon.while_serving = [&] { reply = daemon.pipe.ask(request::Add{.url = "http://host.test/file.bin"}); };

    CHECK(daemon.run() == 0);
    CHECK(daemon.errors.contains("config.toml:2"));
    CHECK(daemon.errors.contains("queue.json"));
    CHECK(daemon.errors.contains("commands that save are refused until queue.json is fixed."));
    REQUIRE(std::holds_alternative<response::Error>(reply));
    CHECK(std::get<response::Error>(reply).code == ErrorCode::Internal);
    CHECK(testing::readFile(daemon.directory.configFile()) == config);
    CHECK(testing::readFile(daemon.directory.queueFile()) == queue);
    // It ended without a request, as for Ctrl+C.
    CHECK(daemon.logged().contains("interrupted, shutting down"));
}

TEST_CASE("A last save that fails ends the daemon with 1") {
    Daemon daemon;
    daemon.write();
    daemon.while_serving = [&daemon] {
        std::error_code missing;
        fs::remove(daemon.directory.queueFile(), missing);
        fs::create_directory(daemon.directory.queueFile());
        CHECK(std::holds_alternative<response::Added>(
                daemon.pipe.ask(request::Add{.url = "http://host.test/file.bin"})));
    };

    CHECK(daemon.run() == 1);
    CHECK(daemon.errors.starts_with("Error: failed to save the queue: "));
    CHECK(daemon.steps.all().back() == "release");
    CHECK_FALSE(daemon.logged().contains("daemon stopped"));
}

TEST_CASE("An error while the serving starts saves and then frees the name of the pipe") {
    Daemon daemon;
    daemon.config.folders["a"].auto_start_downloads = true;
    daemon.write({queuedTask()});
    daemon.pipe.serving_fails = true;

    CHECK_THROWS_AS(daemon.run(), std::runtime_error);
    CHECK(daemon.output.empty());
    checkEnd(daemon.steps.all());
}

TEST_CASE("The daemon runs the scripts of the config directory") {
    Daemon daemon;
    daemon.config.scripts.enabled = true;
    daemon.write();
    fs::create_directory(daemon.directory.path() / "scripts");
    std::ofstream(daemon.directory.path() / "scripts" / "a.js") << "dwso.log('loaded');";
    daemon.while_serving = [&daemon] {
        const Response status = daemon.pipe.ask(request::Status{});
        REQUIRE(std::holds_alternative<response::Status>(status));
        CHECK(std::get<response::Status>(status).status.scripts_active);
    };

    CHECK(daemon.run() == 0);

    CHECK(daemon.errors.empty());
    CHECK(daemon.logged().contains("[Script] a.js: loaded"));
}

TEST_CASE("The log of the daemon has its start, a completed download and its end, and no credentials") {
    Daemon daemon;
    daemon.write();
    daemon.attempts->way = ScriptedAttempts::Way::Complete;
    daemon.while_serving = [&daemon] {
        const Response added = daemon.pipe.ask(request::Add{.url = "http://user:SECRET@host.test/file.bin?key=SECRET",
                                                            .headers = {{"Cookie", "sid=SECRET"}},
                                                            .immediate = true});
        REQUIRE(std::holds_alternative<response::Added>(added));
        REQUIRE(std::get<response::Added>(added).added.size() == 1);
        daemon.pipe.ask(request::Wait{.id = std::get<response::Added>(added).added.front().id});
        daemon.pipe.ask(request::Shutdown{});
    };

    CHECK(daemon.run() == 0);
    const std::string log = daemon.logged();
    CHECK(log.contains("config loaded: 2 folders"));
    CHECK(log.contains("queue loaded"));
    CHECK(log.contains("daemon running on "));
    CHECK(log.contains(R"("TRACE","msg":"request: add")"));
    CHECK(log.contains("download completed: file.bin ("));
    CHECK(log.contains("shutdown requested, shutting down"));
    CHECK(log.contains("daemon stopped"));
    CHECK_FALSE(log.contains("SECRET"));
}

}  // namespace
}  // namespace dwso
