#include "engine/store.h"

#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
#include <latch>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/time.h"
#include "base/uuid.h"
#include "model/completion_log.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/queue_file.h"
#include "model/task.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

using testing::readFile;
using testing::TempDir;
using namespace std::chrono_literals;

using Saved = std::expected<void, Error>;
using Updated = std::expected<Config, ConfigError>;

void writeFile(const std::filesystem::path& path, std::string_view bytes) {
    std::ofstream(path, std::ios::binary) << bytes;
}

ConfigDir configDir(const std::filesystem::path& path) { return resolveConfigDir({.override_dir = path}).value(); }

DownloadTask task(std::string url = "https://example.com/file.zip") {
    return {.id = Uuid::random(), .url = std::move(url), .filename = "file.zip", .folder_id = "f"};
}

std::vector<std::string> urlsInQueueFile(const ConfigDir& directory) {
    std::vector<std::string> urls;
    for (const DownloadTask& each : QueueFile(directory.queueFile()).load().value()) urls.push_back(each.url);
    return urls;
}

std::function<std::expected<void, ConfigError>(Config&)> setRetryCount(uint32_t count) {
    return [count](Config& config) -> std::expected<void, ConfigError> {
        config.download.retry_count = count;
        return {};
    };
}

// The test thread is the engine thread.
struct Engine {
    explicit Engine(ConfigDir config, std::function<void(std::span<const DownloadTask>)> on_write = {})
        : directory(std::move(config)), store(std::in_place, directory, "downloads", std::move(on_write)) {}

    // Awaits the operation and keeps its result.
    template <class T>
    void start(asio::awaitable<T> operation, std::optional<T>& result) {
        asio::co_spawn(context, keep(std::move(operation), result), asio::detached);
    }
    template <class T>
    static asio::awaitable<void> keep(asio::awaitable<T> operation, std::optional<T>& result) {
        result = co_await std::move(operation);
    }

    void run() {
        context.run_for(10s);
        REQUIRE(context.stopped());
        context.restart();
    }

    template <class T>
    T complete(asio::awaitable<T> operation) {
        std::optional<T> result;
        start(std::move(operation), result);
        run();
        REQUIRE(result.has_value());
        return std::move(*result);
    }

    LoadedFiles load() { return complete(store->load()); }
    Saved save(std::vector<DownloadTask> tasks) { return complete(store->saveQueue(std::move(tasks))); }

    ConfigDir directory;
    asio::io_context context;
    std::optional<Store> store;
};

TEST_CASE("Without files the defaults are loaded, with a folder named default, and no tasks") {
    const TempDir temp;
    Engine engine(configDir(temp.path()));

    const LoadedFiles loaded = engine.load();

    CHECK(loaded.config.download.default_directory == "downloads");
    REQUIRE(loaded.config.folders.size() == 1);
    CHECK(loaded.config.folders.begin()->second.name == "default");
    CHECK_FALSE(loaded.config_error);
    CHECK_FALSE(loaded.config_save_error);
    CHECK(loaded.tasks.empty());
    CHECK_FALSE(loaded.queue_error);
    CHECK(std::filesystem::exists(engine.directory.configFile()));
    CHECK_FALSE(std::filesystem::exists(engine.directory.queueFile()));
}

TEST_CASE("The saved queue and configuration are loaded") {
    const TempDir temp;
    const ConfigDir directory = configDir(temp.path());
    const std::vector<DownloadTask> tasks{task("http://h/1"), task("http://h/2")};
    {
        Engine engine(directory);
        engine.load();
        REQUIRE(engine.save(tasks));
        REQUIRE(engine.complete(engine.store->updateConfig(setRetryCount(9))));
    }
    Engine engine(directory);

    const LoadedFiles loaded = engine.load();

    CHECK(loaded.tasks == tasks);
    CHECK(loaded.config.download.retry_count == 9);
}

TEST_CASE("Saves that are asked for while one runs become one more, with the last records") {
    const TempDir temp;
    std::latch entered(1);
    std::latch release(1);
    std::vector<size_t> writes;  // of the Store thread, read when its jobs are done
    Engine engine(configDir(temp.path()), [&](std::span<const DownloadTask> tasks) {
        writes.push_back(tasks.size());
        if (writes.size() == 1) {
            entered.count_down();
            release.wait();
        }
    });
    engine.load();
    std::vector<std::optional<Saved>> results(11);
    std::vector<DownloadTask> tasks{task("http://h/0")};

    engine.start(engine.store->saveQueue(tasks), results[0]);
    engine.context.poll();
    entered.wait();
    for (size_t i = 1; i < results.size(); ++i) {
        tasks.push_back(task("http://h/" + std::to_string(i)));
        engine.start(engine.store->saveQueue(tasks), results[i]);
    }
    engine.context.poll();
    for (const auto& result : results) CHECK_FALSE(result.has_value());
    release.count_down();
    engine.run();

    for (const auto& result : results) {
        REQUIRE(result.has_value());
        CHECK(result->has_value());
    }
    CHECK(writes == std::vector<size_t>{1, 11});
    CHECK(urlsInQueueFile(engine.directory).size() == 11);
    CHECK(urlsInQueueFile(engine.directory).back() == "http://h/10");

    // A later one is written again.
    REQUIRE(engine.save({}));
    CHECK(writes == std::vector<size_t>{1, 11, 0});
}

TEST_CASE("A queue that did not load is never written") {
    const TempDir temp;
    const ConfigDir directory = configDir(temp.path());
    writeFile(directory.queueFile(), "not a queue");
    Engine engine(directory);

    const LoadedFiles loaded = engine.load();
    const Saved saved = engine.save({task()});

    REQUIRE(loaded.queue_error);
    CHECK(loaded.tasks.empty());
    REQUIRE_FALSE(saved);
    CHECK(saved.error().message.contains("failed to load"));
    CHECK(readFile(directory.queueFile()) == "not a queue");
}

TEST_CASE("Nothing is written before the files are loaded") {
    const TempDir temp;
    Engine engine(configDir(temp.path()));

    CHECK_FALSE(engine.save({task()}));
    const Updated updated = engine.complete(engine.store->updateConfig(setRetryCount(1)));

    REQUIRE_FALSE(updated);
    CHECK(updated.error().kind == ConfigError::Kind::NotSaved);
    CHECK_FALSE(std::filesystem::exists(engine.directory.queueFile()));
    CHECK_FALSE(std::filesystem::exists(engine.directory.configFile()));
}

TEST_CASE("A save that is not begun is written when the store is destroyed") {
    const TempDir temp;
    std::latch entered(1);
    std::latch release(1);
    int writes = 0;
    Engine engine(configDir(temp.path()), [&](std::span<const DownloadTask>) {
        if (++writes == 1) {
            entered.count_down();
            release.wait();
        }
    });
    engine.load();
    std::optional<Saved> first;
    std::optional<Saved> second;
    engine.start(engine.store->saveQueue({task("http://h/first")}), first);
    engine.context.poll();
    entered.wait();
    engine.start(engine.store->saveQueue({task("http://h/second")}), second);
    engine.context.poll();

    release.count_down();
    engine.store.reset();

    CHECK(writes == 2);
    CHECK(urlsInQueueFile(engine.directory) == std::vector<std::string>{"http://h/second"});
    engine.run();
    REQUIRE(first.has_value());
    CHECK(first->has_value());
    REQUIRE(second.has_value());
    CHECK(second->has_value());
}

TEST_CASE("A store that is destroyed with its context leaves no coroutine behind") {
    const TempDir temp;
    const auto captured = std::make_shared<int>(0);
    {
        Engine engine(configDir(temp.path()));
        engine.load();
        asio::co_spawn(
                engine.context,
                [&store = *engine.store, held = captured]() -> asio::awaitable<void> {
                    static_cast<void>(co_await store.saveQueue({task()}));
                },
                asio::detached);
        engine.context.poll_one();
        engine.store.reset();
    }
    CHECK(captured.use_count() == 1);
}

TEST_CASE("Completed downloads are appended to the log of the local date on which they completed") {
    const TempDir temp;
    Engine engine(configDir(temp.path()));
    // The moment at which the 5th of March begins here, in whatever zone the machine is.
    const Timestamp utc_midnight = parseTimestamp("2026-03-05T00:00:00Z").value();
    const Timestamp midnight = utc_midnight - localOffset(utc_midnight);
    DownloadTask before = task();
    before.status = DownloadStatus::Completed;
    before.size = 1'024'000;
    before.started_at = midnight - std::chrono::minutes(5);
    before.completed_at = midnight - std::chrono::seconds(1);
    DownloadTask after = before;
    after.completed_at = midnight + std::chrono::seconds(1);
    const auto append = [&](const DownloadTask& each) { return engine.complete(engine.store->appendCompleted(each)); };

    REQUIRE(append(before));
    REQUIRE(append(before));
    REQUIRE(append(after));

    const std::string first = readFile(engine.directory.logsDir() / "completed-20260304.jsonl");
    const std::string second = readFile(engine.directory.logsDir() / "completed-20260305.jsonl");
    const std::string line = encodeCompleted(completedEntry(before)) + "\n";
    CHECK(first == line + line);
    CHECK(second == encodeCompleted(completedEntry(after)) + "\n");
    // The times in an entry stay in UTC.
    CHECK(decodeCompleted(line.substr(0, line.size() - 1))->completed_at == before.completed_at);
    CHECK(line.contains(formatTimestamp(*before.completed_at)));
    CHECK(decodeCompleted(line.substr(0, line.size() - 1))->duration_secs == 299.0);
}

TEST_CASE("A log that cannot be written is an error") {
    const TempDir temp;
    Engine engine(configDir(temp.path()));
    writeFile(engine.directory.logsDir(), "in the way");

    const Saved appended = engine.complete(engine.store->appendCompleted(task()));

    REQUIRE_FALSE(appended);
    CHECK(appended.error().message.starts_with("create "));
}

TEST_CASE("Of two changes of the configuration at once both are in the file") {
    const TempDir temp;
    Engine engine(configDir(temp.path()));
    engine.load();
    std::optional<Updated> first;
    std::optional<Updated> second;

    engine.start(engine.store->updateConfig(setRetryCount(7)), first);
    engine.start(engine.store->updateConfig([](Config& config) -> std::expected<void, ConfigError> {
        config.download.retry_delay_secs = 11;
        return {};
    }),
                 second);
    engine.run();

    REQUIRE(first.has_value());
    REQUIRE(first->has_value());
    CHECK((*first)->download.retry_count == 7);
    CHECK((*first)->download.retry_delay_secs == 5);
    REQUIRE(second.has_value());
    REQUIRE(second->has_value());
    CHECK((*second)->download.retry_count == 7);
    CHECK((*second)->download.retry_delay_secs == 11);
    const Config saved = ConfigFile(engine.directory.configFile(), "downloads").load();
    CHECK(saved == **second);
}

TEST_CASE("A refused, an invalid and an unsaved change leave configuration and file as they were") {
    const TempDir temp;
    Engine engine(configDir(temp.path()));
    const Config before = engine.load().config;
    const std::string file = readFile(engine.directory.configFile());

    const Updated refused =
            engine.complete(engine.store->updateConfig([](Config& config) -> std::expected<void, ConfigError> {
                config.download.retry_count = 99;
                return std::unexpected(ConfigError{.message = "no such key"});
            }));
    REQUIRE_FALSE(refused);
    CHECK(refused.error().kind == ConfigError::Kind::Refused);
    CHECK(refused.error().message == "no such key");

    const Updated invalid =
            engine.complete(engine.store->updateConfig([](Config& config) -> std::expected<void, ConfigError> {
                config.download.retry_count = 99;
                config.scripts.heap_limit_factor = 0.5;
                return {};
            }));
    REQUIRE_FALSE(invalid);
    CHECK(invalid.error().kind == ConfigError::Kind::Invalid);
    CHECK_FALSE(invalid.error().message.empty());
    CHECK(readFile(engine.directory.configFile()) == file);

    // A directory in the place of the file cannot be replaced.
    std::filesystem::remove(engine.directory.configFile());
    std::filesystem::create_directory(engine.directory.configFile());
    const Updated unsaved = engine.complete(engine.store->updateConfig(setRetryCount(99)));
    REQUIRE_FALSE(unsaved);
    CHECK(unsaved.error().kind == ConfigError::Kind::NotSaved);
    CHECK_FALSE(unsaved.error().message.empty());

    std::filesystem::remove(engine.directory.configFile());
    const Updated unchanged =
            engine.complete(engine.store->updateConfig([](Config&) -> std::expected<void, ConfigError> { return {}; }));
    REQUIRE(unchanged);
    CHECK(*unchanged == before);
}

TEST_CASE("A configuration that did not load is not replaced by a change") {
    const TempDir temp;
    const ConfigDir directory = configDir(temp.path());
    writeFile(directory.configFile(), "[download\n");
    Engine engine(directory);

    const LoadedFiles loaded = engine.load();
    const Updated updated = engine.complete(engine.store->updateConfig(setRetryCount(1)));

    REQUIRE(loaded.config_error);
    REQUIRE_FALSE(updated);
    CHECK(updated.error().kind == ConfigError::Kind::NotSaved);
    CHECK(readFile(directory.configFile()) == "[download\n");
}

TEST_CASE("A change after a reload is made to what the reload has read") {
    const TempDir temp;
    Engine engine(configDir(temp.path()));
    engine.load();
    writeFile(engine.directory.configFile(), "[download]\nretry_delay_secs = 9\n[folders.a]\nname = \"default\"\n");

    const auto reloaded = engine.complete(engine.store->reloadConfig());
    const Updated updated = engine.complete(engine.store->updateConfig(setRetryCount(7)));

    REQUIRE(reloaded);
    CHECK(reloaded->config.download.retry_delay_secs == 9);
    REQUIRE(updated);
    CHECK(updated->download.retry_delay_secs == 9);
    CHECK(updated->download.retry_count == 7);
}

TEST_CASE("The files are written in a config directory with a long path") {
    const TempDir temp;
    std::filesystem::path path = temp.path();
    for (int i = 0; i < 6; ++i) path /= std::u8string(30, u8'a') + u8"-設定フォルダーの長い名前";
    Engine engine(configDir(path));

    const LoadedFiles loaded = engine.load();
    CHECK_FALSE(loaded.config_error);
    CHECK_FALSE(loaded.config_save_error);
    CHECK(engine.save({task()}));
    CHECK(engine.complete(engine.store->appendCompleted(task())));
    CHECK(engine.complete(engine.store->updateConfig(setRetryCount(2))));
    CHECK(fileSize(engine.directory.queueFile()));

    // TempDir does not remove names of this length.
    std::filesystem::remove_all(std::filesystem::path(LR"(\\?\)" + temp.path().native()));
}

}  // namespace
}  // namespace dwso
