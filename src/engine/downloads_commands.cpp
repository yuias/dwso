// The commands on records and on several tasks at once, and the auto start. The runs are in downloads.cpp.

#include <algorithm>
#include <asio/awaitable.hpp>
#include <asio/post.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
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
#include "engine/downloads.h"
#include "engine/queue.h"
#include "engine/slots.h"
#include "engine/store.h"
#include "model/url.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/naming.h"
#include "model/settings.h"
#include "model/task.h"
#include "model/task_edit.h"

namespace dwso {
namespace {

std::unexpected<EditError> refused(EditError::Kind kind, std::string message) {
    return std::unexpected(EditError{.kind = kind, .message = std::move(message)});
}

}  // namespace

asio::awaitable<std::expected<AddReport, Error>> Downloads::add(AddRequest request) {
    thread_.check();
    std::optional<std::string> folder_id = request.folder_id.empty() ? std::optional(defaultFolderId(config_))
                                                                     : resolveFolderId(config_, request.folder_id);
    if (!folder_id) co_return std::unexpected(Error{"unknown folder"});

    AddReport added;
    for (const std::string& url : request.urls) {
        const std::vector<std::string> expanded = request.expand ? expandUrl(url) : std::vector{url};
        // A range that cannot be expanded is not queued as it is written either.
        if (expanded.empty()) added.skipped.push_back({.url = url, .reason = "invalid_url"});
        for (const std::string& each : expanded) {
            if (!isDownloadUrl(each)) {
                added.skipped.push_back({.url = each, .reason = "invalid_url"});
                continue;
            }
            DownloadTask task = newTask(each, *folder_id, config_, now());
            for (const Header& header : request.headers) setHeader(task, header.name, header.value);
            if (request.referrer) setHeader(task, "Referer", *request.referrer);
            addRecord(std::move(task), request.immediate, request.may_start, added);
        }
    }
    co_return added;
}

asio::awaitable<AddReport> Downloads::addTask(DownloadTask task) {
    thread_.check();
    AddReport added;
    if (queue_.find(task.id)) {
        added.skipped.push_back({.url = task.url, .reason = "duplicate"});
        co_return added;
    }
    task.folder_id = shownFolder(task.folder_id);
    if (task.status == DownloadStatus::Downloading) {
        task.status = DownloadStatus::Paused;
    } else if (task.status == DownloadStatus::Completed || task.status == DownloadStatus::Deleted) {
        task.status = DownloadStatus::Pending;
    }
    task.filename = sanitizeFilename(task.filename);
    if (task.filename_settled && !keepsPart(task)) forgetPart(task);
    addRecord(std::move(task), false, true, added);
    co_return added;
}

std::string Downloads::shownFolder(const std::string& folder_id) const {
    return config_.folders.contains(folder_id) ? folder_id : defaultFolderId(config_);
}

bool Downloads::keepsPart(const DownloadTask& task) {
    const std::filesystem::path directory = saveDirectory(config_, task);
    // The configuration or the folder of the task may have changed while it was out of the queue. The entry stays,
    // because the record may be refused as a duplicate and come back once more.
    const auto removed = removed_from_.find(task.id);
    if (removed != removed_from_.end() && !samePath(removed->second, directory)) return false;

    // Another record may have taken the name meanwhile, when the file was deleted by hand. Its file must not be
    // continued or emptied.
    const std::string name = toLowercase(task.filename);
    const auto holdsName = [&](const DownloadTask& other) {
        return other.id != task.id && toLowercase(other.filename) == name &&
               samePath(saveDirectory(config_, other), directory);
    };
    const bool queued = std::ranges::any_of(
            queue_.all(), [&](const DownloadTask& other) { return other.filename_settled && holdsName(other); });
    return !queued && std::ranges::none_of(history_.all(), [&](const DownloadTask& other) {
        return other.status == DownloadStatus::Completed && holdsName(other);
    });
}

void Downloads::addRecord(DownloadTask task, bool immediate, bool may_start, AddReport& report) {
    const auto folder = config_.folders.find(task.folder_id);
    const bool known = folder != config_.folders.end();
    if (known && folder->second.prevent_duplicate_url && queue_.containsUrl(task.folder_id, task.url)) {
        report.skipped.push_back({.url = task.url, .reason = "duplicate"});
        return;
    }
    const bool auto_start = known && folder->second.auto_start_downloads;

    AddedTask entry{.id = task.id, .url = task.url, .folder_id = task.folder_id};
    queue_.add(std::move(task));
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Added, .id = entry.id});
    if (may_start && (immediate || auto_start)) {
        // A start that the folder asks for is not one of the user, and keeps the count of retries.
        const auto started = startRun(entry.id, immediate);
        entry.started = started.has_value();
        // The task stays queued.
        if (!started) entry.start_error = started.error().message;
    }
    report.added.push_back(std::move(entry));
}

asio::awaitable<BatchCounts> Downloads::startAll(StartFilter filter) {
    thread_.check();
    std::vector<LineEntry> chosen;
    for (const DownloadTask& task : queue_.all()) {
        const bool finished = task.status == DownloadStatus::Completed || task.status == DownloadStatus::Deleted;
        if (finished || !std::ranges::contains(filter.statuses, task.status)) continue;
        if (filter.folder_id && task.folder_id != *filter.folder_id) continue;
        chosen.push_back({.folder = task.folder_id, .id = task.id, .created_at = task.created_at});
    }

    BatchCounts counts;
    // Folder by folder, the first one would take every free slot.
    for (const Uuid id : lineOrder(chosen)) {
        const std::expected<StartOutcome, Error> started = startRun(id, true);
        if (!started) {
            ++counts.refused;
            report(LogLevel::Warn, std::format("cannot start download {}: {}", id.text(), started.error().message));
        } else if (*started == StartOutcome::Started) {
            ++counts.done;
        } else if (*started == StartOutcome::Busy) {
            ++counts.busy;
        }
    }
    co_return counts;
}

asio::awaitable<std::vector<std::expected<bool, Busy>>> Downloads::pauseRunning(std::vector<Uuid> ids) {
    thread_.check();
    std::vector<std::expected<bool, Busy>> results(ids.size(), false);
    std::vector<std::shared_ptr<RunEnd>> ends(ids.size());
    std::vector<std::shared_ptr<RunEnd>> stopping;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (!runs_.contains(ids[i])) continue;
        ends[i] = requestStop(ids[i], {.kind = StopKind::Pause});
        stopping.push_back(ends[i]);
    }
    co_await waitFor(std::move(stopping), settings_.claim_wait);
    for (size_t i = 0; i < ids.size(); ++i) {
        if (!ends[i]) continue;
        if (!ends[i]->done) {
            results[i] = std::unexpected(Busy{ids[i]});
        } else if (ends[i]->stopped && ends[i]->stopped->kind == StopKind::Pause) {
            results[i] = true;
        } else if (ends[i]->stopped && ends[i]->stopped->kind == StopKind::Move) {
            // A move outranked the pause, so the task is paused where it is now.
            results[i] = pauseIdle(ids[i]);
        }
    }
    co_return results;
}

asio::awaitable<BatchCounts> Downloads::pauseAll(std::optional<std::string> folder_id) {
    thread_.check();
    std::vector<Uuid> ids;
    for (const auto& [id, run] : runs_) {
        if (run.phase == RunPhase::Finishing) continue;
        if (folder_id && record(id).folder_id != *folder_id) continue;
        ids.push_back(id);
    }
    BatchCounts counts;
    for (const std::expected<bool, Busy>& paused : co_await pauseRunning(std::move(ids))) {
        if (!paused) {
            ++counts.busy;
            report(LogLevel::Warn, paused.error().message());
        } else if (*paused) {
            ++counts.done;
        }
    }
    co_return counts;
}

DownloadTask* Downloads::queuedTask(Uuid id) {
    const auto run = runs_.find(id);
    if (run != runs_.end() && run->second.phase == RunPhase::Finishing) return nullptr;
    return queue_.find(id);
}

void Downloads::reordered(const std::string& folder_id, Uuid id) {
    slots_.reorder(folder_id, queue_.order(folder_id));
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Changed, .id = id});
}

std::expected<void, Error> Downloads::moveToTop(Uuid id) {
    thread_.check();
    const DownloadTask* task = queuedTask(id);
    if (!task) return std::unexpected(Error{"Download not found"});
    const std::string folder_id = task->folder_id;
    queue_.moveToTop(id);
    reordered(folder_id, id);
    return {};
}

std::expected<void, Error> Downloads::moveToBottom(Uuid id) {
    thread_.check();
    const DownloadTask* task = queuedTask(id);
    if (!task) return std::unexpected(Error{"Download not found"});
    const std::string folder_id = task->folder_id;
    queue_.moveToBottom(id);
    reordered(folder_id, id);
    return {};
}

std::expected<void, Error> Downloads::moveBefore(Uuid id, Uuid before) {
    thread_.check();
    const DownloadTask* task = queuedTask(id);
    if (!task) return std::unexpected(Error{"Download not found"});
    const std::string folder_id = task->folder_id;
    if (!queue_.moveBefore(id, before)) return std::unexpected(Error{"Download not found"});
    reordered(folder_id, id);
    return {};
}

std::expected<void, Error> Downloads::setPriority(Uuid id, int32_t priority) {
    thread_.check();
    DownloadTask* task = queuedTask(id);
    if (!task) return std::unexpected(Error{"Download not found"});
    task->priority = priority;
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Changed, .id = id});
    return {};
}

std::expected<DownloadTask, EditError> Downloads::editHeaders(Uuid id, const HeaderEdit& edit) {
    thread_.check();
    if (runs_.contains(id)) {
        return refused(EditError::Kind::Busy,
                       std::format("download {} is downloading; pause the download first", id.text()));
    }
    DownloadTask* task = queue_.find(id);
    if (!task) return refused(EditError::Kind::NotFound, "Download not found");
    applyHeaderEdit(*task, edit);
    DownloadTask edited = *task;
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Changed, .id = id});
    return edited;
}

std::expected<void, EditError> Downloads::setSavePath(Uuid id, std::string path) {
    thread_.check();
    if (runs_.contains(id)) {
        return refused(EditError::Kind::Busy, std::format("download {} is busy; pause the download first", id.text()));
    }
    DownloadTask* task = queue_.find(id);
    if (!task) return refused(EditError::Kind::NotFound, "Download not found");
    if (task->status != DownloadStatus::Pending && task->status != DownloadStatus::Paused &&
        task->status != DownloadStatus::Error) {
        return refused(EditError::Kind::InvalidStatus, "cannot change path of an active or completed download");
    }
    if (samePath(pathFromText(task->save_path), pathFromText(path))) return {};
    task->save_path = std::move(path);
    forgetPart(*task);
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Changed, .id = id});
    return {};
}

std::expected<void, EditError> Downloads::setUserFilename(Uuid id, std::string_view name) {
    thread_.check();
    if (name.empty() || sanitizeFilename(name) != name) {
        return refused(EditError::Kind::InvalidName, "invalid file name");
    }
    if (runs_.contains(id)) {
        return refused(EditError::Kind::Busy, std::format("download {} is busy; pause the download first", id.text()));
    }
    DownloadTask* task = queue_.find(id);
    if (!task) return refused(EditError::Kind::NotFound, "Download not found");
    if (!neverStarted(*task)) {
        return refused(EditError::Kind::AlreadyStarted,
                       "the file name cannot be changed once the download has started");
    }
    dwso::setUserFilename(*task, name);
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Changed, .id = id});
    return {};
}

void Downloads::addToHistory(DownloadTask task) {
    thread_.check();
    const Uuid id = task.id;
    if (history_.add(std::move(task))) emit({.kind = DownloadEvent::Kind::Changed, .id = id});
}

std::optional<DownloadTask> Downloads::removeFromHistory(Uuid id) {
    thread_.check();
    std::optional<DownloadTask> task = history_.take(id);
    if (task) emit({.kind = DownloadEvent::Kind::Changed, .id = id});
    return task;
}

void Downloads::clearHistory() {
    thread_.check();
    history_.clear();
    emit({.kind = DownloadEvent::Kind::Changed});
}

asio::awaitable<std::expected<void, ConfigError>> Downloads::updateConfig(
        std::function<std::expected<void, ConfigError>(Config&)> change) {
    thread_.check();
    std::expected<Config, ConfigError> updated = co_await store_.updateConfig(std::move(change));
    if (!updated) co_return std::unexpected(std::move(updated.error()));
    makeCurrent(std::move(*updated), false);
    co_return std::expected<void, ConfigError>{};
}

asio::awaitable<std::expected<void, ConfigError>> Downloads::reloadConfig() {
    thread_.check();
    if (hasRuns()) {
        co_return std::unexpected(
                ConfigError{.kind = ConfigError::Kind::Busy, .message = "downloads are running; pause them first"});
    }
    std::expected<ReloadedConfig, ConfigError> reloaded = co_await store_.reloadConfig();
    if (!reloaded) co_return std::unexpected(std::move(reloaded.error()));
    if (reloaded->save_error) {
        report(LogLevel::Error, std::format("cannot save the folder added to config.toml: {}", *reloaded->save_error));
    }
    for (const std::string& problem : lookProblems(reloaded->config.gui)) {
        report(LogLevel::Warn, "config.toml: " + problem);
    }
    makeCurrent(std::move(reloaded->config), true);
    folders_known_ = true;
    co_return std::expected<void, ConfigError>{};
}

void Downloads::makeCurrent(Config next, bool reloaded) {
    const Config before = std::exchange(config_, std::move(next));
    // The stand-in for a file that did not load never said where a part is, so nothing is compared with it.
    placeRecords(folders_known_ ? before : config_, reloaded);
    // A raised limit starts waiting downloads; a lowered one stops none.
    begin(slots_.setLimits(limitsOf(config_)));
    scheduleSave();
    emit({.kind = DownloadEvent::Kind::Changed});
}

void Downloads::placeRecords(const Config& before, bool adopt) {
    // The ids first, because a move changes the queue.
    std::vector<Uuid> ids;
    queue_.visit([&ids](const DownloadTask& task) { ids.push_back(task.id); });
    size_t adopted = 0;
    for (const Uuid id : ids) {
        const auto run = runs_.find(id);
        if (run != runs_.end() && run->second.phase == RunPhase::Finishing) continue;
        // A part is only where it was written. Looked for in another directory, an unrelated file of its name would be
        // taken as the part.
        const std::filesystem::path directory = saveDirectory(before, record(id));
        if (adopt && shownFolder(record(id).folder_id) != record(id).folder_id) {
            DownloadTask moved = *queue_.take(id);
            moved.folder_id = shownFolder(moved.folder_id);
            queue_.add(std::move(moved));
            ++adopted;
        }
        if (samePath(directory, saveDirectory(config_, record(id)))) continue;
        if (run != runs_.end() && run->second.attempting) {
            // The attempt keeps the directory that it began with.
            run->second.directory_changed = true;
        } else if (record(id).filename_settled) {
            forgetPart(record(id));
        }
    }
    if (adopted > 0) {
        report(LogLevel::Warn,
               std::format("moved {} download(s) of folders that config.toml does not have to the default folder",
                           adopted));
    }
}

void Downloads::scheduleSweep() {
    if (!settings_.auto_start || std::exchange(sweep_scheduled_, true)) return;
    // Posted, so that nothing is started in the middle of a command or of an event.
    asio::post(engine_, [this, alive = std::weak_ptr(alive_)] {
        if (alive.expired()) return;
        sweep_scheduled_ = false;
        startPending();
    });
}

void Downloads::startPending() {
    if (closing_) return;
    const bool with_recovered = !std::exchange(swept_, true);
    std::vector<LineEntry> chosen;
    for (const DownloadTask& task : queue_.all()) {
        const auto folder = config_.folders.find(task.folder_id);
        if (folder == config_.folders.end() || !folder->second.auto_start_downloads) continue;
        const bool recovered = with_recovered && std::ranges::contains(recovered_, task.id);
        if (task.status != DownloadStatus::Pending && !recovered) continue;
        chosen.push_back({.folder = task.folder_id, .id = task.id, .created_at = task.created_at});
    }
    for (const Uuid id : lineOrder(chosen)) {
        const std::expected<StartOutcome, Error> started = startRun(id, false);
        if (!started) {
            report(LogLevel::Warn, std::format("cannot start download {}: {}", id.text(), started.error().message));
        }
    }
}

}  // namespace dwso
