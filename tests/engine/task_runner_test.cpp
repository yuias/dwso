#include "engine/task_runner.h"

#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "support/temp_dir.h"
#include "support/test_server.h"

namespace {

using dwso::TaskId;
using dwso::TaskRunner;
using dwso::Wanted;
using dwso::testing::readFile;
using dwso::testing::TempDir;
using dwso::testing::TestServer;
using Clock = std::chrono::steady_clock;

constexpr size_t kDownloads = 50;
constexpr int kCommands = 2000;
constexpr std::chrono::microseconds kCommandInterval{1000};

struct Download {
    TaskId id;
    std::filesystem::path file;
    std::string content;
};

// The test thread is the engine thread. Its executor has work until stop() runs.
class Engine {
public:
    // The server sends slowly enough that transfers are still running while the commands arrive.
    void addDownloads() {
        for (size_t i = 0; i < kDownloads; ++i) {
            const uint64_t size = 98304 + i * 997;
            const std::filesystem::path file = directory.file(u8"ダウンロード-") += std::to_string(i);
            const std::string path = std::format("/data{}", i);
            server.serve(path, {.size = size, .salt = i, .chunk = 4096, .delay = std::chrono::milliseconds(16)});
            const std::string url = server.url(path);
            downloads.push_back({runner.add(url, file), file, TestServer::content(0, size, i)});
        }
    }

    void run() {
        context.run_for(std::chrono::seconds(40));
        REQUIRE(context.stopped());
        context.restart();
    }

    // Lets the engine work until nothing is left to do.
    void runUntilIdle() {
        asio::co_spawn(context, runner.idle(), asio::detached);
        context.run_for(std::chrono::seconds(10));
        REQUIRE(context.stopped());
        context.restart();
    }

    TestServer server;
    const TempDir directory;
    asio::io_context context;
    TaskRunner runner{context.get_executor()};
    std::vector<Download> downloads;
};

// Posts random commands from a thread of its own, spread evenly over time. The same seed gives the same commands.
// command runs on the engine thread. The thread is joined also when a failure ends the test early; destroying a
// joinable std::thread would end the program instead.
template <class Command, class Done>
std::jthread commander(Engine& engine, uint32_t seed, Command command, Done done) {
    return std::jthread([&engine, seed, command, done] {
        std::mt19937 random(seed);
        const Clock::time_point start = Clock::now();
        for (int i = 0; i < kCommands; ++i) {
            // Where the sleep is coarser than the interval, the commands that are due go out together.
            std::this_thread::sleep_until(start + i * kCommandInterval);
            const TaskId id = engine.downloads[random() % kDownloads].id;
            const uint32_t roll = random() % 100;
            // Few removals, so that most tasks live to the end.
            const Wanted wanted = roll == 0 ? Wanted::Remove : roll < 50 ? Wanted::Pause : Wanted::Run;
            asio::post(engine.context, [command, id, wanted] { command(id, wanted); });
        }
        asio::post(engine.context, done);
    });
}

void apply(TaskRunner& runner, TaskId id, Wanted wanted) {
    switch (wanted) {
        case Wanted::Run: runner.resume(id); break;
        case Wanted::Pause: runner.pause(id); break;
        case Wanted::Remove: runner.remove(id); break;
    }
}

using WorkGuard = asio::executor_work_guard<asio::io_context::executor_type>;

asio::awaitable<void> finish(TaskRunner& runner, WorkGuard& work) {
    co_await runner.idle();
    co_await runner.shutdown();
    work.reset();
}

void runTrial(uint32_t seed) {
    INFO("seed " << seed);
    Engine engine;
    engine.addDownloads();
    WorkGuard work = asio::make_work_guard(engine.context);
    int hit_running = 0;
    std::set<TaskId> removed;

    std::jthread thread = commander(
            engine, seed,
            [&](TaskId id, Wanted wanted) {
                if (const auto task = engine.runner.task(id); task && task->transferring) ++hit_running;
                if (wanted == Wanted::Remove) removed.insert(id);
                apply(engine.runner, id, wanted);
            },
            [&] {
                for (const Download& download : engine.downloads) engine.runner.resume(download.id);
                asio::co_spawn(engine.context, finish(engine.runner, work), asio::detached);
            });
    engine.context.run_for(std::chrono::seconds(40));
    thread.join();
    REQUIRE(engine.context.stopped());

    CHECK(engine.runner.errors() == std::vector<std::string>{});
    CHECK(engine.runner.peakTransfers() == TaskRunner::kMaxTransfers);
    CHECK(hit_running >= 50);
    CHECK_FALSE(removed.empty());
    CHECK(removed.size() < kDownloads);
    for (const Download& download : engine.downloads) {
        INFO("task " << download.id);
        const auto task = engine.runner.task(download.id);
        if (removed.contains(download.id)) {
            CHECK_FALSE(task.has_value());
            CHECK_FALSE(std::filesystem::exists(download.file));
        } else {
            REQUIRE(task.has_value());
            CHECK(task->complete);
            CHECK(readFile(download.file) == download.content);
        }
    }
}

// Waits on the engine thread for a condition that another thread brings about.
template <class Condition>
asio::awaitable<void> until(Condition condition) {
    asio::steady_timer timer(co_await asio::this_coro::executor);
    while (!condition()) {
        timer.expires_after(std::chrono::milliseconds(1));
        co_await timer.async_wait(asio::use_awaitable);
    }
}

}  // namespace

TEST_CASE("50 downloads survive random commands, seed 1") { runTrial(1); }
TEST_CASE("50 downloads survive random commands, seed 2") { runTrial(2); }
TEST_CASE("50 downloads survive random commands, seed 3") { runTrial(3); }
TEST_CASE("50 downloads survive random commands, seed 4") { runTrial(4); }
TEST_CASE("50 downloads survive random commands, seed 5") { runTrial(5); }

TEST_CASE("Shutting down in the middle of the commands ends all transfers") {
    constexpr uint32_t kSeed = 6;
    INFO("seed " << kSeed);
    Engine engine;
    engine.addDownloads();
    WorkGuard work = asio::make_work_guard(engine.context);
    int received = 0;
    std::optional<Clock::time_point> shutdown_started;
    std::optional<Clock::duration> shutdown_took;
    std::set<TaskId> removed;

    // The thread goes on sending commands after the shutdown has started and after it has ended.
    std::jthread thread = commander(
            engine, kSeed,
            [&](TaskId id, Wanted wanted) {
                if (++received == kCommands / 4) {
                    shutdown_started = Clock::now();
                    asio::co_spawn(
                            engine.context,
                            [&]() -> asio::awaitable<void> {
                                co_await engine.runner.shutdown();
                                shutdown_took = Clock::now() - *shutdown_started;
                            },
                            asio::detached);
                }
                if (!shutdown_started && wanted == Wanted::Remove) removed.insert(id);
                apply(engine.runner, id, wanted);
            },
            [&] { work.reset(); });
    engine.context.run_for(std::chrono::seconds(40));
    thread.join();
    REQUIRE(engine.context.stopped());

    REQUIRE(shutdown_took.has_value());
    CHECK(*shutdown_took < std::chrono::seconds(5));
    CHECK(engine.runner.errors() == std::vector<std::string>{});
    size_t unfinished = 0;
    for (const Download& download : engine.downloads) {
        INFO("task " << download.id);
        const auto task = engine.runner.task(download.id);
        CHECK(task.has_value() != removed.contains(download.id));
        if (!task) {
            CHECK_FALSE(std::filesystem::exists(download.file));
            continue;
        }
        CHECK_FALSE(task->has_coroutine);
        if (!task->complete) ++unfinished;
        if (std::filesystem::exists(download.file)) {
            CHECK(download.content.starts_with(readFile(download.file)));
            CHECK(std::filesystem::remove(download.file));  // fails on Windows if the file were still open
        }
    }
    CHECK(unfinished > 0);
}

TEST_CASE("A command that arrives before the transfer is awaited takes effect") {
    Engine engine;
    const auto file = engine.directory.file(u8"early");
    engine.server.serve("/data", {.size = 5000});
    const TaskId id = engine.runner.add(engine.server.url("/data"), file);
    engine.runner.pause(id);  // the coroutine has not started yet
    engine.runUntilIdle();

    CHECK(engine.server.requests().empty());
    CHECK_FALSE(std::filesystem::exists(file));

    engine.runner.resume(id);
    engine.runUntilIdle();

    CHECK(engine.server.requests().size() == 1);
    CHECK(readFile(file) == TestServer::content(0, 5000));
    CHECK(engine.runner.errors().empty());
}

TEST_CASE("A command that arrives after the transfer has ended takes effect") {
    Engine engine;
    const auto file = engine.directory.file(u8"late");
    engine.server.serve("/data", {.size = 5000});
    const TaskId id = engine.runner.add(engine.server.url("/data"), file);
    const Wanted wanted = GENERATE(Wanted::Pause, Wanted::Remove);

    // Keeps the engine thread busy until the file is whole, so that the result waits in the queue while the
    // command is applied.
    asio::post(engine.context, [&] {
        std::error_code error;
        const Clock::time_point limit = Clock::now() + std::chrono::seconds(10);
        while (std::filesystem::file_size(file, error) != 5000 && Clock::now() < limit) std::this_thread::yield();
        REQUIRE(engine.runner.task(id)->transferring);
        apply(engine.runner, id, wanted);
    });
    engine.runUntilIdle();

    if (wanted == Wanted::Remove) {
        CHECK_FALSE(engine.runner.task(id).has_value());
        CHECK_FALSE(std::filesystem::exists(file));
    } else {
        CHECK(engine.runner.task(id)->complete);
        engine.runner.resume(id);
        engine.runUntilIdle();
        CHECK(readFile(file) == TestServer::content(0, 5000));
    }
    CHECK(engine.server.requests().size() == 1);  // a complete file is not asked for again
    CHECK(engine.runner.errors().empty());
}

TEST_CASE("Removing a running task waits for the transfer to end") {
    Engine engine;
    const auto file = engine.directory.file(u8"removed");
    engine.server.serve("/data", {.size = 100000, .stall_at = 50000});
    const TaskId id = engine.runner.add(engine.server.url("/data"), file);

    asio::co_spawn(
            engine.context,
            [&]() -> asio::awaitable<void> {
                co_await until([&] { return engine.runner.task(id)->downloaded > 0; });
                engine.runner.remove(id);
                // The file is open, so the task stays until the transfer has ended.
                CHECK(engine.runner.task(id).has_value());
                CHECK(std::filesystem::exists(file));
                engine.runner.resume(id);  // a removal cannot be taken back
                co_await engine.runner.idle();
                CHECK_FALSE(engine.runner.task(id).has_value());
                CHECK_FALSE(std::filesystem::exists(file));
            },
            asio::detached);
    engine.run();

    CHECK(engine.runner.errors().empty());
}
