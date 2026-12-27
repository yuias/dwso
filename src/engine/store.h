#ifndef DWSO_ENGINE_STORE_H_
#define DWSO_ENGINE_STORE_H_

#include <asio/awaitable.hpp>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "base/error.h"
#include "base/paths.h"
#include "base/thread_check.h"
#include "base/time.h"
#include "engine/worker_thread.h"
#include "model/config.h"
#include "model/task.h"

// The files of the config directory: queue.json, config.toml and the completion log. They are read and written on the
// Store thread only, one job after the other, so that there are never two writers.

namespace dwso {

// What load() has read, with the causes of what it could not.
struct LoadedFiles {
    Config config{};  // the defaults when the file cannot be used
    std::optional<std::string> config_error = std::nullopt;
    std::optional<std::string> config_save_error = std::nullopt;  // of the folder `default` that was added
    std::vector<DownloadTask> tasks{};                            // none when the queue did not load
    std::optional<std::string> queue_error = std::nullopt;
};

// What reloadConfig() has read.
struct ReloadedConfig {
    Config config{};
    std::optional<std::string> save_error = std::nullopt;  // of the folder `default` that was added
};

struct ConfigError {
    enum class Kind {
        Refused,   // by the change itself
        Invalid,   // the changed configuration does not pass validateConfig
        NotFound,  // by the change: what it names is not there
        NotSaved,
        Busy  // of a reload: a download has a run
    };

    Kind kind = Kind::Refused;
    std::string message{};
};

// Used on the engine thread. The awaitable methods resume there.
//
// The coroutines that use it have to be ended, or their execution context destroyed, only after this object: see
// WorkerThread. The destructor writes a queue that was given to saveQueue and not written yet.
class Store {
public:
    // `on_queue_write` is called on the Store thread with the records, before each write of queue.json.
    Store(const ConfigDir& directory, std::string default_directory,
          std::function<void(std::span<const DownloadTask>)> on_queue_write = {});
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    // Once, before the other calls: a file that was not read is never written.
    asio::awaitable<LoadedFiles> load();

    // Writes these records, in this order, as queue.json. While a write runs, further calls become one more write,
    // with the records of the last of them; each of them gets its result.
    asio::awaitable<std::expected<void, Error>> saveQueue(std::vector<DownloadTask> tasks);

    // One line in the completion log of the local date on which the task completed, so that an entry lies in the file
    // of its own day. Today's for a task without that time.
    asio::awaitable<std::expected<void, Error>> appendCompleted(DownloadTask task);

    // Applies `change` to the last saved configuration, validates and saves it, and returns it. After an error,
    // configuration and file are as they were. `change` runs on the Store thread, so it owns what it uses.
    asio::awaitable<std::expected<Config, ConfigError>> updateConfig(
            std::function<std::expected<void, ConfigError>(Config&)> change);

    // Reads config.toml again, as ConfigFile::reload does; the changes that follow are made to what it has read. After
    // an error, the configuration is as it was.
    asio::awaitable<std::expected<ReloadedConfig, ConfigError>> reloadConfig();

private:
    struct Files;
    struct Save;
    struct Saves;

    asio::awaitable<void> write(std::shared_ptr<Saves> saves);

    std::shared_ptr<Files> files_;  // used on the Store thread
    std::shared_ptr<Saves> saves_;  // used on the engine thread
    std::optional<WorkerThread> thread_;
    ThreadCheck owner_;
};

}  // namespace dwso

#endif  // DWSO_ENGINE_STORE_H_
