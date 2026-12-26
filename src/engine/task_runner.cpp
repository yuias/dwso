#include "engine/task_runner.h"

#include <algorithm>
#include <asio/as_tuple.hpp>
#include <asio/co_spawn.hpp>
#include <asio/use_awaitable.hpp>
#include <exception>
#include <format>
#include <system_error>
#include <utility>

namespace dwso {

TaskRunner::TaskRunner(asio::any_io_executor engine)
    : engine_(std::move(engine)),
      no_coroutines_(engine_, asio::steady_timer::time_point::max()),
      http_(std::in_place, engine_) {}

TaskId TaskRunner::add(std::string url, std::filesystem::path file) {
    const TaskId id = ++last_id_;
    tasks_.emplace(id, Task{.url = std::move(url), .file = std::move(file)});
    schedule();
    return id;
}

void TaskRunner::pause(TaskId id) {
    Task* const task = changeable(id);
    if (task == nullptr) return;
    task->wanted = Wanted::Pause;
    if (task->has_coroutine) http_->cancel(id);
}

void TaskRunner::resume(TaskId id) {
    Task* const task = changeable(id);
    if (task == nullptr) return;
    // A task that still has its coroutine starts again by itself when the cancelled transfer has ended.
    task->wanted = Wanted::Run;
    schedule();
}

void TaskRunner::remove(TaskId id) {
    Task* const task = changeable(id);
    if (task == nullptr) return;
    task->wanted = Wanted::Remove;
    if (task->has_coroutine) {
        http_->cancel(id);
    } else {
        erase(id);
    }
}

asio::awaitable<void> TaskRunner::idle() {
    while (coroutines_ > 0) co_await no_coroutines_.async_wait(asio::as_tuple(asio::use_awaitable));
}

asio::awaitable<void> TaskRunner::shutdown() {
    stopping_ = true;
    for (const auto& [id, task] : tasks_) {
        if (task.has_coroutine) http_->cancel(id);
    }
    co_await idle();
    http_.reset();
}

std::optional<Task> TaskRunner::task(TaskId id) const {
    const auto found = tasks_.find(id);
    if (found == tasks_.end()) return std::nullopt;
    return found->second;
}

Task* TaskRunner::changeable(TaskId id) {
    const auto found = tasks_.find(id);
    if (stopping_ || found == tasks_.end() || found->second.wanted == Wanted::Remove) return nullptr;
    return &found->second;
}

void TaskRunner::schedule() {
    for (auto& [id, task] : tasks_) {
        if (stopping_ || coroutines_ == kMaxTransfers) return;
        if (task.has_coroutine || !wantsTransfer(task)) continue;
        task.has_coroutine = true;
        ++coroutines_;
        // The coroutine may run inside this call, up to its transfer. An exception must not be lost, because the
        // task would keep its slot for good.
        asio::co_spawn(engine_, run(id), [](const std::exception_ptr& error) {
            if (error) std::rethrow_exception(error);
        });
    }
}

// The only place that removes a task with a coroutine is at the end of that coroutine, so the task exists for as
// long as this runs.
asio::awaitable<void> TaskRunner::run(TaskId id) {
    // What is wanted is read directly before each transfer starts, with nothing in between. A command that came
    // too early or too late for HttpThread::cancel is therefore not lost.
    while (!stopping_ && wantsTransfer(tasks_.at(id))) {
        const TransferResult result = co_await http_->fetch(
                startTransfer(id), [this, id](uint64_t size) { tasks_.at(id).downloaded = size; });
        endTransfer(id, result);
    }
    tasks_.at(id).has_coroutine = false;
    --coroutines_;
    if (tasks_.at(id).wanted == Wanted::Remove) erase(id);
    schedule();
    if (coroutines_ == 0) no_coroutines_.cancel();
}

TransferRequest TaskRunner::startTransfer(TaskId id) {
    Task& task = tasks_.at(id);
    task.transferring = true;
    peak_transfers_ = std::max(peak_transfers_, ++transfers_);
    return {.id = id, .url = task.url, .file = task.file, .resume_from = task.downloaded};
}

void TaskRunner::endTransfer(TaskId id, const TransferResult& result) {
    Task& task = tasks_.at(id);
    task.transferring = false;
    --transfers_;
    task.downloaded = result.file_size;
    // A cancelled transfer never holds the whole file: libcurl completes a transfer of known length in the step
    // that receives its last byte, and HttpThread reports completed transfers before it takes a cancel.
    if (result.end == TransferEnd::Complete) task.complete = true;
    if (result.end == TransferEnd::Failed) {
        errors_.push_back(result.error);
        if (task.wanted == Wanted::Run) task.wanted = Wanted::Pause;  // there are no retries yet
    }
}

void TaskRunner::erase(TaskId id) {
    const auto found = tasks_.find(id);
    std::error_code error;
    std::filesystem::remove(found->second.file, error);
    if (error) errors_.push_back(std::format("cannot delete the file of task {}: {}", id, error.message()));
    tasks_.erase(found);
}

}  // namespace dwso
