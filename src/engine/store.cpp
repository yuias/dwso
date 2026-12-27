#include "engine/store.h"

#include <asio/any_io_executor.hpp>
#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "base/paths.h"
#include "base/thread_check.h"
#include "base/time.h"
#include "model/completion_log.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/queue_file.h"
#include "model/task.h"

namespace dwso {

// What the Store thread works with. It is made on the engine thread and belongs to the Store thread afterwards.
struct Store::Files {
    Files(const ConfigDir& directory, std::string default_directory,
          std::function<void(std::span<const DownloadTask>)> on_write)
        : logs(directory.logsDir()),
          queue(directory.queueFile()),
          config_file(directory.configFile(), std::move(default_directory)),
          on_queue_write(std::move(on_write)) {}

    LoadedFiles load() {
        owner.check();
        LoadedFiles loaded{.config = config_file.load(),
                           .config_error = config_file.error(),
                           .config_save_error = config_file.saveError()};
        config = loaded.config;
        if (auto tasks = queue.load()) {
            loaded.tasks = std::move(*tasks);
        } else {
            loaded.queue_error = tasks.error().message;
        }
        return loaded;
    }

    std::expected<void, Error> saveQueue(std::span<const DownloadTask> tasks) {
        owner.check();
        if (on_queue_write) on_queue_write(tasks);
        return queue.save(tasks);
    }

    std::expected<void, Error> appendCompleted(const DownloadTask& task) const {
        owner.check();
        if (const auto made = createDirectories(logs); !made) {
            return std::unexpected(Error{std::format("create {}: {}", pathText(logs), made.error().message)});
        }
        const std::chrono::sys_days date(localDate(task.completed_at.value_or(now())));
        const std::string name = std::format("completed-{:%Y%m%d}.jsonl", date);
        return appendLine(logs / name, encodeCompleted(completedEntry(task)));
    }

    std::expected<Config, ConfigError> update(const std::function<std::expected<void, ConfigError>(Config&)>& change) {
        owner.check();
        Config next = config;
        if (const auto changed = change(next); !changed) return std::unexpected(changed.error());
        if (const auto problems = validateConfig(next); !problems.empty()) {
            std::string message;
            for (const std::string& problem : problems) {
                if (!message.empty()) message += ", ";
                message += problem;
            }
            return std::unexpected(ConfigError{ConfigError::Kind::Invalid, std::move(message)});
        }
        if (const auto saved = config_file.save(next); !saved) {
            return std::unexpected(ConfigError{ConfigError::Kind::NotSaved, saved.error().message});
        }
        config = std::move(next);
        return config;
    }

    std::expected<ReloadedConfig, ConfigError> reload() {
        owner.check();
        auto read = config_file.reload();
        if (!read) return std::unexpected(ConfigError{ConfigError::Kind::Refused, std::move(read.error().message)});
        config = std::move(*read);
        return ReloadedConfig{.config = config, .save_error = config_file.saveError()};
    }

    const std::filesystem::path logs;
    QueueFile queue;
    ConfigFile config_file;
    Config config{};  // as last loaded or saved
    const std::function<void(std::span<const DownloadTask>)> on_queue_write;
    ThreadCheck owner;
};

// One write of queue.json and those who wait for it.
struct Store::Save {
    explicit Save(const asio::any_io_executor& engine) : done(engine, asio::steady_timer::time_point::max()) {}

    std::vector<DownloadTask> tasks{};
    std::optional<std::expected<void, Error>> result{};
    asio::steady_timer done;  // never expires; cancelled when the result is there
};

struct Store::Saves {
    std::shared_ptr<Save> next{};  // requested, and not begun
    bool writing = false;          // whether write() runs
    bool closed = false;           // the Store is gone
};

Store::Store(const ConfigDir& directory, std::string default_directory,
             std::function<void(std::span<const DownloadTask>)> on_queue_write)
    : files_(std::make_shared<Files>(directory, std::move(default_directory), std::move(on_queue_write))),
      saves_(std::make_shared<Saves>()),
      thread_(std::in_place) {
    // The first job, so that what follows runs with the thread that the files belong to.
    thread_->post([files = files_] { files->owner.bind(); });
}

Store::~Store() {
    owner_.check();
    saves_->closed = true;
    const std::shared_ptr<Save> pending = std::exchange(saves_->next, nullptr);
    if (pending) thread_->post([files = files_, pending] { pending->result = files->saveQueue(pending->tasks); });
    thread_.reset();  // finishes the queued jobs, so that the result of `pending` is there afterwards
    if (pending) pending->done.cancel();
}

asio::awaitable<LoadedFiles> Store::load() {
    owner_.check();
    co_return co_await thread_->run([files = files_] { return files->load(); });
}

asio::awaitable<std::expected<void, Error>> Store::saveQueue(std::vector<DownloadTask> tasks) {
    owner_.check();
    const asio::any_io_executor engine = co_await asio::this_coro::executor;
    const std::shared_ptr<Saves> saves = saves_;
    if (!saves->next) saves->next = std::make_shared<Save>(engine);
    const std::shared_ptr<Save> save = saves->next;
    save->tasks = std::move(tasks);
    // A coroutine of its own, so that the write does not depend on any of those who asked for it.
    if (!saves->writing) {
        saves->writing = true;
        asio::co_spawn(engine, write(saves), asio::detached);
    }
    while (!save->result) co_await save->done.async_wait(asio::as_tuple(asio::use_awaitable));
    co_return *save->result;
}

asio::awaitable<void> Store::write(std::shared_ptr<Saves> saves) {
    owner_.check();
    // `closed` is looked at first: this object is not there any more when it is set.
    while (!saves->closed && saves->next) {
        const std::shared_ptr<Save> save = std::exchange(saves->next, nullptr);
        save->result = co_await thread_->run(
                [files = files_, tasks = std::move(save->tasks)] { return files->saveQueue(tasks); });
        save->done.cancel();
    }
    saves->writing = false;
}

asio::awaitable<std::expected<void, Error>> Store::appendCompleted(DownloadTask task) {
    owner_.check();
    co_return co_await thread_->run(
            [files = files_, record = std::move(task)] { return files->appendCompleted(record); });
}

asio::awaitable<std::expected<Config, ConfigError>> Store::updateConfig(
        std::function<std::expected<void, ConfigError>(Config&)> change) {
    owner_.check();
    co_return co_await thread_->run([files = files_, edit = std::move(change)] { return files->update(edit); });
}

asio::awaitable<std::expected<ReloadedConfig, ConfigError>> Store::reloadConfig() {
    owner_.check();
    co_return co_await thread_->run([files = files_] { return files->reload(); });
}

}  // namespace dwso
