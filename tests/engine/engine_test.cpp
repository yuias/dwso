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
#include <limits>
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
#include "engine/hooks.h"
#include "engine/response.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/queue_file.h"
#include "model/settings.h"
#include "model/task.h"
#include "model/task_edit.h"
#include "script/events.h"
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

// What the engine says of a URL for a record of the folder `a`.
std::expected<ServerInfo, Error> preview(Engine& engine, const std::string& url, const std::string& referrer = {}) {
    using Answer = std::expected<ServerInfo, Error>;
    return ask<Answer>(engine, [&engine, url, referrer](Downloads& downloads) -> asio::awaitable<Answer> {
        DownloadTask task = newTask(url, "a", downloads.config(), Timestamp{});
        if (!referrer.empty()) setHeader(task, "Referer", referrer);
        co_return co_await engine.preview(std::move(task));
    });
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

    void writeScript(const std::string& name, std::string_view text) const {
        std::filesystem::create_directories(directory.path() / "scripts");
        REQUIRE(writeAtomic(directory.path() / "scripts" / name, text));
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

TEST_CASE("A preview asks as a download of the folder would, and gives what the server says") {
    Home home;
    home.config.folders["a"].user_agent = "Folder/1.0";
    home.writeConfig();
    home.server.serve("/file",
                      {.size = 2048,
                       .headers = {{.name = "Content-Disposition", .value = "attachment; filename=\"report.pdf\""}}});
    const auto engine = Engine::start(home.options());

    const auto info = preview(*engine, home.server.url("/file"), "http://host.test/page");

    REQUIRE(info);
    CHECK(info->status == 200);
    CHECK(info->size == 2048);
    CHECK(info->filename == "report.pdf");
    const auto requests = home.server.requests();
    REQUIRE(requests.size() == 1);
    CHECK(requests[0].method == "HEAD");
    CHECK(requests[0].header("User-Agent") == "Folder/1.0");
    CHECK(requests[0].header("Referer") == "http://host.test/page");
}

TEST_CASE("A preview of a URL that the server does not have is a result with its status") {
    Home home;
    const auto engine = Engine::start(home.options());

    const auto info = preview(*engine, home.server.url("/missing"));

    REQUIRE(info);
    CHECK(info->status == 404);
}

TEST_CASE("A preview whose connection is refused is an error") {
    Home home;
    const auto engine = Engine::start(home.options());
    std::string nobody;
    {
        const TestServer gone;
        nobody = gone.url("/file.bin");
    }

    const auto info = preview(*engine, nobody);

    REQUIRE_FALSE(info);
    CHECK_FALSE(info.error().message.empty());
}

TEST_CASE("The retries of the configuration are those of the downloads") {
    Home home;
    home.config.download.retry_count = 1;
    home.writeConfig();
    const auto engine = Engine::start(home.options());

    const Uuid id = add(*engine, home.server.url("/missing.bin"));
    until([&] { return queued(*engine, id)->status == DownloadStatus::Error; });

    const DownloadTask failed = *queued(*engine, id);
    CHECK(failed.retry_count == 2);
    CHECK(failed.error_message.value_or("").starts_with("HTTP 404"));
}

TEST_CASE("The limits of the requests are those of the configuration and of the options") {
    const RequestTimeouts limits = requestTimeouts({.connect_timeout_secs = 7, .request_timeout_secs = 9}, 11ms);
    CHECK(limits.connect == 7s);
    CHECK(limits.request == 9s);
    CHECK(limits.stall == 11ms);

    // 0 stays no limit, and a time of years is cut.
    const RequestTimeouts odd = requestTimeouts(
            {.connect_timeout_secs = 0, .request_timeout_secs = std::numeric_limits<uint64_t>::max()}, 0ms);
    CHECK(odd.connect == 0ms);
    CHECK(odd.request == std::chrono::days(365));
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

    const auto engine = Engine::start(std::move(options));
    CHECK(engine->loadReport().recovered == std::vector{task.id});
    CHECK(queued(*engine, task.id)->status == DownloadStatus::Paused);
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

TEST_CASE("After a configuration that did not load, every download stays in its folder") {
    Home home;
    // A folder of the file, which the defaults that stand in for it do not have.
    const DownloadTask task = home.task("/a.bin", "auto");
    home.writeQueue(std::vector{task});
    REQUIRE(writeAtomic(home.directory.configFile(), "[[["));

    const auto engine = Engine::start(home.options());
    CHECK(queued(*engine, task.id)->folder_id == "auto");
    CHECK(ask<bool>(*engine, [](Downloads& downloads) -> asio::awaitable<bool> {
        co_return (co_await downloads.save()).has_value();
    }));
    engine->shutdown();

    CHECK(home.savedTasks().at(0).folder_id == "auto");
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

TEST_CASE("The periodic save writes what has changed") {
    Home home;
    Resource stalled = versioned(1000);
    stalled.stall_at = 400;
    home.server.serve("/file.bin", stalled);
    Mutex mutex;
    uint64_t written = 0;
    EngineOptions options = home.options();
    options.save_period = 50ms;
    options.on_queue_write = [&](std::span<const DownloadTask> tasks) {
        const MutexLock lock(mutex);
        written = tasks.empty() ? 0 : tasks.front().downloaded;
    };

    const auto engine = Engine::start(std::move(options));
    add(*engine, home.server.url("/file.bin"));
    // Progress asks for no save, so it is the period that writes it.
    until([&] {
        const MutexLock lock(mutex);
        return written == 400;
    });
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

TEST_CASE("A command that is accepted has ended when the shutdown returns, and none is accepted afterwards") {
    Home home;
    const auto engine = Engine::start(home.options());
    int ended = 0;  // of the engine thread, read when it has ended

    // The second waits for a save, so that it is still waiting when the shutdown begins.
    for (const bool waits : {false, true}) {
        REQUIRE(engine->run([&ended, waits](Downloads& downloads) -> asio::awaitable<void> {
            if (waits) static_cast<void>(co_await downloads.save());
            ++ended;
        }));
    }
    engine->shutdown();

    CHECK(ended == 2);
    CHECK_FALSE(engine->run([](Downloads&) -> asio::awaitable<void> { co_return; }));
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

TEST_CASE("An attempt that ignores its stop does not keep the shutdown from saving the queue") {
    Home home;
    // The pause below still waits for the run when the engine ends.
    home.config.download.claim_wait_ms = 3'600'000;
    home.writeConfig();
    const auto attempts = std::make_shared<StubbornAttempts>();
    EngineOptions options = home.options();
    options.attempts = attempts;
    options.stop_limit = 1ms;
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

    engine->shutdown();

    REQUIRE(home.savedTasks().size() == 1);
    CHECK(home.savedTasks().front().downloaded == 123);
    // The command was destroyed, and with it what it would have answered with.
    REQUIRE(answered.wait_for(0s) == std::future_status::ready);
    CHECK_THROWS_AS(answered.get(), std::future_error);
}

TEST_CASE("A download that the start of the engine begins is changed by the scripts") {
    Home home;
    home.writeScript("header.js", "dwso.on('beforeRequest', function (e) { e.headers['X-Script'] = 'yes'; });");
    home.writeScript("name.js", "dwso.on('completed', function (e) { e.newFilename = 'renamed.bin'; });");
    home.server.serve("/file.bin", versioned(100));
    const DownloadTask task = home.task("/file.bin", "auto");
    home.writeQueue(std::vector{task});
    EngineOptions options = home.options();
    options.auto_start = true;
    options.run_scripts = true;

    const auto engine = Engine::start(std::move(options));
    until([&] { return finished(*engine, task.id).has_value(); });

    CHECK(finished(*engine, task.id)->filename == "renamed.bin");
    CHECK(contentOf(home.dir / "renamed.bin") == part(100));
    const auto requests = home.server.requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests[0].header("X-Script") == "yes");
    CHECK(requests[1].header("X-Script") == "yes");
}

TEST_CASE("No scripts run unless the process, the setting and a configuration that loaded ask for them") {
    enum class Off { Process, Setting, BrokenFile };
    const Off off = GENERATE(Off::Process, Off::Setting, Off::BrokenFile);
    Home home;
    home.config.scripts.enabled = off != Off::Setting;
    home.writeConfig();
    if (off == Off::BrokenFile) REQUIRE(writeAtomic(home.directory.configFile(), "not toml ["));
    EngineOptions options = home.options();
    options.run_scripts = off != Off::Process;

    const auto engine = Engine::start(std::move(options));
    CHECK_FALSE(read(*engine, [&](Downloads&) { return engine->hooks() != nullptr; }));
    engine->shutdown();

    CHECK_FALSE(std::filesystem::exists(home.directory.path() / "scripts"));
}

// Scripts that answer at once, except `completed`, which ends only when it is interrupted.
class StuckHooks final : public Hooks {
public:
    Answer<BeforeRequestEvent> beforeRequest(BeforeRequestEvent event, ScriptSwitches /*switches*/) override {
        co_return HookAnswer<BeforeRequestEvent>{.event = std::move(event)};
    }
    Answer<HeadersReceivedEvent> headersReceived(HeadersReceivedEvent event, ScriptSwitches /*switches*/) override {
        co_return HookAnswer<HeadersReceivedEvent>{.event = std::move(event)};
    }
    Answer<AuthRequiredEvent> authRequired(AuthRequiredEvent event, ScriptSwitches /*switches*/) override {
        co_return HookAnswer<AuthRequiredEvent>{.event = std::move(event)};
    }
    asio::awaitable<HookAnswer<CompletedEvent>> completed(CompletedEvent event, ScriptSwitches /*switches*/) override {
        // The frame owns the timer, so that it goes before the context.
        asio::steady_timer wake(co_await asio::this_coro::executor, asio::steady_timer::time_point::max());
        wake_ = &wake;
        asked = true;
        // A stop of the download does not end this wait, as it does not end a script.
        while (!interrupted_) co_await wake.async_wait(asio::as_tuple(asio::use_awaitable));
        wake_ = nullptr;
        co_return HookAnswer<CompletedEvent>{.event = std::move(event)};
    }
    void error(ErrorEvent /*event*/, ScriptSwitches /*switches*/) override {}
    void progress(ProgressEvent /*event*/, ScriptSwitches /*switches*/,
                  std::shared_ptr<std::atomic<bool>> /*queued*/) override {}
    asio::awaitable<std::expected<void, Error>> reload() override { co_return std::expected<void, Error>{}; }
    asio::awaitable<void> drain(std::chrono::milliseconds /*limit*/) override {
        ends.emplace_back("drain");
        co_return;
    }
    void interrupt() override {
        ends.emplace_back("interrupt");
        interrupted_ = true;
        if (wake_) wake_->cancel();
    }

    std::atomic<bool> asked = false;
    // What the end of the engine asked for, in its order. Read after the shutdown.
    std::vector<std::string> ends;

private:
    // Of the engine thread.
    asio::steady_timer* wake_ = nullptr;
    bool interrupted_ = false;
};

TEST_CASE("A completed handler that does not end is interrupted by the shutdown, and the download is logged") {
    Home home;
    home.server.serve("/file.bin", versioned(100));
    const auto hooks = std::make_shared<StuckHooks>();
    EngineOptions options = home.options();
    options.hooks = hooks;
    options.stop_limit = 10ms;
    const auto engine = Engine::start(std::move(options));
    const Uuid id = add(*engine, home.server.url("/file.bin"));
    until([&] { return hooks->asked.load(); });

    engine->shutdown();

    std::string log;
    for (const auto& entry : std::filesystem::directory_iterator(home.directory.logsDir())) {
        log += contentOf(entry.path());
    }
    CHECK(log.contains(id.text()));
    // For the run that was left, then for what is queued, and at last for what is left of that.
    CHECK(hooks->ends == std::vector<std::string>{"interrupt", "drain", "interrupt"});
}

TEST_CASE("An error handler that is queued when the engine ends still runs") {
    Home home;
    home.config.download.retry_count = 0;
    home.writeConfig();
    home.writeScript("error.js", "dwso.on('error', function (e) { dwso.log('failed ' + e.statusCode); });");
    Resource resource = versioned(100);
    resource.get_statuses = {404};
    home.server.serve("/file.bin", resource);
    EngineOptions options = home.options();
    options.run_scripts = true;
    const auto engine = Engine::start(std::move(options));
    const Uuid id = add(*engine, home.server.url("/file.bin"));
    until([&] { return queued(*engine, id)->status == DownloadStatus::Error; });

    engine->shutdown();

    CHECK(home.logged("[Script] error.js: failed 404"));
}

}  // namespace
}  // namespace dwso
