#ifndef DWSO_ENGINE_TASK_RUNNER_H_
#define DWSO_ENGINE_TASK_RUNNER_H_

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <asio/steady_timer.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "engine/http_thread.h"

namespace dwso {

using TaskId = uint64_t;

// What the user last asked of a task.
enum class Wanted { Run, Pause, Remove };

struct Task {
    std::string url;
    std::filesystem::path file;
    Wanted wanted = Wanted::Run;
    bool complete = false;
    bool has_coroutine = false;
    bool transferring = false;  // from the call of HttpThread::fetch until its result has been processed
    uint64_t downloaded = 0;    // bytes in the file
};

// Owns the tasks and runs up to kMaxTransfers of them at once.
//
// Everything is used on the engine thread only. Another thread posts its commands to the engine executor.
//
// A task that holds one of the transfer slots has one coroutine, and no task has more than one. A command for
// such a task records what is wanted and cancels the transfer; the coroutine acts on it after the transfer has
// ended. A task without a coroutine has no transfer and no open file, so a command acts on it directly.
//
// shutdown() has to have finished before the object is destroyed, unless the execution context is destroyed
// without running again.
class TaskRunner {
public:
    static constexpr size_t kMaxTransfers = 8;

    explicit TaskRunner(asio::any_io_executor engine);
    TaskRunner(const TaskRunner&) = delete;
    TaskRunner& operator=(const TaskRunner&) = delete;

    TaskId add(std::string url, std::filesystem::path file);

    // These ignore a task that does not exist or is being removed, and do nothing after shutdown() has started.
    void pause(TaskId id);
    void resume(TaskId id);  // also restarts a task whose transfer failed
    void remove(TaskId id);  // deletes the file too, as soon as no transfer uses it

    // Returns when nothing is left to do: every task is complete, paused or removed.
    asio::awaitable<void> idle();
    // Cancels the transfers, waits for their coroutines and ends the HTTP thread.
    asio::awaitable<void> shutdown();

    std::optional<Task> task(TaskId id) const;  // empty once the task has been removed
    size_t peakTransfers() const { return peak_transfers_; }
    const std::vector<std::string>& errors() const { return errors_; }  // of failed transfers and deletions

private:
    static bool wantsTransfer(const Task& task) { return task.wanted == Wanted::Run && !task.complete; }
    Task* changeable(TaskId id);
    void schedule();
    asio::awaitable<void> run(TaskId id);
    // The two ends of a transfer are functions of their own, so that run() holds no reference to a task.
    TransferRequest startTransfer(TaskId id);
    void endTransfer(TaskId id, const TransferResult& result);
    void erase(TaskId id);

    asio::any_io_executor engine_;
    std::map<TaskId, Task> tasks_;
    TaskId last_id_ = 0;
    size_t coroutines_ = 0;
    size_t transfers_ = 0;
    size_t peak_transfers_ = 0;
    bool stopping_ = false;
    std::vector<std::string> errors_;
    asio::steady_timer no_coroutines_;  // never expires; cancelled to wake idle()
    std::optional<HttpThread> http_;    // destroyed first
};

}  // namespace dwso

#endif  // DWSO_ENGINE_TASK_RUNNER_H_
