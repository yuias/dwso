// The engine as a program uses it: a config directory in a temporary directory, downloads from the test server on
// 127.0.0.1, and no proxy.

#include "engine/engine.h"

#include <algorithm>
#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/co_spawn.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <future>
#include <latch>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "base/file.h"
#include "base/mutex.h"
#include "base/paths.h"
#include "base/time.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/queue_file.h"
#include "model/task.h"
#include "support/temp_dir.h"
#include "support/test_server.h"

namespace dwso {
namespace {

using testing::Resource;
using testing::TempDir;
using testing::TestServer;
using namespace std::chrono_literals;
using Kind = DownloadEvent::Kind;

std::string contentOf(const std::filesystem::path& path) {
    const auto content = readFile(path);
    REQUIRE(content.has_value());
    return *content;
}

std::string part(uint64_t size) { return TestServer::content(0, size); }

Resource versioned(uint64_t size) { return {.size = size, .headers = {{.name = "ETag", .value = "\"v1\""}}}; }

// Waits for what another thread does.
void until(const std::function<bool()>& condition) {
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (!condition()) {
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(1ms);
    }
}

// Runs the command on the engine thread and waits for its result.
template <class T>
T ask(Engine& engine, std::function<asio::awaitable<T>(Downloads&)> command) {
    const auto result = std::make_shared<std::promise<T>>();
    std::future<T> future = result->get_future();
    REQUIRE(engine.run([result, command = std::move(command)](Downloads& downloads) -> asio::awaitable<void> {
        result->set_value(co_await command(downloads));
    }));
    REQUIRE(future.wait_for(20s) == std::future_status::ready);
    return future.get();
}

// What a command can read without waiting.
template <class F>
auto read(Engine& engine, F function) {
    using T = std::invoke_result_t<F&, Downloads&>;
    return ask<T>(engine, [function](Downloads& downloads) -> asio::awaitable<T> { co_return function(downloads); });
}

Uuid add(Engine& engine, const std::string& url, const std::string& folder = "a", bool immediate = true) {
    return ask<Uuid>(engine, [url, folder, immediate](Downloads& downloads) -> asio::awaitable<Uuid> {
        const auto added = co_await downloads.add({.urls = {url}, .folder_id = folder, .immediate = immediate});
        co_return added && !added->added.empty() ? added->added.front().id : Uuid{};
    });
}

std::optional<DownloadTask> finished(Engine& engine, Uuid id) {
    return read(engine, [id](Downloads& downloads) {
        const DownloadTask* task = downloads.historyTask(id);
        return task ? std::optional(*task) : std::nullopt;
    });
}

std::optional<DownloadTask> queued(Engine& engine, Uuid id) {
    return read(engine, [id](Downloads& downloads) {
        const DownloadTask* task = downloads.task(id);
        return task ? std::optional(*task) : std::nullopt;
    });
}

RunState stateOf(Engine& engine, Uuid id) {
    return read(engine, [id](Downloads& downloads) { return downloads.runState(id); });
}

// A config directory with the folders `a`, the default one, and `auto`, which starts its downloads by itself.
struct Home {
    Home() : directory(resolveConfigDir({.override_dir = temp.path()}).value()) {
        config = defaultConfig(pathText(dir));
        config.folders["a"] = {.name = "default", .save_path = pathText(dir)};
        config.folders["auto"] = {.name = "auto", .save_path = pathText(dir), .auto_start_downloads = true};
        writeConfig();
    }

    void writeConfig() const {
        ConfigFile file(directory.configFile(), pathText(temp.path()));
        file.load();
        REQUIRE(file.replace(config));
    }

    void writeQueue(std::span<const DownloadTask> tasks) const {
        QueueFile file(directory.queueFile());
        REQUIRE(file.load());
        REQUIRE(file.save(tasks));
    }

    std::vector<DownloadTask> savedTasks() const {
        const auto tasks = decodeQueue(contentOf(directory.queueFile()), "queue.json");
        REQUIRE(tasks);
        return *tasks;
    }

    DownloadTask task(const std::string& path, const std::string& folder = "a",
                      DownloadStatus status = DownloadStatus::Pending) {
        static int number = 0;  // tasks made later are later in the line
        return {.id = Uuid::random(),
                .url = server.url(path),
                .filename = path.substr(1),
                .save_path = pathText(dir),
                .folder_id = folder,
                .status = status,
                .created_at = Timestamp{std::chrono::seconds(1'700'000'000 + ++number)}};
    }

    EngineOptions options() {
        return {.config_dir = directory,
                .default_directory = pathText(dir),
                .log =
                        [this](LogLevel, const std::string& message) {
                            const MutexLock lock(mutex);
                            messages.push_back(message);
                        },
                .second = 1ms};
    }

    bool logged(std::string_view start) {
        const MutexLock lock(mutex);
        return std::ranges::any_of(messages, [&](const std::string& message) { return message.starts_with(start); });
    }

    TempDir temp;
    std::filesystem::path dir = temp.file(u8"downloads");
    ConfigDir directory;
    TestServer server;
    Config config{};
    Mutex mutex;
    std::vector<std::string> messages DWSO_GUARDED_BY(mutex);
};

// The events of an engine, as a subscriber on the engine thread gets them.
struct Events {
    struct Seen {
        Kind kind;
        Uuid id;
    };

    void subscribe(Engine& engine) {
        subscription = ask<Subscription>(engine, [this](Downloads& downloads) -> asio::awaitable<Subscription> {
            co_return downloads.subscribe([this](const DownloadEvent& event) {
                const MutexLock lock(mutex);
                seen.push_back({.kind = event.kind, .id = event.id});
            });
        });
    }

    std::vector<Kind> of(Uuid id) {
        const MutexLock lock(mutex);
        std::vector<Kind> kinds;
        for (const Seen& each : seen) {
            if (each.id == id && each.kind != Kind::Progress && each.kind != Kind::Changed) kinds.push_back(each.kind);
        }
        return kinds;
    }

    Mutex mutex;
    std::vector<Seen> seen DWSO_GUARDED_BY(mutex);
    Subscription subscription;
};

TEST_CASE("A download is added, downloaded, logged and moved to History") {
    Home home;
    home.server.serve("/file.bin", versioned(2048));
    Events events;
    const auto engine = Engine::start(home.options());
    CHECK_FALSE(engine->loadReport().config_error);
    CHECK_FALSE(engine->loadReport().queue_error);
    CHECK(engine->loadReport().recovered.empty());
    events.subscribe(*engine);

    const Uuid id = add(*engine, home.server.url("/file.bin"));
    until([&] { return finished(*engine, id).has_value(); });

    const DownloadTask done = *finished(*engine, id);
    CHECK(done.status == DownloadStatus::Completed);
    CHECK(done.started_at.has_value());
    CHECK(done.downloaded == 2048);
    CHECK_FALSE(queued(*engine, id));
    CHECK(events.of(id) == std::vector<Kind>{Kind::Added, Kind::Started, Kind::Completed});
    CHECK(contentOf(home.dir / "file.bin") == part(2048));
    engine->shutdown();
    CHECK(home.savedTasks().empty());
    CHECK(std::filesystem::exists(home.directory.logsDir()));
}

TEST_CASE("The retries and the request timeout of the configuration are those of the downloads") {
    Home home;
    home.config.download.retry_count = 1;
    home.config.network.request_timeout_secs = 1;
    home.writeConfig();
    Resource stalled = versioned(100);
    stalled.stall_at = 0;
    home.server.serve("/file.bin", stalled);
    const auto engine = Engine::start(home.options());

    const Uuid id = add(*engine, home.server.url("/file.bin"));
    until([&] { return queued(*engine, id)->status == DownloadStatus::Error; });

    const DownloadTask failed = *queued(*engine, id);
    CHECK(failed.retry_count == 2);
    CHECK(failed.error_message.value_or("").starts_with("Operation timed out"));
}

TEST_CASE("No more downloads run at the same time than the configuration allows") {
    Home home;
    Resource resource = versioned(4096);
    resource.chunk = 1024;
    resource.delay = 30ms;
    for (int i = 0; i < 5; ++i) home.server.serve(std::format("/file{}.bin", i), resource);
    const auto engine = Engine::start(home.options());

    std::vector<Uuid> ids;
    for (int i = 0; i < 5; ++i) ids.push_back(add(*engine, home.server.url(std::format("/file{}.bin", i))));
    until([&] { return std::ranges::all_of(ids, [&](Uuid id) { return finished(*engine, id).has_value(); }); });

    CHECK(home.server.peakGets() <= 3);
    CHECK(home.server.peakGets() >= 2);
    for (int i = 0; i < 5; ++i) CHECK(contentOf(home.dir / std::format("file{}.bin", i)) == part(4096));
}

TEST_CASE("A coroutine on the executor uses the downloads directly") {
    Home home;
    const auto engine = Engine::start(home.options());
    std::promise<size_t> count;

    asio::co_spawn(
            engine->executor(),
            [&]() -> asio::awaitable<void> {
                count.set_value(engine->downloads().tasks().size());
                co_return;
            },
            [](const std::exception_ptr& error) {
                if (error) std::rethrow_exception(error);
            });

    CHECK(count.get_future().get() == 0);
}

TEST_CASE("An interrupted task is recovered as Paused, and without a command the queue file stays as it was") {
    const bool sweeping = GENERATE(false, true);
    Home home;
    const DownloadTask task = home.task("/a.bin", "a", DownloadStatus::Downloading);
    // Written by hand, so that any write of the engine would change it.
    std::string queue = encodeQueue(std::vector{task});
    queue += "\n\n";
    REQUIRE(writeAtomic(home.directory.queueFile(), queue));
    const std::string config = contentOf(home.directory.configFile());
    EngineOptions options = home.options();
    options.auto_start = sweeping;
    options.save_period = 20ms;

    const auto engine = Engine::start(std::move(options));
    CHECK(engine->loadReport().recovered == std::vector{task.id});
    CHECK(queued(*engine, task.id)->status == DownloadStatus::Paused);
    // Some periods, in which nothing is to happen.
    std::this_thread::sleep_for(100ms);
    CHECK(stateOf(*engine, task.id) == RunState::Idle);
    engine->shutdown();

    CHECK(contentOf(home.directory.queueFile()) == queue);
    CHECK(contentOf(home.directory.configFile()) == config);
    CHECK(home.server.requests().empty());
}

TEST_CASE("A queue that does not load gives an empty engine, and its file is never written") {
    Home home;
    const std::string broken = "not a queue";
    REQUIRE(writeAtomic(home.directory.queueFile(), broken));
    home.server.serve("/file.bin", versioned(10));
    EngineOptions options = home.options();
    options.auto_start = true;
    options.save_period = 20ms;

    const auto engine = Engine::start(std::move(options));
    CHECK(engine->loadReport().queue_error.has_value());
    CHECK(read(*engine, [](Downloads& downloads) { return downloads.tasks().size(); }) == 0);
    // A host refuses commands now. One that comes all the same changes nothing in the file.
    const Uuid id = add(*engine, home.server.url("/file.bin"));
    until([&] { return finished(*engine, id).has_value(); });
    until([&] { return home.logged("cannot save the queue"); });
    add(*engine, home.server.url("/other.bin"), "a", false);
    engine->shutdown();

    CHECK(contentOf(home.directory.queueFile()) == broken);
}

TEST_CASE("A configuration that does not load is never written") {
    Home home;
    const DownloadTask task = home.task("/a.bin", "a", DownloadStatus::Downloading);
    home.writeQueue(std::vector{task});
    const std::string queue = contentOf(home.directory.queueFile());
    const std::string broken = "[[[";
    REQUIRE(writeAtomic(home.directory.configFile(), broken));
    EngineOptions options = home.options();
    options.auto_start = true;
    options.save_period = 20ms;

    const auto engine = Engine::start(std::move(options));
    CHECK(engine->loadReport().config_error.has_value());
    CHECK(engine->loadReport().recovered == std::vector{task.id});
    const bool refused = ask<bool>(*engine, [](Downloads& downloads) -> asio::awaitable<bool> {
        const auto updated = co_await downloads.updateConfig([](Config& config) -> std::expected<void, ConfigError> {
            config.download.max_concurrent = 7;
            return {};
        });
        co_return !updated && updated.error().kind == ConfigError::Kind::NotSaved;
    });
    CHECK(refused);
    engine->shutdown();

    CHECK(contentOf(home.directory.configFile()) == broken);
    CHECK(contentOf(home.directory.queueFile()) == queue);
}

TEST_CASE("A running, a waiting and a retrying download are saved so, and the next start recovers two of them") {
    Home home;
    home.config.download.max_concurrent = 2;
    home.config.download.retry_delay_secs = 3600;
    home.writeConfig();
    Resource stalled = versioned(1000);
    stalled.stall_at = 400;
    home.server.serve("/running.bin", stalled);
    Resource failing = versioned(100);
    failing.get_statuses = {404};
    home.server.serve("/backoff.bin", failing);
    home.server.serve("/waiting.bin", versioned(500));

    Uuid running{};
    Uuid backoff{};
    Uuid waiting{};
    {
        EngineOptions options = home.options();
        options.second = 1s;
        const auto engine = Engine::start(std::move(options));
        running = add(*engine, home.server.url("/running.bin"), "auto");
        backoff = add(*engine, home.server.url("/backoff.bin"), "auto");
        waiting = add(*engine, home.server.url("/waiting.bin"), "auto");
        until([&] { return stateOf(*engine, backoff) == RunState::RetryBackoff; });
        until([&] { return fileSize(home.dir / "running.bin") == 400; });
        CHECK(stateOf(*engine, waiting) == RunState::Active);
    }

    std::map<Uuid, DownloadTask> saved;
    for (DownloadTask& task : home.savedTasks()) saved.emplace(task.id, std::move(task));
    REQUIRE(saved.size() == 3);
    CHECK(saved.at(running).status == DownloadStatus::Downloading);
    CHECK(saved.at(running).downloaded == 400);
    CHECK(saved.at(running).etag == "\"v1\"");
    CHECK(saved.at(running).filename_settled);
    CHECK(saved.at(waiting).status == DownloadStatus::Downloading);
    CHECK_FALSE(saved.at(waiting).filename_settled);
    CHECK(saved.at(backoff).status == DownloadStatus::Paused);
    CHECK(saved.at(backoff).retry_count == 1);

    home.server.serve("/running.bin", versioned(1000));
    const size_t before = home.server.requests().size();
    EngineOptions options = home.options();
    options.auto_start = true;
    const auto engine = Engine::start(std::move(options));
    CHECK(engine->loadReport().recovered.size() == 2);
    until([&] { return finished(*engine, running) && finished(*engine, waiting); });

    CHECK(queued(*engine, backoff)->status == DownloadStatus::Paused);
    CHECK(stateOf(*engine, backoff) == RunState::Idle);
    CHECK(contentOf(home.dir / "running.bin") == part(1000));
    CHECK(contentOf(home.dir / "waiting.bin") == part(500));
    const auto requests = home.server.requests();
    CHECK(std::ranges::any_of(std::span(requests).subspan(before), [](const testing::SeenRequest& request) {
        return request.method == "GET" && request.target == "/running.bin" && request.header("Range") == "bytes=400-";
    }));
}

TEST_CASE("The daemon starts the pending tasks of the folders that start by themselves, and the recovered ones") {
    Home home;
    home.config.folders["auto"].max_concurrent = 1;
    home.writeConfig();
    const DownloadTask first = home.task("/first.bin", "auto");
    const DownloadTask second = home.task("/second.bin", "auto");
    const DownloadTask interrupted = home.task("/interrupted.bin", "auto", DownloadStatus::Downloading);
    const DownloadTask paused = home.task("/paused.bin", "auto", DownloadStatus::Paused);
    const DownloadTask pending = home.task("/pending.bin", "a");
    const DownloadTask stopped = home.task("/stopped.bin", "a", DownloadStatus::Downloading);
    home.writeQueue(std::vector{first, second, interrupted, paused, pending, stopped});
    for (const char* path : {"/first.bin", "/second.bin", "/interrupted.bin", "/later.bin"}) {
        home.server.serve(path, versioned(100));
    }
    EngineOptions options = home.options();
    options.auto_start = true;
    options.save_period = 20ms;

    const auto engine = Engine::start(std::move(options));
    until([&] {
        return finished(*engine, first.id) && finished(*engine, second.id) && finished(*engine, interrupted.id);
    });
    CHECK(queued(*engine, paused.id)->status == DownloadStatus::Paused);
    CHECK(queued(*engine, pending.id)->status == DownloadStatus::Pending);
    CHECK(queued(*engine, stopped.id)->status == DownloadStatus::Paused);

    // A task that nothing has started is found by the next period.
    const Uuid later = ask<Uuid>(*engine, [&](Downloads& downloads) -> asio::awaitable<Uuid> {
        const auto added = co_await downloads.add(
                {.urls = {home.server.url("/later.bin")}, .folder_id = "auto", .may_start = false});
        co_return added->added.front().id;
    });
    until([&] { return finished(*engine, later).has_value(); });
}

TEST_CASE("The periodic save writes what has changed, and nothing when nothing has") {
    Home home;
    Resource stalled = versioned(1000);
    stalled.stall_at = 400;
    home.server.serve("/file.bin", stalled);
    Mutex mutex;
    size_t writes = 0;
    uint64_t written = 0;
    EngineOptions options = home.options();
    options.save_period = 50ms;
    options.on_queue_write = [&](std::span<const DownloadTask> tasks) {
        const MutexLock lock(mutex);
        ++writes;
        written = tasks.empty() ? 0 : tasks.front().downloaded;
    };
    const auto value = [&](auto& of) {
        const MutexLock lock(mutex);
        return of;
    };

    const auto engine = Engine::start(std::move(options));
    add(*engine, home.server.url("/file.bin"));
    // Progress asks for no save, so it is the period that writes it. Nothing changes afterwards.
    until([&] { return value(written) == 400; });
    const size_t count = value(writes);
    // Some periods, in which nothing is to be written.
    std::this_thread::sleep_for(300ms);
    CHECK(value(writes) == count);
}

TEST_CASE("A save that fails goes to the log and is tried again") {
    Home home;
    home.writeQueue({});
    EngineOptions options = home.options();
    options.save_period = 20ms;
    const auto engine = Engine::start(std::move(options));
    // A directory in the place of the file.
    std::filesystem::remove(home.directory.queueFile());
    std::filesystem::create_directory(home.directory.queueFile());

    add(*engine, home.server.url("/file.bin"), "a", false);
    until([&] { return home.logged("cannot save the queue"); });
    std::filesystem::remove(home.directory.queueFile());

    until([&] { return fileSize(home.directory.queueFile()).has_value(); });
    CHECK(home.savedTasks().size() == 1);
}

TEST_CASE("A shutdown whose last save failed tells why") {
    const bool blocked = GENERATE(false, true);
    Home home;
    home.writeQueue({});
    const auto engine = Engine::start(home.options());
    if (blocked) {
        // A directory in the place of the file.
        std::filesystem::remove(home.directory.queueFile());
        std::filesystem::create_directory(home.directory.queueFile());
    }

    add(*engine, home.server.url("/file.bin"), "a", false);
    engine->shutdown();

    CHECK(engine->saveError().has_value() == blocked);
}

TEST_CASE("A queue that did not load is not written, which is no failed save") {
    Home home;
    REQUIRE(writeAtomic(home.directory.queueFile(), "not a queue"));
    const auto engine = Engine::start(home.options());

    add(*engine, home.server.url("/file.bin"), "a", false);
    until([&] { return home.logged("cannot save the queue"); });
    engine->shutdown();

    CHECK_FALSE(engine->saveError());
}

TEST_CASE("A command from another thread is either run before the shutdown ends or refused") {
    Home home;
    const auto engine = Engine::start(home.options());
    std::atomic<int> accepted = 0;
    std::atomic<int> ended = 0;
    std::atomic<bool> closed = false;
    std::atomic<bool> late = false;

    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&] {
            // Half of them wait for a save, so that some have not ended when the shutdown begins.
            for (int sent = 0;; ++sent) {
                const bool waits = sent % 2 == 0;
                const bool taken = engine->run([&, waits](Downloads& downloads) -> asio::awaitable<void> {
                    if (waits) static_cast<void>(co_await downloads.save());
                    if (closed) late = true;
                    ++ended;
                });
                if (!taken) return;
                ++accepted;
                std::this_thread::sleep_for(1ms);
            }
        });
    }
    until([&] { return accepted > 100; });
    engine->shutdown();
    closed = true;
    for (std::thread& thread : threads) thread.join();

    CHECK(ended == accepted);
    CHECK_FALSE(late);
    CHECK_FALSE(engine->run([](Downloads&) -> asio::awaitable<void> { co_return; }));
}

TEST_CASE("Two threads shut the engine down, and both return when it is down") {
    Home home;
    Resource stalled = versioned(1000);
    stalled.stall_at = 400;
    home.server.serve("/file.bin", stalled);
    const auto engine = Engine::start(home.options());
    add(*engine, home.server.url("/file.bin"));
    until([&] { return fileSize(home.dir / "file.bin") == 400; });
    std::latch both{2};
    std::atomic<int> saw_the_end = 0;

    const auto close = [&] {
        both.arrive_and_wait();
        engine->shutdown();
        const auto saved = readFile(home.directory.queueFile());
        const auto tasks = saved ? decodeQueue(*saved, "queue.json") : std::unexpected(Error{"not read"});
        const bool last = tasks && tasks->size() == 1 && tasks->front().downloaded == 400;
        if (last && !engine->run([](Downloads&) -> asio::awaitable<void> { co_return; })) ++saw_the_end;
    };
    std::thread other(close);
    close();
    other.join();

    CHECK(saw_the_end == 2);
}

// Ignores its stop, as an attempt that waits for a disk that does not answer.
class StubbornAttempts : public Attempts {
public:
    asio::awaitable<AttemptResult> run(Uuid id, TaskAccess& access) override {
        access.progress(id, 123);  // a change that asks for no save
        running = true;
        asio::steady_timer never(co_await asio::this_coro::executor, asio::steady_timer::time_point::max());
        for (;;) co_await never.async_wait(asio::as_tuple(asio::use_awaitable));
    }

    std::atomic<bool> running = false;
};

TEST_CASE("An attempt that ignores its stop delays the shutdown by the limit, and the queue is saved") {
    Home home;
    const auto attempts = std::make_shared<StubbornAttempts>();
    EngineOptions options = home.options();
    options.attempts = attempts;
    options.stop_limit = 1500ms;
    const auto engine = Engine::start(std::move(options));
    const Uuid id = add(*engine, home.server.url("/file.bin"));
    until([&] { return attempts->running.load(); });
    // A command that waits for this run is not run to its end.
    auto answer = std::make_shared<std::promise<void>>();
    std::future<void> answered = answer->get_future();
    REQUIRE(engine->run([answer = std::move(answer), id](Downloads& downloads) -> asio::awaitable<void> {
        static_cast<void>(co_await downloads.pause(id));
        answer->set_value();
    }));

    const auto start = std::chrono::steady_clock::now();
    engine->shutdown();
    const auto took = std::chrono::steady_clock::now() - start;

    CHECK(took >= 1500ms);
    // Waited for once, not twice.
    CHECK(took < 3000ms);
    REQUIRE(home.savedTasks().size() == 1);
    CHECK(home.savedTasks().front().downloaded == 123);
    // The command was destroyed, and with it what it would have answered with.
    REQUIRE(answered.wait_for(0s) == std::future_status::ready);
    CHECK_THROWS_AS(answered.get(), std::future_error);
}

}  // namespace
}  // namespace dwso
