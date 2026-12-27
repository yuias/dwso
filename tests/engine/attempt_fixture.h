#ifndef DWSO_TESTS_ENGINE_ATTEMPT_FIXTURE_H_
#define DWSO_TESTS_ENGINE_ATTEMPT_FIXTURE_H_

#include <algorithm>
#include <asio/awaitable.hpp>
#include <asio/co_spawn.hpp>
#include <asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <latch>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/time.h"
#include "base/uuid.h"
#include "engine/attempt.h"
#include "engine/downloads.h"
#include "engine/fake_hooks.h"
#include "engine/http_thread.h"
#include "engine/proxy.h"
#include "engine/requests.h"
#include "engine/store.h"
#include "engine/worker_thread.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/proxy_sources.h"
#include "model/task.h"
#include "support/temp_dir.h"
#include "support/test_server.h"

// Downloads with their real attempt, from the test server on 127.0.0.1 into a temporary directory.

namespace dwso::testing::transfers {

using namespace std::chrono_literals;

inline const std::string kUnrelated = "unrelated existing content";

inline std::string contentOf(const std::filesystem::path& path) {
    const auto content = dwso::readFile(path);
    REQUIRE(content.has_value());
    return *content;
}

inline void writeFileAt(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << content;
}

inline std::vector<std::string> namesIn(const std::filesystem::path& directory) {
    std::vector<std::string> names;
    std::error_code missing;
    for (const auto& entry : std::filesystem::directory_iterator(directory, missing)) {
        names.push_back(pathText(entry.path().filename()));
    }
    std::ranges::sort(names);
    return names;
}

// Version 1 of a resource has the salt 0, version 2 the salt 1.
inline Resource versioned(uint64_t size, std::string_view etag, uint64_t salt = 0) {
    return {.size = size, .salt = salt, .headers = {{.name = "ETag", .value = std::string(etag)}}};
}

struct Setup {
    std::vector<DownloadTask> tasks{};
    uint32_t attempts = 1;
    uint32_t total = 3;
    std::function<void(Config&)> configure{};
    bool scripts = false;            // the attempts ask `hooks`
    bool downloads_scripts = false;  // and the downloads do
};

// The test thread is the engine thread. Folder `a` is the default one, with the directory `downloads`.
struct Fixture {
    explicit Fixture(const std::function<Setup(Fixture&)>& prepare = {})
        : directory(resolveConfigDir({.override_dir = temp.path()}).value()) {
        Setup setup = prepare ? prepare(*this) : Setup{};
        store = std::make_unique<Store>(directory, pathText(temp.path()));
        complete(store->load());
        Config wanted = defaultConfig(pathText(dir));
        wanted.folders["a"] = {.name = "default", .save_path = pathText(dir)};
        wanted.download.max_concurrent = setup.total;
        if (setup.configure) setup.configure(wanted);
        auto saved = complete(store->updateConfig([wanted](Config& config) -> std::expected<void, ConfigError> {
            config = wanted;
            return {};
        }));
        REQUIRE(saved);

        http = std::make_unique<HttpThread>(context.get_executor());
        requests = std::make_unique<Requests>(*http, ProxyRules(ProxySources{}), RequestTimeouts{});
        files = std::make_unique<WorkerThread>();
        attempts = std::make_unique<DownloadAttempts>(*requests, *files, setup.scripts ? &hooks : nullptr);
        DownloadsSettings settings{.attempts = setup.attempts,
                                   .claim_wait = 10s,
                                   .second = 1ms,
                                   .log = [this](LogLevel, std::string message) { messages.push_back(message); },
                                   .hooks = setup.downloads_scripts ? &hooks : nullptr};
        downloads = std::make_unique<Downloads>(context.get_executor(), std::move(settings), std::move(*saved),
                                                std::move(setup.tasks), *store, *attempts);
        subscription = downloads->subscribe([this](const DownloadEvent& event) { events.push_back(event); });
    }

    // A thread that is held back would not end.
    ~Fixture() { release(); }

    // A task of folder `a` for the path of the server.
    DownloadTask task(std::string_view path, std::string name = "file.bin") {
        static int number = 0;  // tasks made later are later in the line
        return {.id = Uuid::random(),
                .url = server.url(path),
                .filename = std::move(name),
                .save_path = pathText(dir),
                .folder_id = "a",
                .created_at = Timestamp{std::chrono::seconds(1'700'000'000 + ++number)}};
    }

    // One that was interrupted: it has created `name`, which holds `part`.
    DownloadTask interrupted(std::string_view path, const std::string& name, std::string_view part) {
        DownloadTask interrupted_task = task(path, name);
        interrupted_task.status = DownloadStatus::Paused;
        interrupted_task.filename_settled = true;
        interrupted_task.resume_supported = true;
        interrupted_task.downloaded = part.size();
        writeFileAt(dir / pathFromText(name), part);
        return interrupted_task;
    }

    void until(const std::function<bool()>& condition) {
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        while (!condition()) {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            if (context.stopped()) context.restart();
            context.run_one_for(50ms);
        }
    }

    template <class T>
    std::shared_ptr<std::optional<T>> spawn(asio::awaitable<T> operation) {
        auto result = std::make_shared<std::optional<T>>();
        asio::co_spawn(context, std::move(operation), [result](const std::exception_ptr& error, T value) {
            if (error) std::rethrow_exception(error);
            result->emplace(std::move(value));
        });
        return result;
    }

    template <class T>
    T complete(asio::awaitable<T> operation) {
        const auto result = spawn(std::move(operation));
        until([&] { return result->has_value(); });
        return std::move(**result);
    }

    Uuid add(std::string_view path) {
        const auto added = complete(downloads->add({.urls = {server.url(path)}, .folder_id = "a"}));
        REQUIRE(added);
        return added->added.at(0).id;
    }

    void start(Uuid id) {
        const auto started = complete(downloads->start(id));
        REQUIRE(started);
        REQUIRE(*started == StartOutcome::Started);
    }

    bool ended(Uuid id) const { return downloads->runState(id) == RunState::Idle; }

    // Starts the download and waits until it is completed; returns the record of History.
    DownloadTask succeed(Uuid id) {
        start(id);
        until([&] { return ended(id); });
        const DownloadTask* finished = downloads->historyTask(id);
        if (!finished) FAIL("the download failed: " << downloads->task(id)->error_message.value_or("no error"));
        return *finished;
    }

    // Starts the download and waits until it has failed; returns its record.
    DownloadTask fail(Uuid id) {
        start(id);
        until([&] { return ended(id); });
        REQUIRE(downloads->historyTask(id) == nullptr);
        return record(id);
    }

    DownloadTask record(Uuid id) const {
        const DownloadTask* found = downloads->task(id);
        REQUIRE(found);
        return *found;
    }

    bool logged(Uuid id, std::string_view start_of_message) const {
        const DownloadTask* found = downloads->task(id);
        return found && std::ranges::any_of(found->logs, [&](const LogEntry& entry) {
                   return entry.message.starts_with(start_of_message);
               });
    }

    std::vector<SeenRequest> gets() const {
        std::vector<SeenRequest> gets = server.requests();
        std::erase_if(gets, [](const SeenRequest& request) { return request.method != "GET"; });
        return gets;
    }

    // Holds back every file operation that is asked for from now on, until release().
    void holdFiles() {
        gate = std::make_shared<std::latch>(1);
        files->post([held = gate] { held->wait(); });
    }

    void release() {
        if (gate) std::exchange(gate, nullptr)->count_down();
    }

    TempDir temp;
    std::filesystem::path dir = temp.file(u8"downloads");
    ConfigDir directory;
    TestServer server;
    std::shared_ptr<std::latch> gate;
    std::vector<DownloadEvent> events;
    std::vector<std::string> messages;  // of the application log

    asio::io_context context;
    FakeHooks hooks;  // after the context, whose timers it has
    std::unique_ptr<Store> store;
    std::unique_ptr<HttpThread> http;
    std::unique_ptr<Requests> requests;
    std::unique_ptr<WorkerThread> files;
    std::unique_ptr<DownloadAttempts> attempts;
    std::unique_ptr<Downloads> downloads;
    Subscription subscription;
};

inline std::string part(uint64_t size, uint64_t salt = 0) { return TestServer::content(0, size, salt); }

}  // namespace dwso::testing::transfers

#endif  // DWSO_TESTS_ENGINE_ATTEMPT_FIXTURE_H_
