#include "engine/downloads.h"

#include <algorithm>
#include <asio/any_io_executor.hpp>
#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/bind_cancellation_slot.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/co_spawn.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "base/lowercase.h"
#include "base/paths.h"
#include "base/time.h"
#include "base/uuid.h"
#include "engine/host_breaker.h"
#include "engine/queue.h"
#include "engine/slots.h"
#include "engine/store.h"
#include "model/url.h"
#include "model/config.h"
#include "model/header_rules.h"
#include "model/messages.h"
#include "model/settings.h"
#include "model/task.h"
#include "model/task_edit.h"
#include "script/events.h"

namespace dwso {
namespace {

constexpr std::chrono::milliseconds kScriptProgressInterval{500};

// Why the changes that the scripts ask for cannot be taken over; nothing when they can. What a script returns is
// checked like what a user types, and only what it has changed. No value is named, because it can be a credential.
std::optional<std::string> refusedChange(const BeforeRequestEvent& before, const BeforeRequestEvent& after) {
    if (after.url != before.url && !isDownloadUrl(after.url)) return "the URL cannot be downloaded";
    for (const auto& [name, value] : after.headers) {
        const auto old = before.headers.find(name);
        if (old != before.headers.end() && old->second == value) continue;
        if (!isHeaderName(name)) return "invalid header name";
        if (!isHeaderValue(value)) return "invalid header value";
    }
    if (after.user_agent && after.user_agent != before.user_agent && !isHeaderValue(*after.user_agent)) {
        return "invalid User-Agent";
    }
    return std::nullopt;
}

// An exception that leaves a coroutine of the engine is a defect, after which the state cannot be trusted. It goes on
// out of the run of the execution context.
void rethrow(const std::exception_ptr& error) {
    if (error) std::rethrow_exception(error);
}

}  // namespace

std::string Busy::message() const {
    return std::format("download {} is busy (being started or modified); retry in a moment", id.text());
}

Downloads::Downloads(asio::any_io_executor engine, DownloadsSettings settings, Config config,
                     std::vector<DownloadTask> tasks, Store& store, Attempts& attempts)
    : engine_(std::move(engine)),
      settings_(std::move(settings)),
      config_(std::move(config)),
      store_(store),
      attempts_(attempts),
      slots_(limitsOf(config_)) {
    if (settings_.claim_wait.count() == 0) settings_.claim_wait = DownloadsSettings{}.claim_wait;
    for (DownloadTask& task : tasks) {
        if (task.status == DownloadStatus::Downloading) {
            task.status = DownloadStatus::Paused;
            recovered_.push_back(task.id);
        }
        queue_.add(std::move(task));
    }
    if (folders_known_) placeRecords(config_, true);
}

asio::awaitable<std::expected<StartOutcome, Error>> Downloads::start(Uuid id) {
    thread_.check();
    // A finished download is being recorded. It is out of the queue afterwards.
    if (const auto run = runs_.find(id); run != runs_.end() && run->second.phase == RunPhase::Finishing) {
        const std::shared_ptr<RunEnd> end = run->second.end;
        co_await waitFor({end}, settings_.claim_wait);
        if (!end->done) co_return StartOutcome::Busy;
    }
    co_return startRun(id, true);
}

std::expected<StartOutcome, Error> Downloads::startRun(Uuid id, bool by_user) {
    if (closing_) return std::unexpected(Error{"the engine is shutting down"});
    if (const auto run = runs_.find(id); run != runs_.end()) {
        return run->second.stop ? StartOutcome::Busy : StartOutcome::AlreadyRunning;
    }
    DownloadTask* task = queue_.find(id);
    if (!task) return std::unexpected(Error{"Task not found"});

    Run run;
    if (const auto url = parseUrl(task->url)) run.host = url->host;
    if (!run.host.empty()) {
        switch (breaker_.admit(run.host, settings_.now())) {
            case Admission::Free: break;
            case Admission::Trial: run.probed_host = run.host; break;
            case Admission::Refused:
                return std::unexpected(Error{
                        std::format("Circuit breaker open for domain '{}'. Too many consecutive failures.", run.host)});
        }
    }
    task->status = DownloadStatus::Downloading;
    // Set when the download gets its slot, so that waiting does not count as download time.
    task->started_at.reset();
    task->error_message.reset();
    if (by_user) task->retry_count = 0;
    addLog(*task, LogLevel::Info, std::format("Starting download: {}", task->url), now());
    runs_.emplace(id, std::move(run));
    const std::vector<Uuid> granted =
            slots_.enter(id, task->folder_id, task->created_at, queue_.order(task->folder_id));
    if (slots_.waits(id)) addLog(*task, LogLevel::Info, "Waiting for a free download slot", now());
    begin(granted);
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Started, .id = id});
    return StartOutcome::Started;
}

void Downloads::begin(std::span<const Uuid> granted) {
    for (const Uuid id : granted) {
        Run& run = runs_.at(id);
        run.phase = RunPhase::Attempt;
        record(id).started_at = now();
        changed_ = true;
        // Posted, so that no attempt runs inside the command or the event that gave the slot.
        asio::post(engine_, [this, guard = RunGuard(alive_, id, run.end), cancel = run.cancel,
                             alive = std::weak_ptr(alive_)]() mutable {
            if (alive.expired()) return;
            asio::co_spawn(engine_, download(std::move(guard)),
                           asio::bind_cancellation_slot(cancel->slot(),
                                                        [cancel](const std::exception_ptr& error) { rethrow(error); }));
        });
    }
}

// `stop` is read after each wait until the file is complete, which nothing can undo. It is the truth, and the
// cancellation only ends a wait early, so a stop that arrives between two waits or together with a result is not lost.
asio::awaitable<void> Downloads::download(RunGuard guard) {
    const Uuid id = guard.id();
    co_await asio::this_coro::throw_if_cancelled(false);
    // Once for a run and not for its retries. The download has its slot, so that what a script computes, like a token,
    // is fresh when it is sent.
    if (!runs_.at(id).stop) co_await beforeRequest(id);

    while (!runs_.at(id).stop) {
        {
            Run& run = runs_.at(id);
            run.attempt_started = settings_.now();
            run.script_progress = run.attempt_started;
            run.attempt_offset.reset();
            run.attempting = true;
        }
        const AttemptResult result = co_await attempts_.run(id, access_);
        runs_.at(id).attempting = false;
        // The attempt may have changed the record, and a stop by a shutdown asks for no save of its own.
        changed_ = true;

        // A complete file cannot be undone, so it wins over a stop that arrived with it.
        if (result.complete) {
            co_await finish(id);
            co_return;
        }
        // The attempt wrote into the directory that it began with.
        if (std::exchange(runs_.at(id).directory_changed, false)) forgetPart(record(id));
        if (runs_.at(id).stop) break;

        DownloadTask& failed = record(id);
        ++failed.retry_count;
        failed.error_message = result.error;
        addLog(failed, LogLevel::Error,
               std::format("Download failed (attempt {}): {}", failed.retry_count, result.error), now());
        report(LogLevel::Warn, std::format("download failed for {}: {}", failed.filename, result.error));

        if (failed.retry_count >= settings_.attempts) {
            // Before the status is stored and Failed is sent, so that who waits for one of them and then for the
            // hooks finds this event in their queue.
            if (settings_.hooks) {
                if (auto switches = scriptSwitches(config_, failed.folder_id)) {
                    settings_.hooks->error({.url = failed.url,
                                            .filename = failed.filename,
                                            .error = result.error,
                                            .retry_count = failed.retry_count,
                                            .status_code = result.status},
                                           std::move(*switches));
                }
            }
            failed.status = DownloadStatus::Error;
            addLog(failed, LogLevel::Error, std::format("Max retries ({}) exceeded", settings_.attempts - 1), now());
            Run& run = runs_.at(id);
            if (!run.host.empty()) breaker_.failure(run.host, settings_.now());
            run.probed_host.reset();
            endRun(id, std::nullopt);
            scheduleSave();
            emit({.kind = DownloadEvent::Kind::Failed, .id = id, .error = result.error});
            scheduleSweep();
            co_return;
        }

        const uint64_t delay = retryDelaySeconds(settings_.retry_delay_secs, failed.retry_count);
        addLog(failed, LogLevel::Info, std::format("Retrying in {} seconds...", delay), now());
        // The download keeps its slot meanwhile.
        failed.status = DownloadStatus::Paused;
        runs_.at(id).phase = RunPhase::Backoff;
        changed_ = true;
        emit({.kind = DownloadEvent::Kind::Changed, .id = id});
        // A listener may have asked for a stop, which a wait that has not begun would not notice.
        if (runs_.at(id).stop) break;

        constexpr std::chrono::milliseconds kLongestWait = std::chrono::days(365);
        const auto most = static_cast<uint64_t>(kLongestWait / settings_.second);
        asio::steady_timer timer(engine_,
                                 settings_.second * static_cast<std::chrono::milliseconds::rep>(std::min(delay, most)));
        co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
        if (runs_.at(id).stop) break;

        DownloadTask& retried = record(id);
        retried.status = DownloadStatus::Downloading;
        retried.error_message.reset();
        runs_.at(id).phase = RunPhase::Attempt;
        changed_ = true;
        emit({.kind = DownloadEvent::Kind::Changed, .id = id});
    }
    finishStopped(id);
}

asio::awaitable<void> Downloads::beforeRequest(Uuid id) {
    if (!settings_.hooks) co_return;
    const DownloadTask& task = record(id);
    std::optional<ScriptSwitches> switches = scriptSwitches(config_, task.folder_id);
    if (!switches) co_return;
    const BeforeRequestEvent asked{
            .url = task.url, .headers = task.headers, .user_agent = task.user_agent, .download_id = id.text()};
    const auto answer = co_await settings_.hooks->beforeRequest(asked, std::move(*switches));
    // After a stop the record stays as it was.
    if (!answer || answer->handlers == 0 || runs_.at(id).stop) co_return;

    DownloadTask& changed = record(id);
    const BeforeRequestEvent& wanted = answer->event;
    if (const auto reason = refusedChange(asked, wanted)) {
        const std::string message = std::format("The changes of beforeRequest scripts are ignored: {}", *reason);
        addLog(changed, LogLevel::Warn, message, now());
        report(LogLevel::Warn, std::format("download {}: {}", id.text(), message));
    } else {
        changed.url = wanted.url;
        changed.user_agent = wanted.user_agent;
        replaceHeaders(changed, wanted.headers);
        const auto url = parseUrl(changed.url);
        std::string host = url ? url->host : std::string();
        // The verdict of the run counts for the host that it asks. The trial of the other one has not taken place.
        if (Run& run = runs_.at(id); host != run.host) {
            if (run.probed_host) breaker_.giveBack(*run.probed_host);
            run.probed_host.reset();
            run.host = std::move(host);
        }
    }
    addLog(changed, LogLevel::Info, "beforeRequest hook executed", now());
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Changed, .id = id});
}

asio::awaitable<void> Downloads::finish(Uuid id) {
    runs_.at(id).phase = RunPhase::Finishing;
    DownloadTask& task = record(id);
    task.status = DownloadStatus::Completed;
    task.completed_at = now();
    if (!task.size) task.size = task.downloaded;
    addLog(task, LogLevel::Info, std::format("Download completed successfully: {}", task.filename), now());

    // The line of the log comes first, so that a crash between the two writes downloads the file again instead of
    // losing the record. Neither failure makes the download fail.
    const auto logged = co_await store_.appendCompleted(record(id));
    if (!logged) report(LogLevel::Error, std::format("cannot write the completion log: {}", logged.error().message));
    const auto saved = co_await save();
    if (!saved) report(LogLevel::Error, std::format("cannot save the queue: {}", saved.error().message));

    history_.addCompleted(*queue_.take(id));
    Run& run = runs_.at(id);
    if (!run.host.empty()) breaker_.success(run.host, settings_.now());
    run.probed_host.reset();
    endRun(id, std::nullopt);
    emit({.kind = DownloadEvent::Kind::Completed, .id = id});
    scheduleSweep();
}

std::shared_ptr<Downloads::RunEnd> Downloads::requestStop(Uuid id, StopRequest request) {
    Run& run = runs_.at(id);
    std::shared_ptr<RunEnd> end = run.end;
    if (run.phase == RunPhase::Finishing) return end;  // nothing can undo it
    if (!run.stop || run.stop->kind < request.kind) run.stop = std::move(request);
    if (run.phase == RunPhase::Waiting) {
        finishStopped(id);
    } else {
        const std::shared_ptr<asio::cancellation_signal> cancel = run.cancel;
        cancel->emit(asio::cancellation_type::terminal);
    }
    return end;
}

void Downloads::finishStopped(Uuid id) {
    const StopRequest stop = *runs_.at(id).stop;
    std::optional<DownloadEvent::Kind> event;
    switch (stop.kind) {
        case StopKind::Shutdown: break;
        case StopKind::Pause:
            record(id).status = DownloadStatus::Paused;
            event = DownloadEvent::Kind::Paused;
            break;
        case StopKind::Move: {
            moveRecord(id, stop.folder_id);
            DownloadTask& moved = record(id);
            // Pending, because that is what the starts of a folder look for.
            moved.status = DownloadStatus::Pending;
            // The name, as in the line about the creation. A reload can have removed the folder during the stop.
            const auto folder = config_.folders.find(stop.folder_id);
            const bool named = folder != config_.folders.end() && !folder->second.name.empty();
            addLog(moved, LogLevel::Info,
                   std::format("Re-queued as pending after moving to folder '{}'",
                               named ? folder->second.name : stop.folder_id),
                   now());
            event = DownloadEvent::Kind::Changed;
            break;
        }
        case StopKind::Remove: {
            std::optional<DownloadTask> removed = takeRecord(id);
            RunEnd& end = *runs_.at(id).end;
            if (end.removers > 0) {
                end.removed = std::move(removed);
            } else if (removed) {
                removed->status = DownloadStatus::Deleted;
                // Before the event below, so that whoever hears of the removal finds the record.
                history_.add(std::move(*removed));
            }
            event = DownloadEvent::Kind::Removed;
            break;
        }
    }
    endRun(id, stop);
    if (!event) return;
    scheduleSave();
    emit({.kind = *event, .id = id});
    if (stop.kind == StopKind::Remove) scheduleSweep();
}

void Downloads::endRun(Uuid id, std::optional<StopRequest> stopped) {
    const auto found = runs_.find(id);
    const Run run = std::move(found->second);
    runs_.erase(found);
    // A success or a failure has answered the trial, and `probed_host` is unset then.
    if (run.probed_host) breaker_.giveBack(*run.probed_host);
    run.end->done = true;
    run.end->stopped = std::move(stopped);
    for (const std::weak_ptr<asio::steady_timer>& waiter : run.end->waiters) {
        if (const auto timer = waiter.lock()) timer->cancel();
    }
    begin(slots_.leave(id));
}

asio::awaitable<void> Downloads::waitFor(std::vector<std::shared_ptr<RunEnd>> ends, std::chrono::milliseconds limit) {
    // On the real clock: the one of the settings is for what tests move by hand.
    const auto timer = std::make_shared<asio::steady_timer>(engine_, limit);
    for (const std::shared_ptr<RunEnd>& end : ends) end->waiters.push_back(timer);
    const auto done = [&ends] { return std::ranges::all_of(ends, [](const auto& end) { return end->done; }); };
    while (!done() && std::chrono::steady_clock::now() < timer->expiry()) {
        co_await timer->async_wait(asio::as_tuple(asio::use_awaitable));
    }
}

asio::awaitable<std::expected<void, Busy>> Downloads::pause(Uuid id) {
    thread_.check();
    if (runs_.contains(id)) {
        const std::shared_ptr<RunEnd> end = requestStop(id, {.kind = StopKind::Pause});
        co_await waitFor({end}, settings_.claim_wait);
        if (!end->done) co_return std::unexpected(Busy{id});
        if (end->stopped && end->stopped->kind == StopKind::Pause) co_return std::expected<void, Busy>{};
        // The run ended otherwise: by a move, which outranks a pause, or by finishing.
    }
    pauseIdle(id);
    co_return std::expected<void, Busy>{};
}

bool Downloads::pauseIdle(Uuid id) {
    // It can be gone, or have been started again while the command waited.
    DownloadTask* task = queue_.find(id);
    if (!task || runs_.contains(id)) return false;
    const bool was_paused = task->status == DownloadStatus::Paused;
    task->status = DownloadStatus::Paused;
    scheduleSave();
    if (!was_paused) emit({.kind = DownloadEvent::Kind::Paused, .id = id});
    return true;
}

asio::awaitable<std::vector<std::expected<std::optional<DownloadTask>, Busy>>> Downloads::remove(
        std::vector<Uuid> ids) {
    thread_.check();
    std::vector<std::expected<std::optional<DownloadTask>, Busy>> results(ids.size());
    std::vector<std::shared_ptr<RunEnd>> ends(ids.size());
    std::vector<std::shared_ptr<RunEnd>> stopping;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (const auto run = runs_.find(ids[i]); run != runs_.end()) {
            // Counted before the stop, which ends a run that waits for a slot at once.
            ++run->second.end->removers;
            ends[i] = requestStop(ids[i], {.kind = StopKind::Remove});
            stopping.push_back(ends[i]);
        } else if (std::optional<DownloadTask> task = takeRecord(ids[i])) {
            results[i] = std::move(task);
            scheduleSave();
            emit({.kind = DownloadEvent::Kind::Removed, .id = ids[i]});
            scheduleSweep();
        }
    }
    co_await waitFor(std::move(stopping), settings_.claim_wait);
    for (size_t i = 0; i < ids.size(); ++i) {
        if (!ends[i]) continue;
        --ends[i]->removers;
        if (!ends[i]->done) {
            results[i] = std::unexpected(Busy{ids[i]});
        } else {
            // Nothing when the download finished first, or another command took the record.
            results[i] = std::exchange(ends[i]->removed, std::nullopt);
        }
    }
    co_return results;
}

asio::awaitable<std::expected<void, Error>> Downloads::moveToFolder(Uuid id, std::string folder_id) {
    thread_.check();
    // After a wait everything is looked up again, because another command may have run.
    for (;;) {
        const DownloadTask* task = queue_.find(id);
        if (!task) co_return std::unexpected(Error{"Task not found"});
        if (task->folder_id == folder_id) co_return std::expected<void, Error>{};
        if (!config_.folders.contains(folder_id)) {
            co_return std::unexpected(Error{std::format("Folder '{}' not found", folder_id)});
        }
        if (!runs_.contains(id)) break;
        const std::shared_ptr<RunEnd> end = requestStop(id, {.kind = StopKind::Move, .folder_id = folder_id});
        co_await waitFor({end}, settings_.claim_wait);
        if (!end->done) co_return std::unexpected(Error{Busy{id}.message()});
    }
    moveRecord(id, folder_id);
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Changed, .id = id});
    co_return std::expected<void, Error>{};
}

void Downloads::moveRecord(Uuid id, const std::string& folder_id) {
    DownloadTask task = *queue_.take(id);
    const auto before = saveDirectory(config_, task);
    adoptFolder(task, config_, folder_id);
    // The part stays where it was written, and is not looked for anywhere else.
    if (!samePath(before, saveDirectory(config_, task))) forgetPart(task);
    queue_.add(std::move(task));
}

std::optional<DownloadTask> Downloads::takeRecord(Uuid id) {
    std::optional<DownloadTask> task = queue_.take(id);
    if (task && task->filename_settled) removed_from_.insert_or_assign(id, saveDirectory(config_, *task));
    return task;
}

std::vector<DownloadTask> Downloads::snapshot() const {
    std::vector<DownloadTask> tasks = queue_.all();
    // A finishing download is in the completion log already.
    std::erase_if(tasks, [this](const DownloadTask& task) {
        const auto run = runs_.find(task.id);
        return run != runs_.end() && run->second.phase == RunPhase::Finishing;
    });
    return tasks;
}

asio::awaitable<std::expected<void, Error>> Downloads::save() {
    thread_.check();
    changed_ = false;
    std::expected<void, Error> saved = co_await store_.saveQueue(snapshot());
    if (!saved) changed_ = true;
    save_error_ = saved ? std::nullopt : std::optional(saved.error().message);
    co_return saved;
}

const std::optional<std::string>& Downloads::saveError() const {
    thread_.check();
    return save_error_;
}

void Downloads::scheduleSave() {
    changed_ = true;
    if (std::exchange(save_scheduled_, true)) return;
    // Posted, so that the records are taken when the command has made all of its changes.
    asio::post(engine_, [this, alive = std::weak_ptr(alive_)] {
        if (alive.expired()) return;
        save_scheduled_ = false;
        asio::co_spawn(engine_, writeQueue(), rethrow);
    });
}

asio::awaitable<void> Downloads::writeQueue() {
    const std::expected<void, Error> saved = co_await save();
    if (!saved) report(LogLevel::Error, std::format("cannot save the queue: {}", saved.error().message));
}

asio::awaitable<void> Downloads::saveChanges() {
    thread_.check();
    if (changed_) co_await writeQueue();
}

void Downloads::tick() {
    thread_.check();
    scheduleSweep();
    if (changed_) scheduleSave();
}

asio::awaitable<void> Downloads::shutdown(std::chrono::milliseconds limit) {
    thread_.check();
    closing_ = true;
    std::vector<Uuid> ids;
    for (const auto& [id, run] : runs_) ids.push_back(id);
    std::vector<std::shared_ptr<RunEnd>> ends;
    for (const Uuid id : ids) {
        if (runs_.contains(id)) ends.push_back(requestStop(id, {.kind = StopKind::Shutdown}));
    }
    co_await waitFor(std::move(ends), limit);
}

asio::awaitable<void> Downloads::waitForRuns(std::chrono::milliseconds limit) {
    thread_.check();
    std::vector<std::shared_ptr<RunEnd>> ends;
    for (const auto& [id, run] : runs_) ends.push_back(run.end);
    co_await waitFor(std::move(ends), limit);
}

const Config& Downloads::config() const {
    thread_.check();
    return config_;
}

const Limits& Downloads::limits() const {
    thread_.check();
    return slots_.limits();
}

std::vector<DownloadTask> Downloads::tasks(std::optional<std::string_view> folder_id) const {
    thread_.check();
    std::vector<DownloadTask> tasks = queue_.all();
    if (folder_id) {
        std::erase_if(tasks, [&](const DownloadTask& task) { return task.folder_id != *folder_id; });
    }
    return tasks;
}

void Downloads::visitTasks(const std::function<void(const DownloadTask&)>& visit) const {
    thread_.check();
    queue_.visit(visit);
}

const DownloadTask* Downloads::task(Uuid id) const {
    thread_.check();
    return queue_.find(id);
}

const DownloadTask* Downloads::historyTask(Uuid id) const {
    thread_.check();
    return history_.find(id);
}

std::span<const DownloadTask> Downloads::history() const {
    thread_.check();
    return history_.all();
}

std::span<const Uuid> Downloads::recovered() const {
    thread_.check();
    return recovered_;
}

RunState Downloads::runState(Uuid id) const {
    thread_.check();
    const auto run = runs_.find(id);
    if (run == runs_.end()) return RunState::Idle;
    if (run->second.stop) return RunState::Stopping;
    return run->second.phase == RunPhase::Backoff ? RunState::RetryBackoff : RunState::Active;
}

bool Downloads::hasRuns() const {
    thread_.check();
    return !runs_.empty();
}

std::optional<double> Downloads::speed(Uuid id) const {
    thread_.check();
    const auto run = runs_.find(id);
    if (run == runs_.end() || !run->second.attempting) return std::nullopt;
    const double speed = attemptSpeed(run->second, queue_.find(id)->downloaded, settings_.now());
    if (speed <= 0) return std::nullopt;
    return speed;
}

double Downloads::attemptSpeed(const Run& run, uint64_t downloaded, std::chrono::steady_clock::time_point time) {
    if (!run.attempt_offset || downloaded <= *run.attempt_offset) return 0;
    const double seconds = std::chrono::duration<double>(time - run.attempt_started).count();
    return seconds > 0 ? static_cast<double>(downloaded - *run.attempt_offset) / seconds : 0;
}

Subscription Downloads::subscribe(std::function<void(const DownloadEvent&)> callback) {
    thread_.check();
    auto held = std::make_shared<const std::function<void(const DownloadEvent&)>>(std::move(callback));
    std::erase_if(listeners_, [](const auto& listener) { return listener.expired(); });
    listeners_.push_back(held);
    return held;
}

void Downloads::emit(DownloadEvent event) {
    events_.push_back(std::move(event));
    // A callback that sends a command causes more events. They follow this one, so that every subscriber sees all of
    // them in the order in which they happened.
    if (delivering_) return;
    delivering_ = true;
    while (!events_.empty()) {
        const DownloadEvent next = std::move(events_.front());
        events_.pop_front();
        const auto listeners = listeners_;  // a callback may subscribe or end a subscription
        for (const auto& listener : listeners) {
            if (const auto callback = listener.lock()) (*callback)(next);
        }
    }
    delivering_ = false;
}

void Downloads::report(LogLevel level, std::string message) const {
    if (settings_.log) settings_.log(level, std::move(message));
}

DownloadTask& Downloads::record(Uuid id) { return *queue_.find(id); }

Downloads::RunGuard::RunGuard(std::weak_ptr<Downloads*> owner, Uuid id, std::shared_ptr<RunEnd> end)
    : owner_(std::move(owner)), id_(id), end_(std::move(end)) {}

Downloads::RunGuard::~RunGuard() {
    if (!end_ || end_->done) return;
    if (const auto owner = owner_.lock()) (*owner)->endRun(id_, std::nullopt);
}

DownloadTask& Downloads::Access::task(Uuid id) {
    owner_.thread_.check();
    return owner_.record(id);
}

const Config& Downloads::Access::config() const { return owner_.config(); }

bool Downloads::Access::stopping(Uuid id) const {
    owner_.thread_.check();
    const auto run = owner_.runs_.find(id);
    return run != owner_.runs_.end() && run->second.stop;
}

std::vector<std::string> Downloads::Access::reservedNames(Uuid id, const std::filesystem::path& directory) const {
    owner_.thread_.check();
    // NTFS does not tell directories apart by case. Reserving too much only gives a name with a suffix.
    const auto folded = [](const std::filesystem::path& path) { return pathFromText(toLowercase(pathText(path))); };
    const std::filesystem::path wanted = folded(directory);
    std::vector<std::string> names;
    for (const DownloadTask& other : owner_.queue_.all()) {
        if (other.id != id && other.filename_settled &&
            samePath(folded(saveDirectory(owner_.config_, other)), wanted)) {
            names.push_back(other.filename);
        }
    }
    return names;
}

void Downloads::Access::requestSave() {
    owner_.thread_.check();
    owner_.scheduleSave();
    // What the attempt stored is to be seen too, like a name that it has taken.
    owner_.emit({.kind = DownloadEvent::Kind::Changed});
}

void Downloads::Access::report(LogLevel level, std::string message) {
    owner_.thread_.check();
    owner_.report(level, std::move(message));
}

void Downloads::Access::progress(Uuid id, uint64_t downloaded) {
    owner_.thread_.check();
    Run& run = owner_.runs_.at(id);
    DownloadTask& task = owner_.record(id);
    if (!run.attempt_offset) run.attempt_offset = task.downloaded;
    task.downloaded = downloaded;
    owner_.changed_ = true;
    const std::chrono::steady_clock::time_point time = owner_.settings_.now();
    const double speed = attemptSpeed(run, downloaded, time);
    if (owner_.settings_.hooks && time - run.script_progress >= kScriptProgressInterval) {
        run.script_progress = time;
        if (auto switches = scriptSwitches(owner_.config_, task.folder_id)) {
            owner_.settings_.hooks->progress({.url = task.url,
                                              .filename = task.filename,
                                              .downloaded = downloaded,
                                              .total = task.size,
                                              .speed = speed,
                                              .percentage = percentageOf(downloaded, task.size)},
                                             std::move(*switches), run.progress_queued);
        }
    }
    owner_.emit({.kind = DownloadEvent::Kind::Progress,
                 .id = id,
                 .downloaded = downloaded,
                 .total = task.size,
                 .speed = speed});
}

}  // namespace dwso
