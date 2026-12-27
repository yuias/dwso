#ifndef DWSO_ENGINE_DOWNLOADS_H_
#define DWSO_ENGINE_DOWNLOADS_H_

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/steady_timer.hpp>
#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/error.h"
#include "base/thread_check.h"
#include "base/uuid.h"
#include "engine/host_breaker.h"
#include "engine/queue.h"
#include "engine/slots.h"
#include "engine/store.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task.h"

// The downloads of the engine: the records, the commands on them and the run of each started one.

namespace dwso {

// How an attempt ended. Neither complete nor an error: it was stopped.
struct AttemptResult {
    bool complete = false;
    std::string error{};
};

// What an attempt sees of the engine. Used on the engine thread.
class TaskAccess {
public:
    virtual ~TaskAccess() = default;
    // The record of a running download. The reference is good until the next co_await, requestSave() or progress().
    virtual DownloadTask& task(Uuid id) = 0;
    virtual const Config& config() const = 0;
    virtual bool stopping(Uuid id) const = 0;
    virtual void requestSave() = 0;
    // The size of the file so far. Before the first call of an attempt, `downloaded` of the record is what the file
    // had before the attempt, which is where the speed is counted from.
    virtual void progress(Uuid id, uint64_t downloaded) = 0;
};

class Attempts {
public:
    virtual ~Attempts() = default;
    // One attempt of the download; `access` outlives it. A stop cancels the coroutine, which is resumed all the same,
    // because it runs with throw_if_cancelled(false). The cancellation reaches only what is being waited for at that
    // moment, so `access.stopping` is asked before each further wait.
    virtual asio::awaitable<AttemptResult> run(Uuid id, TaskAccess& access) = 0;
};

enum class StartOutcome {
    Started,
    AlreadyRunning,
    Busy  // the run is being stopped, or does not end in time
};

struct Busy {
    Uuid id{};
    std::string message() const;
};

enum class RunState { Idle, Active, RetryBackoff, Stopping };

struct DownloadEvent {
    enum class Kind {
        Added,
        Started,
        Progress,
        Completed,
        Failed,
        Paused,
        Removed,
        Changed  // anything else that a user could see
    };

    Kind kind = Kind::Changed;
    Uuid id{};  // all zero when the change is not of one task
    // Of Progress. The speed is in bytes per second of this attempt, without what the file had before it.
    uint64_t downloaded = 0;
    std::optional<uint64_t> total = std::nullopt;
    double speed = 0;
    std::string error{};  // of Failed
};

// The callback is called no more once this is destroyed.
using Subscription = std::shared_ptr<const std::function<void(const DownloadEvent&)>>;

struct AddRequest {
    std::vector<std::string> urls{};
    std::string folder_id{};
    std::optional<std::string> referrer = std::nullopt;
    std::vector<Header> headers{};
    bool immediate = false;  // starts the new tasks at once
    bool expand = true;      // takes `[n-m]` in a URL as a range
};

struct AddReport {
    std::vector<AddedTask> added{};
    std::vector<SkippedUrl> skipped{};
};

// From the configuration, and fixed for the life of the engine.
struct DownloadsSettings {
    uint32_t attempts = 4;  // the retries of the configuration plus the first attempt
    uint64_t retry_delay_secs = 5;
    std::chrono::milliseconds claim_wait{2000};  // how long a command waits for a run to end; 0 means 2000
    std::chrono::milliseconds second{1000};      // the length of a second of the retry delay
    bool auto_start = false;
    // For the pausing of hosts and the speed.
    std::function<std::chrono::steady_clock::time_point()> now = [] { return std::chrono::steady_clock::now(); };
    std::function<void(LogLevel, std::string)> log{};
};

// Used on the engine thread only, on which also the events are sent.
//
// Every started download has a run, and one coroutine once the line has given it a slot. A command does not change a
// task that has a run: it asks the run to stop and waits for it, and the run does what was asked when it ends. A
// command that has waited too long answers Busy, and the stop still takes effect later.
//
// The object is destroyed when its coroutines have ended, or when their execution context is not run again; the
// context can be destroyed before or after it. The store is destroyed before the context.
class Downloads {
public:
    // The records are those of queue.json. One that is `Downloading` there was interrupted: it becomes `Paused` and is
    // listed in recovered(). Nothing is written for that alone.
    Downloads(asio::any_io_executor engine, DownloadsSettings settings, Config config, std::vector<DownloadTask> tasks,
              Store& store, Attempts& attempts);
    Downloads(const Downloads&) = delete;
    Downloads& operator=(const Downloads&) = delete;

    // One new task for each URL, with the headers and then the referrer of the request.
    asio::awaitable<std::expected<AddReport, Error>> add(AddRequest request);
    // Starts the download, as a user does: with a fresh count of retries. A task that is not there and a host that is
    // paused are errors.
    asio::awaitable<std::expected<StartOutcome, Error>> start(Uuid id);
    // Stops the run and marks the task Paused. A task that is not there is no error.
    asio::awaitable<std::expected<void, Busy>> pause(Uuid id);
    // Takes the tasks out of the queue and returns their records, in the order of the ids; nothing for one that is
    // not there. The files stay. Stops are asked for first and then waited for together.
    asio::awaitable<std::vector<std::expected<std::optional<DownloadTask>, Busy>>> remove(std::vector<Uuid> ids);
    // Puts the task into the folder. A run is stopped, and its task is Pending there.
    asio::awaitable<std::expected<void, Error>> moveToFolder(Uuid id, std::string folder_id);

    // Writes the queue; the result is that of a write that began after the call.
    asio::awaitable<std::expected<void, Error>> save();
    // The periodic work: the queue is saved if anything changed since it was last saved.
    void tick();
    // Refuses further starts, stops every run without changing its status, and waits for the runs, at most `limit`.
    // A download whose file is complete is finished as usual. The queue is not saved.
    asio::awaitable<void> shutdown(std::chrono::milliseconds limit);

    const Config& config() const;
    // Folders by key, queue order within; of one folder or of all.
    std::vector<DownloadTask> tasks(std::optional<std::string_view> folder_id = {}) const;
    // Null when there is none. Good until the next call that changes the queue or History.
    const DownloadTask* task(Uuid id) const;
    const DownloadTask* historyTask(Uuid id) const;
    std::span<const DownloadTask> history() const;
    // The tasks that were interrupted, as found when the records were taken.
    std::span<const Uuid> recovered() const;
    RunState runState(Uuid id) const;
    bool hasRuns() const;

    // The callback must not wait, and may call any command, subscribe or end a subscription. An event that a command
    // of a callback causes is delivered after the current one has reached every subscriber.
    Subscription subscribe(std::function<void(const DownloadEvent&)> callback);

private:
    enum class RunPhase { Waiting, Attempt, Backoff, Finishing };
    // In rising rank: a request replaces one of lower rank, whichever came first.
    enum class StopKind { Shutdown, Pause, Move, Remove };

    struct StopRequest {
        StopKind kind = StopKind::Shutdown;
        std::string folder_id{};  // of Move
    };

    // What the commands that stop a run wait on.
    struct RunEnd {
        bool done = false;
        std::optional<StopRequest> stopped{};  // nothing when the run ended by itself
        std::optional<DownloadTask> removed{};
        std::vector<std::weak_ptr<asio::steady_timer>> waiters{};  // cancelled when done
    };

    struct Run {
        RunPhase phase = RunPhase::Waiting;
        std::optional<StopRequest> stop{};
        // Shared with the completion handler of the coroutine, because the cancellation state of the coroutine is kept
        // in the signal, which therefore has to live as long as the coroutine does.
        std::shared_ptr<asio::cancellation_signal> cancel = std::make_shared<asio::cancellation_signal>();
        std::shared_ptr<RunEnd> end = std::make_shared<RunEnd>();
        std::string host{};                        // of the URL at the start; the verdict counts for it
        std::optional<std::string> probed_host{};  // set while this run is the trial of a paused host
        std::chrono::steady_clock::time_point attempt_started{};
        std::optional<uint64_t> attempt_offset{};  // of the file, at the first progress of the attempt
    };

    // Ends the run when the coroutine ends without having done so: by an exception, or by being destroyed.
    class RunGuard {
    public:
        RunGuard(std::weak_ptr<Downloads*> owner, Uuid id, std::shared_ptr<RunEnd> end);
        RunGuard(RunGuard&&) = default;
        RunGuard& operator=(RunGuard&&) = delete;
        ~RunGuard();
        Uuid id() const { return id_; }

    private:
        std::weak_ptr<Downloads*> owner_;
        Uuid id_;
        // Identifies the run: a later one of the same task has another. Empty after a move.
        std::shared_ptr<RunEnd> end_;
    };

    class Access final : public TaskAccess {
    public:
        explicit Access(Downloads& owner) : owner_(owner) {}
        DownloadTask& task(Uuid id) override;
        const Config& config() const override;
        bool stopping(Uuid id) const override;
        void requestSave() override;
        void progress(Uuid id, uint64_t downloaded) override;

    private:
        Downloads& owner_;
    };

    // The record of a task that has a run.
    DownloadTask& record(Uuid id);
    std::expected<StartOutcome, Error> startRun(Uuid id, bool by_user);
    // Gives these downloads, which the line has just chosen, their coroutine.
    void begin(std::span<const Uuid> granted);
    asio::awaitable<void> download(RunGuard guard);
    asio::awaitable<void> finish(Uuid id);
    // For a task that has a run. A run that waits for a slot ends at once.
    std::shared_ptr<RunEnd> requestStop(Uuid id, StopRequest request);
    void finishStopped(Uuid id);
    // Gives back the trial and the slot, and erases the run.
    void endRun(Uuid id, std::optional<StopRequest> stopped);
    asio::awaitable<void> waitFor(std::vector<std::shared_ptr<RunEnd>> ends, std::chrono::milliseconds limit);
    void pauseIdle(Uuid id);
    void moveRecord(Uuid id, const std::string& folder_id);

    std::vector<DownloadTask> snapshot() const;
    void scheduleSave();
    asio::awaitable<void> writeQueue();
    void emit(DownloadEvent event);
    void report(LogLevel level, std::string message) const;

    asio::any_io_executor engine_;
    DownloadsSettings settings_;
    Config config_;
    Store& store_;
    Attempts& attempts_;
    Access access_{*this};

    Queue queue_{};
    History history_{};
    Slots slots_;
    HostBreaker breaker_{};
    std::map<Uuid, Run> runs_{};  // a task in this map has exactly one coroutine, except while it waits for a slot
    std::vector<Uuid> recovered_{};

    std::vector<std::weak_ptr<const std::function<void(const DownloadEvent&)>>> listeners_{};
    std::deque<DownloadEvent> events_{};  // not yet delivered
    bool delivering_ = false;

    bool changed_ = false;  // since the last save began
    bool save_scheduled_ = false;
    bool closing_ = false;
    ThreadCheck thread_;
    // What is queued to run later looks here first, because this object can be gone by then. The last member, so that
    // it is destroyed first.
    std::shared_ptr<Downloads*> alive_ = std::make_shared<Downloads*>(this);
};

}  // namespace dwso

#endif  // DWSO_ENGINE_DOWNLOADS_H_
