#ifndef DWSO_TESTS_CLI_ENGINE_FIXTURE_H_
#define DWSO_TESTS_CLI_ENGINE_FIXTURE_H_

#include <algorithm>
#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "base/file.h"  // pathText
#include "base/paths.h"
#include "base/uuid.h"
#include "cli/streams.h"
#include "engine/downloads.h"
#include "engine/engine.h"
#include "log/app_log.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/queue_file.h"
#include "model/task.h"
#include "support/temp_dir.h"

// What the tests of the daemon and of the commands share: a config directory, attempts without any transfer, and what
// was written.

namespace dwso::testing {

// An attempt that completes or fails at once, or that goes on until it is stopped.
class ScriptedAttempts : public Attempts {
public:
    enum class Way { Stay, Complete, Fail };

    asio::awaitable<AttemptResult> run(Uuid id, TaskAccess& access) override {
        if (way == Way::Complete) co_return AttemptResult{.complete = true};
        if (way == Way::Fail) co_return AttemptResult{.error = "HTTP 404 Not Found"};
        asio::steady_timer wake(co_await asio::this_coro::executor, asio::steady_timer::time_point::max());
        while (!access.stopping(id)) co_await wake.async_wait(asio::as_tuple(asio::use_awaitable));
        co_return AttemptResult{};
    }

    Way way = Way::Stay;
};

// A config directory, whose folder `a` is the default one and `b` that of the name `other`, and the output of what runs
// on it. The log is verbose.
struct CliHome {
    CliHome()
        : directory(resolveConfigDir({.override_dir = temp.path()}).value()),
          log(directory.logsDir(), true, now, [this](std::string_view line) {
              const std::scoped_lock lock(log_mutex);
              log_text += line;
          }) {
        const std::string downloads = pathText(temp.path() / "downloads");
        config = defaultConfig(downloads);
        config.folders["a"] = {.name = "default", .save_path = downloads};
        config.folders["b"] = {.name = "other", .save_path = downloads};
        config.download.retry_count = 0;
    }

    // Writes config.toml, and queue.json when there are tasks.
    void write(const std::vector<DownloadTask>& tasks = {}) {
        ConfigFile file(directory.configFile(), pathText(temp.path()));
        file.load();
        REQUIRE(file.replace(config));
        if (tasks.empty()) return;
        QueueFile queue(directory.queueFile());
        REQUIRE(queue.load());
        REQUIRE(queue.save(tasks));
    }

    std::vector<DownloadTask> queue() const {
        QueueFile file(directory.queueFile());
        const auto tasks = file.load();
        REQUIRE(tasks);
        return *tasks;
    }

    EngineOptions engine() {
        return {.config_dir = directory, .default_directory = pathText(temp.path()), .attempts = attempts};
    }

    Streams streams() {
        return {.out = [this](std::string_view text) { output += text; },
                .err = [this](std::string_view text) { errors += text; }};
    }

    std::string logged() {
        const std::scoped_lock lock(log_mutex);
        return log_text;
    }

    TempDir temp;
    ConfigDir directory;
    Config config{};
    std::shared_ptr<ScriptedAttempts> attempts = std::make_shared<ScriptedAttempts>();
    std::string output;
    std::string errors;
    std::mutex log_mutex;
    std::string log_text;
    AppLog log;
};

// A pending task of the folder.
inline DownloadTask queuedTask(const std::string& folder = "a", DownloadStatus status = DownloadStatus::Pending) {
    return {.id = Uuid::random(),
            .url = "http://host.test/file.bin",
            .filename = "file.bin",
            .folder_id = folder,
            .status = status,
            .created_at = Timestamp{std::chrono::seconds(1'700'000'000)}};
}

}  // namespace dwso::testing

#endif  // DWSO_TESTS_CLI_ENGINE_FIXTURE_H_
