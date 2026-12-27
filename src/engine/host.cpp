#include "engine/host.h"

#include <algorithm>
#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/file.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/hooks.h"
#include "engine/store.h"
#include "model/config.h"
#include "model/config_keys.h"
#include "model/messages.h"
#include "model/settings.h"
#include "model/task.h"
#include "script/files.h"

namespace dwso {
namespace {

response::Error failure(ErrorCode code, std::string message) { return {.code = code, .message = std::move(message)}; }

response::Error notFound(std::string message = "Download not found") {
    return failure(ErrorCode::NotFound, std::move(message));
}

response::Error invalidInput(std::string message) { return failure(ErrorCode::InvalidInput, std::move(message)); }

response::Ok ok(std::string message) { return {.message = std::move(message)}; }

// The folder that a filter names by key or name; nothing when none is named.
std::expected<std::optional<std::string>, response::Error> namedFolder(const Config& config,
                                                                       const std::optional<std::string>& folder) {
    if (!folder) return std::nullopt;
    std::optional<std::string> found = resolveFolderId(config, *folder);
    if (!found) return std::unexpected(invalidInput("unknown folder"));
    return found;
}

}  // namespace

bool isMutating(const Request& request) {
    return std::holds_alternative<request::Add>(request) || std::holds_alternative<request::Start>(request) ||
           std::holds_alternative<request::Pause>(request) || std::holds_alternative<request::Remove>(request) ||
           std::holds_alternative<request::StartAll>(request) || std::holds_alternative<request::PauseAll>(request) ||
           std::holds_alternative<request::Modify>(request) || std::holds_alternative<request::Move>(request) ||
           std::holds_alternative<request::Priority>(request);
}

std::optional<FinalState> finalState(const Downloads& downloads, Uuid id) {
    // History holds the deleted downloads too, which are gone and not completed.
    if (const DownloadTask* done = downloads.historyTask(id); done && done->status != DownloadStatus::Deleted) {
        return FinalState{.outcome = WaitOutcome::Completed, .task = *done};
    }
    const DownloadTask* task = downloads.task(id);
    if (!task) return FinalState{.outcome = WaitOutcome::Removed};
    if (task->status == DownloadStatus::Error) return FinalState{.outcome = WaitOutcome::Failed, .task = *task};
    // A download with a run goes on: one that waits for a retry is Paused too, and one that is being recorded is
    // Completed before it is in History.
    if (downloads.runState(id) != RunState::Idle) return std::nullopt;
    if (task->status == DownloadStatus::Completed) {
        return FinalState{.outcome = WaitOutcome::Completed, .task = *task};
    }
    if (task->status == DownloadStatus::Paused) return FinalState{.outcome = WaitOutcome::Paused, .task = *task};
    return std::nullopt;
}

asio::awaitable<Response> Host::answer(Request request) {
    if (isMutating(request)) {
        // A file that did not load is not written, so an `ok` would promise a change that is lost.
        if (options_.queue_error) {
            co_return failure(ErrorCode::Internal, "queue.json could not be loaded; fix it first");
        }
        if (options_.config_error) {
            co_return failure(ErrorCode::Internal, "config.toml could not be loaded; fix it first");
        }
    }
    co_return co_await std::visit([this](auto& body) { return handle(std::move(body)); }, request);
}

asio::awaitable<Response> Host::handle(request::Ping /*ping*/) {
    co_return response::Pong{.pid = options_.pid, .version = options_.version};
}

asio::awaitable<Response> Host::handle(request::Status /*status*/) {
    const Downloads& downloads = engine_.downloads();
    const auto uptime = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_);
    DaemonStatus status{.pid = options_.pid,
                        .version = options_.version,
                        .uptime_secs = static_cast<uint64_t>(uptime.count()),
                        .pipe_name = options_.pipe_name,
                        .config_dir = pathText(options_.config_dir.path()),
                        .scripts_active = engine_.hooks() != nullptr,
                        .history = downloads.history().size()};
    downloads.visitTasks([&status](const DownloadTask& task) {
        switch (task.status) {
            case DownloadStatus::Pending: ++status.pending; break;
            case DownloadStatus::Downloading: ++status.downloading; break;
            case DownloadStatus::Paused: ++status.paused; break;
            case DownloadStatus::Error: ++status.error; break;
            case DownloadStatus::Completed:
            case DownloadStatus::Deleted: break;
        }
    });
    co_return response::Status{.status = std::move(status)};
}

asio::awaitable<Response> Host::handle(request::Shutdown /*shutdown*/) { co_return ok("shutting down"); }

asio::awaitable<Response> Host::handle(request::Add add) {
    Downloads& downloads = engine_.downloads();
    // AddRequest takes an empty text as "none", so a folder that is given is resolved here.
    const auto folder = namedFolder(downloads.config(), add.folder);
    if (!folder) co_return folder.error();
    std::string folder_id = folder->value_or(std::string());
    if (!add.folder && options_.default_folder) folder_id = options_.default_folder();
    auto report = co_await downloads.add({.urls = {std::move(add.url)},
                                          .folder_id = std::move(folder_id),
                                          .referrer = std::move(add.referrer),
                                          .headers = std::move(add.headers),
                                          .immediate = add.immediate,
                                          .expand = !add.no_expand,
                                          .may_start = options_.may_start});
    if (!report) co_return invalidInput(report.error().message);
    co_return response::Added{.added = std::move(report->added), .skipped = std::move(report->skipped)};
}

asio::awaitable<Response> Host::handle(request::List list) {
    const Downloads& downloads = engine_.downloads();
    const auto folder = namedFolder(downloads.config(), list.folder);
    if (!folder) co_return folder.error();
    std::vector<DownloadTask> tasks;
    downloads.visitTasks([&](const DownloadTask& task) {
        if (*folder && task.folder_id != **folder) return;
        if (list.statuses.empty() || std::ranges::contains(list.statuses, task.status)) tasks.push_back(task);
    });
    co_return response::Tasks{.tasks = std::move(tasks)};
}

asio::awaitable<Response> Host::handle(request::Get get) {
    const Downloads& downloads = engine_.downloads();
    if (const DownloadTask* task = downloads.task(get.id)) co_return response::Task{.task = *task};
    if (const DownloadTask* task = downloads.historyTask(get.id)) {
        co_return response::Task{.task = *task, .in_history = true};
    }
    co_return notFound();
}

asio::awaitable<Response> Host::handle(request::Start start) {
    Downloads& downloads = engine_.downloads();
    const DownloadTask* task = downloads.task(start.id);
    if (!task) co_return notFound();
    const std::string name = task->filename;
    const std::expected<StartOutcome, Error> started = co_await downloads.start(start.id);
    // It can have finished while the command waited.
    if (!downloads.task(start.id)) co_return notFound();
    if (!started) co_return failure(ErrorCode::Internal, started.error().message);
    switch (*started) {
        case StartOutcome::Started: co_return ok("Started download: " + name);
        case StartOutcome::AlreadyRunning: co_return ok("Download already running: " + name);
        case StartOutcome::Busy: break;
    }
    co_return ok("Download is busy (being started or modified): " + name);
}

asio::awaitable<Response> Host::handle(request::Pause pause) {
    Downloads& downloads = engine_.downloads();
    const DownloadTask* task = downloads.task(pause.id);
    if (!task) co_return notFound();
    const std::string name = task->filename;
    const std::expected<void, Busy> paused = co_await downloads.pause(pause.id);
    if (!paused) co_return invalidInput(paused.error().message());
    if (!downloads.task(pause.id)) co_return notFound();
    co_return ok("Paused download: " + name);
}

asio::awaitable<Response> Host::handle(request::Remove remove) {
    // Nothing is removed for a download that is not there, also one that finishes while the command waits.
    const auto removed = co_await engine_.downloads().remove({remove.id});
    const std::expected<std::optional<DownloadTask>, Busy>& result = removed.front();
    if (!result) co_return invalidInput(result.error().message());
    if (!*result) co_return notFound();
    co_return ok("Removed download: " + (*result)->filename);
}

asio::awaitable<Response> Host::handle(request::StartAll start_all) {
    Downloads& downloads = engine_.downloads();
    auto folder = namedFolder(downloads.config(), start_all.folder);
    if (!folder) co_return folder.error();
    const BatchCounts counts = co_await downloads.startAll(
            {.folder_id = std::move(*folder), .statuses = {DownloadStatus::Pending, DownloadStatus::Paused}});
    co_return ok(std::format("Started {} download(s)", counts.done));
}

asio::awaitable<Response> Host::handle(request::PauseAll pause_all) {
    Downloads& downloads = engine_.downloads();
    auto folder = namedFolder(downloads.config(), pause_all.folder);
    if (!folder) co_return folder.error();
    const BatchCounts counts = co_await downloads.pauseAll(std::move(*folder));
    co_return ok(std::format("Paused {} download(s)", counts.done));
}

asio::awaitable<Response> Host::handle(request::Modify modify) {
    std::expected<DownloadTask, EditError> edited = engine_.downloads().editHeaders(modify.id, modify.edit);
    if (!edited) {
        const bool missing = edited.error().kind == EditError::Kind::NotFound;
        co_return failure(missing ? ErrorCode::NotFound : ErrorCode::InvalidInput, std::move(edited.error().message));
    }
    co_return response::Task{.task = std::move(*edited)};
}

asio::awaitable<Response> Host::handle(request::Wait wait) {
    const Downloads& downloads = engine_.downloads();
    using Clock = std::chrono::steady_clock;
    // A longer time, which the clock may not hold, is no limit.
    constexpr uint64_t kLongest = 100ULL * 365 * 24 * 60 * 60;
    const Clock::time_point deadline =
            wait.timeout_secs && *wait.timeout_secs < kLongest
                    ? Clock::now() + std::chrono::seconds(static_cast<std::chrono::seconds::rep>(*wait.timeout_secs))
                    : Clock::time_point::max();
    // Cancelled by every event of this download that can end the wait.
    const auto timer = std::make_shared<asio::steady_timer>(co_await asio::this_coro::executor, deadline);
    const Subscription subscription = engine_.downloads().subscribe([timer, id = wait.id](const DownloadEvent& event) {
        if (event.id == id && event.kind != DownloadEvent::Kind::Progress) timer->cancel();
    });
    // No event can come between a look and the wait that follows it, so none is missed. A cancellation of this
    // coroutine ends it at that wait.
    for (;;) {
        if (std::optional<FinalState> state = finalState(downloads, wait.id)) {
            co_return response::Waited{.outcome = state->outcome, .task = std::move(state->task)};
        }
        if (Clock::now() >= deadline) co_return response::Waited{.outcome = WaitOutcome::Timeout};
        co_await timer->async_wait(asio::as_tuple(asio::use_awaitable));
    }
}

asio::awaitable<Response> Host::handle(request::ReloadScripts /*reload*/) {
    Hooks* const hooks = engine_.hooks();
    if (!hooks) co_return failure(ErrorCode::Unsupported, "scripts are not enabled");
    const std::expected<void, Error> reloaded = co_await hooks->reload();
    if (reloaded) co_return ok("Scripts reloaded");
    // A script that fails does not stop the others.
    co_return failure(ErrorCode::Internal,
                      std::format("scripts reloaded with errors; {} (scripts that loaded successfully remain active)",
                                  reloaded.error().message));
}

asio::awaitable<Response> Host::handle(request::SetScriptEnabled set_enabled) {
    const std::string& name = set_enabled.name;
    // The name is that of a file in the scripts directory.
    if (name.empty() || name.find_first_of("/\\") != std::string::npos) {
        co_return invalidInput(std::format("invalid script name: \"{}\"", name));
    }
    // The name as the file has it, which the switches are looked up with. Written on the Store thread, and read when
    // the change has ended.
    const auto found = std::make_shared<std::string>();
    const auto change = [dir = options_.config_dir, name, enabled = set_enabled.enabled,
                         found](Config& config) -> std::expected<void, ConfigError> {
        const std::optional<std::string> file = findScript(scriptsDirectory(dir, config.scripts), name);
        if (!file) return std::unexpected(ConfigError{ConfigError::Kind::NotFound, "script not found: " + name});
        *found = *file;
        config.scripts.files[*found] = enabled;
        return {};
    };
    auto updated = co_await engine_.downloads().updateConfig(change);
    if (!updated) {
        if (updated.error().kind == ConfigError::Kind::NotFound) co_return notFound(updated.error().message);
        if (updated.error().kind == ConfigError::Kind::NotSaved) {
            co_return failure(ErrorCode::Internal, "failed to save config: " + updated.error().message);
        }
        co_return invalidInput(std::move(updated.error().message));
    }
    co_return ok(std::format("{} script: {}", set_enabled.enabled ? "Enabled" : "Disabled", *found));
}

asio::awaitable<Response> Host::handle(request::Move move) {
    Downloads& downloads = engine_.downloads();
    if (!downloads.task(move.id)) co_return notFound();
    const std::string id = move.id.text();

    if (std::holds_alternative<move_op::ToTop>(move.op)) {
        const auto moved = downloads.moveToTop(move.id);
        if (!moved) co_return notFound(moved.error().message);
        co_return ok(std::format("Moved download {} to top of queue", id));
    }
    if (std::holds_alternative<move_op::ToBottom>(move.op)) {
        const auto moved = downloads.moveToBottom(move.id);
        if (!moved) co_return notFound(moved.error().message);
        co_return ok(std::format("Moved download {} to bottom of queue", id));
    }
    if (const auto* before = std::get_if<move_op::Before>(&move.op)) {
        if (!downloads.task(before->id)) co_return notFound("Target download not found");
        const auto moved = downloads.moveBefore(move.id, before->id);
        if (!moved) co_return invalidInput(moved.error().message);
        co_return ok(std::format("Moved download {} before {}", id, before->id.text()));
    }
    const std::string& named = std::get<move_op::Folder>(move.op).folder;
    const std::optional<std::string> folder_id = resolveFolderId(downloads.config(), named);
    if (!folder_id) co_return invalidInput(std::format("Folder '{}' not found", named));
    const auto moved = co_await downloads.moveToFolder(move.id, *folder_id);
    // It can have finished while the command waited.
    if (!downloads.task(move.id)) co_return notFound();
    if (!moved) co_return invalidInput(moved.error().message);
    co_return ok(std::format("Moved download {} to folder '{}'", id, *folder_id));
}

asio::awaitable<Response> Host::handle(request::Priority priority) {
    const auto set = engine_.downloads().setPriority(priority.id, priority.priority);
    if (!set) co_return notFound(set.error().message);
    co_return ok(std::format("Set priority to {} for download {}", priority.priority, priority.id.text()));
}

asio::awaitable<Response> Host::handle(request::ConfigGet config_get) {
    auto value = getConfigValue(engine_.downloads().config(), config_get.key);
    if (!value) co_return invalidInput(value.error().message);
    co_return response::Value{.value = std::move(*value)};
}

asio::awaitable<Response> Host::handle(request::ConfigSet config_set) {
    // The change runs on the Store thread, so it owns what it uses.
    const auto change = [key = config_set.key,
                         value = config_set.value](Config& config) -> std::expected<void, ConfigError> {
        const auto set = setConfigValue(config, key, value);
        if (!set) return std::unexpected(ConfigError{ConfigError::Kind::Refused, set.error().message});
        return {};
    };
    auto updated = co_await engine_.downloads().updateConfig(change);
    if (!updated) {
        if (updated.error().kind == ConfigError::Kind::NotSaved) {
            co_return failure(ErrorCode::Internal, "failed to save config: " + updated.error().message);
        }
        co_return invalidInput(std::move(updated.error().message));
    }
    co_return ok(std::format("Configuration updated: {} = {} (the running host may apply this only after a restart)",
                             config_set.key, config_set.value));
}

}  // namespace dwso
