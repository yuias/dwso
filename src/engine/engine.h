#ifndef DWSO_ENGINE_ENGINE_H_
#define DWSO_ENGINE_ENGINE_H_

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <asio/io_context.hpp>
#include <asio/steady_timer.hpp>
#include <chrono>
#include <expected>
#include <functional>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "base/error.h"
#include "base/mutex.h"
#include "base/paths.h"
#include "base/thread_check.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/hooks.h"
#include "engine/requests.h"
#include "engine/response.h"
#include "engine/worker_thread.h"
#include "model/config.h"
#include "model/proxy_sources.h"
#include "model/task.h"

// The engine of the downloads: a thread of its own that owns them, the threads for HTTP, for the files of downloads and
// for the files of the config directory, and the ways in from other threads.

namespace dwso {

struct EngineOptions {
    ConfigDir config_dir;
    std::string default_directory{};  // of a configuration that names none
    ProxySources proxy{};
    // Of the daemon: starts the pending tasks of the folders that start by themselves, and the interrupted ones in
    // them.
    bool auto_start = false;
    // Of a process that downloads: the scripts of the configuration run, unless it did not load or has them off.
    bool run_scripts = false;
    std::function<void(LogLevel, std::string)> log{};  // called on any thread of the engine
    std::chrono::milliseconds second{1000};            // the length of a second of the retry delay
    std::chrono::milliseconds save_period{30000};      // of the periodic save and auto start
    std::chrono::milliseconds stall_timeout{300000};   // a server that sends nothing for this long ends the attempt
    std::chrono::milliseconds stop_limit{5000};        // of each of the two waits of the shutdown
    // Called on the engine thread for each event of the downloads. It misses none, also not those of the downloads that
    // the start itself begins.
    std::function<void(const Downloads&, const DownloadEvent&)> on_event{};
    // For tests: in place of the downloading over HTTP.
    std::shared_ptr<Attempts> attempts{};
    // For tests: in place of the scripts. The options hold them until the engine is destroyed.
    std::shared_ptr<Hooks> hooks{};
    // For tests: called on the Store thread before each write of queue.json.
    std::function<void(std::span<const DownloadTask>)> on_queue_write{};
};

// What the start found. A file with an error is not overwritten; refusing commands then is the task of the host.
struct LoadReport {
    // The engine runs with the defaults, and leaves every download in its folder.
    std::optional<std::string> config_error = std::nullopt;
    std::optional<std::string> config_save_error = std::nullopt;
    std::optional<std::string> queue_error = std::nullopt;  // the engine runs with an empty queue
    std::vector<Uuid> recovered{};                          // the interrupted tasks, Paused now
};

// The limits of the requests of an engine. A time of years or more, as a file edited by hand can have, stays within
// what the clocks hold.
RequestTimeouts requestTimeouts(const Network& network, std::chrono::milliseconds stall);

// An exception that leaves a coroutine on the engine thread ends the program.
class Engine {
public:
    // Loads both files, then returns.
    static std::unique_ptr<Engine> start(EngineOptions options);
    ~Engine();  // shutdown()
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    const LoadReport& loadReport() const { return report_; }
    // Of the engine thread; good until shutdown(). Coroutines on it may use downloads(), and whoever starts one ends it
    // before shutdown().
    asio::any_io_executor executor() const { return executor_; }
    // On the engine thread only.
    Downloads& downloads();
    // The scripts; null when none run. On the engine thread only, and good until shutdown().
    Hooks* hooks() const;
    // The thread for the files of downloads, on which a host also runs what may wait for a disk. On the engine thread
    // only, and good until shutdown().
    WorkerThread& files() const;
    // The HEAD that a download of this record would send, and what the server says to it: any status is a result, and a
    // failure to ask is an error. No script runs, and the record is not queued. On the engine thread only; the
    // cancellation of the awaiting coroutine ends the request.
    asio::awaitable<std::expected<ServerInfo, Error>> preview(DownloadTask as_if);
    // From any thread, and without waiting: runs the command on the engine thread. False once a shutdown has begun; the
    // command is never called then. An accepted command has begun before the shutdown does, and nothing of it runs
    // after the shutdown. One that still waits at the end is destroyed, with what it has captured, so a result has to
    // be delivered by something that tells when it is destroyed, as std::promise does.
    bool run(std::function<asio::awaitable<void>(Downloads&)> command);
    // From any thread but the engine thread. Stops the runs, saves the queue, lets the queued scripts run and ends all
    // threads; a script that takes too long is interrupted. A second call returns when the first has ended. It does not
    // return while a disk does not answer.
    void shutdown();
    // Why the last save of the queue failed; valid after shutdown(). Nothing also for a queue.json that did not load,
    // which is not written.
    const std::optional<std::string>& saveError() const { return save_error_; }

private:
    explicit Engine(EngineOptions options) : options_(std::move(options)) {}

    // These run on the engine thread.
    void serve();
    asio::awaitable<void> tickPeriodically();
    asio::awaitable<void> stop();

    const EngineOptions options_;
    LoadReport report_{};                                   // written before start() returns
    std::optional<std::string> save_error_ = std::nullopt;  // written before the engine thread ends
    std::unique_ptr<asio::io_context> context_ = std::make_unique<asio::io_context>(1);
    const asio::any_io_executor executor_ = context_->get_executor();
    std::latch ready_{1};

    // Used on the engine thread only.
    Downloads* downloads_ = nullptr;
    Hooks* hooks_ = nullptr;
    WorkerThread* files_ = nullptr;
    Requests* requests_ = nullptr;
    asio::steady_timer* period_ = nullptr;
    bool stopping_ = false;
    ThreadCheck engine_thread_;

    Mutex mutex_;
    bool closing_ DWSO_GUARDED_BY(mutex_) = false;
    std::mutex shutdown_mutex_;  // held for a whole shutdown, so that a second call waits for the first
    std::thread thread_;
};

}  // namespace dwso

#endif  // DWSO_ENGINE_ENGINE_H_
