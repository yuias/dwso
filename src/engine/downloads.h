#ifndef DWSO_ENGINE_DOWNLOADS_H_
#define DWSO_ENGINE_DOWNLOADS_H_

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/steady_timer.hpp>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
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
#include "engine/hooks.h"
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
    // Of an answer that was refused. None when no answer made the attempt fail.
    std::optional<long> status = std::nullopt;
};

// What an attempt sees of the engine. Used on the engine thread.
class TaskAccess {
public:
    virtual ~TaskAccess() = default;
    // The record of a running download. The reference is good until the next co_await, requestSave() or progress().
    virtual DownloadTask& task(Uuid id) = 0;
    virtual const Config& config() const = 0;
    virtual bool stopping(Uuid id) const = 0;
    // The names that the records of other downloads have taken in this directory. Such a name is not free although
    // its file may be missing, and a file of such a name belongs to that download.
    virtual std::vector<std::string> reservedNames(Uuid id, const std::filesystem::path& directory) const = 0;
    virtual void requestSave() = 0;
    // The size of the file so far. Before the first call of an attempt, `downloaded` of the record is what the file
    // had before the attempt, which is where the speed is counted from.
    virtual void progress(Uuid id, uint64_t downloaded) = 0;
    // A line of the application log.
    virtual void report(LogLevel level, std::string message) = 0;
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

// The tasks that startAll starts: those of the folder, or of all, that have one of the statuses. A Completed or
// Deleted task is never started by it.
struct StartFilter {
    std::optional<std::string> folder_id = std::nullopt;
    std::vector<DownloadStatus> statuses{};
};

struct BatchCounts {
    size_t done = 0;
    size_t refused = 0;  // starts that gave an error
    size_t busy = 0;
};

struct EditError {
    enum class Kind { NotFound, Busy, AlreadyStarted, InvalidName, InvalidStatus };

    Kind kind = Kind::NotFound;
    std::string message{};
};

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
    bool may_start = true;   // false: nothing is started, also not what the folder or `immediate` asks for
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
    // False: config.toml did not load and the configuration stands in for it, so it does not say which folders there
    // are. Every record stays in its folder then, until a reload reads the file.
    bool folders_known = true;
    // For the pausing of hosts and the speed.
    std::function<std::chrono::steady_clock::time_point()> now = [] { return std::chrono::steady_clock::now(); };
    std::function<void(LogLevel, std::string)> log{};
    // The scripts; null when none run. It outlives the object and its coroutines.
    Hooks* hooks = nullptr;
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
    // listed in recovered(). One of a folder that the configuration does not have goes to the default one. Nothing is
    // written for that alone.
    Downloads(asio::any_io_executor engine, DownloadsSettings settings, Config config, std::vector<DownloadTask> tasks,
              Store& store, Attempts& attempts);
    Downloads(const Downloads&) = delete;
    Downloads& operator=(const Downloads&) = delete;

    // One new task for each URL, with the defaults of the folder and then the headers and the referrer of the request.
    // The folder is given by key or name; none is the folder `default`, else the first by name. It is started when the
    // request or its folder asks for it. An unknown folder is an error, and nothing is added then.
    asio::awaitable<std::expected<AddReport, Error>> add(AddRequest request);
    // Puts a record back, as an undo does: like add, with the duplicates of the folder and its auto start, but the task
    // stays as it was. It cannot be running: Downloading becomes Paused, and Completed or Deleted becomes Pending. A
    // task of a folder that is gone goes to the default one. The part is forgotten when it cannot be taken up.
    asio::awaitable<AddReport> addTask(DownloadTask task);
    // Starts the tasks of the filter as a user does, in the order in which they would stand in the line.
    asio::awaitable<BatchCounts> startAll(StartFilter filter);
    // Starts the download, as a user does: with a fresh count of retries. A task that is not there and a host that is
    // paused are errors.
    asio::awaitable<std::expected<StartOutcome, Error>> start(Uuid id);
    // Stops the run and marks the task Paused. A task that is not there is no error.
    asio::awaitable<std::expected<void, Busy>> pause(Uuid id);
    // Pauses those that have a run, asking all of them to stop before waiting. False for one that had none, or that
    // finished instead.
    asio::awaitable<std::vector<std::expected<bool, Busy>>> pauseRunning(std::vector<Uuid> ids);
    // pauseRunning of every run of the folder, or of all, except those that are finishing.
    asio::awaitable<BatchCounts> pauseAll(std::optional<std::string> folder_id);
    // Takes the tasks out of the queue and returns their records, in the order of the ids; nothing for one that is
    // not there. The files stay. Stops are asked for first and then waited for together. A task that is answered Busy
    // is taken out when its run ends, and then goes to History as Deleted, because no caller gets its record.
    asio::awaitable<std::vector<std::expected<std::optional<DownloadTask>, Busy>>> remove(std::vector<Uuid> ids);
    // Puts the task into the folder. A run is stopped, and its task is Pending there.
    asio::awaitable<std::expected<void, Error>> moveToFolder(Uuid id, std::string folder_id);
    // These change the place within the folder, and with it the place in the line.
    std::expected<void, Error> moveToTop(Uuid id);
    std::expected<void, Error> moveToBottom(Uuid id);
    std::expected<void, Error> moveBefore(Uuid id, Uuid before);
    // The priority is stored and has no effect.
    std::expected<void, Error> setPriority(Uuid id, int32_t priority);
    // The edits are refused while the task has a run; they never wait. The first returns the record as it is then.
    std::expected<DownloadTask, EditError> editHeaders(Uuid id, const HeaderEdit& edit);
    std::expected<void, EditError> setSavePath(Uuid id, std::string path);
    std::expected<void, EditError> setUserFilename(Uuid id, std::string_view name);
    // Does nothing when History has a record of this task.
    void addToHistory(DownloadTask task);
    std::optional<DownloadTask> removeFromHistory(Uuid id);
    void clearHistory();
    // `change` runs on the Store thread, so it owns what it uses and touches nothing of the engine.
    asio::awaitable<std::expected<void, ConfigError>> updateConfig(
            std::function<std::expected<void, ConfigError>(Config&)> change);

    // Reads config.toml again and makes it current, as updateConfig does with a changed one, and moves the records of
    // the folders that the file does not have to the default one. Busy while a download has a run. A file that cannot
    // be used changes nothing.
    asio::awaitable<std::expected<void, ConfigError>> reloadConfig();

    // Writes the queue; the result is that of a write that began after the call.
    asio::awaitable<std::expected<void, Error>> save();
    // Why the write that ended last failed; nothing when it succeeded.
    const std::optional<std::string>& saveError() const;
    // Writes the queue if anything changed since it was last saved; a failure goes to the log. The last save of a
    // shutdown.
    asio::awaitable<void> saveChanges();
    // The periodic work: with auto_start, the pending tasks of the folders that start by themselves are started, the
    // first time together with the recovered ones in them; and the queue is saved if anything changed since it was
    // last saved.
    void tick();
    // Refuses further starts, stops every run without changing its status, and waits for the runs, at most `limit`.
    // A download whose file is complete is finished as usual. The queue is not saved.
    asio::awaitable<void> shutdown(std::chrono::milliseconds limit);
    // Waits for the runs that are left, at most `limit`. For a shutdown that has to interrupt the scripts first.
    asio::awaitable<void> waitForRuns(std::chrono::milliseconds limit);

    const Config& config() const;
    const Limits& limits() const;
    // Folders by key, queue order within; of one folder or of all.
    std::vector<DownloadTask> tasks(std::optional<std::string_view> folder_id = {}) const;
    // Every record in the order of tasks(), without a copy. The reference is good only during the call of `visit`,
    // which calls nothing that changes the queue.
    void visitTasks(const std::function<void(const DownloadTask&)>& visit) const;
    // Null when there is none. Good until the next call that changes the queue or History.
    const DownloadTask* task(Uuid id) const;
    const DownloadTask* historyTask(Uuid id) const;
    std::span<const DownloadTask> history() const;
    // The tasks that were interrupted, as found when the records were taken.
    std::span<const Uuid> recovered() const;
    RunState runState(Uuid id) const;
    bool hasRuns() const;
    // Bytes per second of the attempt that runs, without what the file had before it, by the time since it began: the
    // average of the attempt. Nothing outside an attempt and before its first byte.
    std::optional<double> speed(Uuid id) const;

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
        size_t removers = 0;                                       // of the commands that still wait for `removed`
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
        // When the scripts last heard of the progress; at first the start of the attempt.
        std::chrono::steady_clock::time_point script_progress{};
        std::shared_ptr<std::atomic<bool>> progress_queued = std::make_shared<std::atomic<bool>>();  // see Hooks
        bool attempting = false;         // while an attempt runs
        bool directory_changed = false;  // by a change of the configuration during the attempt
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
        std::vector<std::string> reservedNames(Uuid id, const std::filesystem::path& directory) const override;
        void requestSave() override;
        void progress(Uuid id, uint64_t downloaded) override;
        void report(LogLevel level, std::string message) override;

    private:
        Downloads& owner_;
    };

    // Takes up a configuration that was saved or read. `reloaded`: it is the file as somebody else left it, which may
    // lack the folder of a record.
    void makeCurrent(Config next, bool reloaded);
    // For a current configuration that took the place of `before`: forgets the part of each record that is not looked
    // for where it was written. With `adopt` the records of the folders that there are not go to the default one first.
    void placeRecords(const Config& before, bool adopt);
    // The folder of a record that says it is of `folder_id`: that one, or the default one when there is no such folder,
    // because no list shows the queue of a folder that the configuration does not have.
    std::string shownFolder(const std::string& folder_id) const;
    // The record of a task that has a run.
    DownloadTask& record(Uuid id);
    // Of the attempt of the run, whose file has this size; 0 when it has received nothing or no time has passed.
    static double attemptSpeed(const Run& run, uint64_t downloaded, std::chrono::steady_clock::time_point time);
    std::expected<StartOutcome, Error> startRun(Uuid id, bool by_user);
    // Gives these downloads, which the line has just chosen, their coroutine.
    void begin(std::span<const Uuid> granted);
    asio::awaitable<void> download(RunGuard guard);
    // Asks the scripts before the first request of a run, and puts their changes into the record.
    asio::awaitable<void> beforeRequest(Uuid id);
    asio::awaitable<void> finish(Uuid id);
    // For a task that has a run. A run that waits for a slot ends at once.
    std::shared_ptr<RunEnd> requestStop(Uuid id, StopRequest request);
    void finishStopped(Uuid id);
    // Gives back the trial and the slot, and erases the run.
    void endRun(Uuid id, std::optional<StopRequest> stopped);
    asio::awaitable<void> waitFor(std::vector<std::shared_ptr<RunEnd>> ends, std::chrono::milliseconds limit);
    // Marks a task without a run Paused. False when there is none, or it has a run.
    bool pauseIdle(Uuid id);
    void moveRecord(Uuid id, const std::string& folder_id);
    // Takes the record out of the queue for a remove.
    std::optional<DownloadTask> takeRecord(Uuid id);
    // The record unless there is none or it is being recorded as completed.
    DownloadTask* queuedTask(Uuid id);
    // Queues the record, unless its folder refuses the URL, and starts it when asked or when its folder does.
    void addRecord(DownloadTask task, bool immediate, bool may_start, AddReport& report);
    // Whether a record that comes back can take up its part.
    bool keepsPart(const DownloadTask& task);
    // Saves and announces a change of the order of a folder.
    void reordered(const std::string& folder_id, Uuid id);
    void scheduleSweep();
    void startPending();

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
    // Where the part of each removed task was, in case the task comes back.
    std::map<Uuid, std::filesystem::path> removed_from_{};

    std::vector<std::weak_ptr<const std::function<void(const DownloadEvent&)>>> listeners_{};
    std::deque<DownloadEvent> events_{};  // not yet delivered
    bool delivering_ = false;

    bool changed_ = false;  // since the last save began
    std::optional<std::string> save_error_{};
    bool save_scheduled_ = false;
    bool sweep_scheduled_ = false;
    bool swept_ = false;  // whether the recovered tasks have had their auto start
    bool closing_ = false;
    bool folders_known_ = settings_.folders_known;  // of the configuration in use
    ThreadCheck thread_;
    // What is queued to run later looks here first, because this object can be gone by then. The last member, so that
    // it is destroyed first.
    std::shared_ptr<Downloads*> alive_ = std::make_shared<Downloads*>(this);
};

}  // namespace dwso

#endif  // DWSO_ENGINE_DOWNLOADS_H_
