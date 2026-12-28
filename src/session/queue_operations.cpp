#include "session/queue_operations.h"

#include <algorithm>
#include <asio/awaitable.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/uuid.h"
#include "contract/refusal.h"
#include "engine/store.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task_edit.h"
#include "session/settings_operations.h"

namespace dwso {
namespace {

// What of a batch is to be told: the downloads that another command held, else those whose start was refused.
std::optional<Notice> failureNotice(const BatchCounts& counts) {
    if (counts.busy > 0) return notice::Busy{.count = counts.busy};
    if (counts.refused > 0) return notice::NotStarted{.count = counts.refused};
    return std::nullopt;
}

struct Place {
    Uuid id{};
    bool target = false;
};

}  // namespace

QueueOperations::Result QueueOperations::add(FoundUrls found, std::string folder, std::string referrer) {
    thread_.check();
    if (found.urls.empty() && found.summary.invalid_ranges == 0) {
        co_return notice::NoUrl{.skipped_files = found.skipped_files, .too_large = found.too_large};
    }
    const auto configured = downloads_.config().folders.find(folder);
    if (configured == downloads_.config().folders.end()) {
        co_return notice::Failed{.refusal = {.kind = Refusal::Kind::FolderNotFound, .detail = folder}};
    }
    notice::Added added{.folder = configured->second.name.empty() ? folder : configured->second.name,
                        .summary = std::move(found.summary),
                        .skipped_files = found.skipped_files,
                        .too_large = found.too_large};
    // The folder was found just now, which is the only reason for which an add fails.
    AddRequest request{.urls = std::move(found.urls), .folder_id = std::move(folder), .expand = false};
    if (!referrer.empty()) request.referrer = std::move(referrer);
    const AddReport report = (co_await stopped_.after(downloads_.add(std::move(request)))).value();
    added.summary.added = report.added.size();
    added.summary.duplicates =
            static_cast<size_t>(std::ranges::count(report.skipped, "duplicate", &SkippedUrl::reason));
    for (const AddedTask& task : report.added) {
        if (task.start_error) added.summary.start_errors.push_back(*task.start_error);
    }
    if (report.added.empty()) co_return added;
    co_return co_await saved(std::move(added));
}

QueueOperations::Result QueueOperations::changeFolder(std::vector<Uuid> targets, std::string folder) {
    thread_.check();
    size_t moved = 0;
    size_t busy = 0;
    size_t failed = 0;
    for (const Uuid id : targets) {
        const std::expected<void, Error> result = co_await stopped_.after(downloads_.moveToFolder(id, folder));
        if (result) {
            ++moved;
            continue;
        }
        log_(LogLevel::Warn, std::format("cannot move download {}: {}", id.text(), result.error().message));
        // The error does not tell by its type whether the run did not end in time, which leaves the run.
        ++(downloads_.runState(id) == RunState::Idle ? failed : busy);
    }
    std::optional<Notice> notice;
    if (busy > 0) {
        notice = notice::Busy{.count = busy};
    } else if (failed > 0) {
        notice = notice::NotMoved{.count = failed};
    }
    if (moved == 0) co_return notice;
    co_return co_await saved(std::move(notice));
}

QueueOperations::Result QueueOperations::edit(intent::EditItems items) {
    thread_.check();
    size_t skipped = 0;
    bool changed = false;
    for (const Uuid id : items.targets) {
        // Whether the change was made.
        const auto take = [&](const auto& result) {
            if (result) {
                changed = true;
                return true;
            }
            ++skipped;
            log_(LogLevel::Warn, std::format("cannot edit download {}: {}", id.text(), result.error().message));
            return false;
        };
        if (items.referrer) {
            HeaderEdit headers;
            if (items.referrer->empty()) {
                headers.clear_referrer = true;
            } else {
                headers.referrer = *items.referrer;
            }
            if (!take(downloads_.editHeaders(id, headers))) continue;
        }
        if (items.save_path && !take(downloads_.setSavePath(id, *items.save_path))) continue;
        if (items.filename) take(downloads_.setUserFilename(id, *items.filename));
    }
    std::optional<Notice> notice;
    if (skipped > 0) notice = notice::Skipped{.count = skipped};
    if (!changed) co_return notice;
    co_return co_await saved(std::move(notice));
}

QueueOperations::Result QueueOperations::toggle(std::optional<Uuid> reference, std::vector<Uuid> targets) {
    thread_.check();
    if (targets.empty()) co_return std::nullopt;
    BatchCounts counts;
    if (reference && downloads_.runState(*reference) != RunState::Idle) {
        // Those without a run are left as they are.
        for (const auto& paused : co_await stopped_.after(downloads_.pauseRunning(std::move(targets)))) {
            if (paused) continue;
            ++counts.busy;
            log_(LogLevel::Warn, paused.error().message());
        }
    } else {
        counts = co_await startEach(std::move(targets),
                                    {DownloadStatus::Pending, DownloadStatus::Paused, DownloadStatus::Error});
    }
    co_return co_await saved(failureNotice(counts));
}

QueueOperations::Result QueueOperations::retry(std::vector<Uuid> targets) {
    thread_.check();
    if (targets.empty()) co_return std::nullopt;
    const BatchCounts counts = co_await startEach(std::move(targets), {DownloadStatus::Error});
    co_return co_await saved(failureNotice(counts));
}

asio::awaitable<BatchCounts> QueueOperations::startEach(std::vector<Uuid> targets,
                                                        std::vector<DownloadStatus> statuses) {
    BatchCounts counts;
    for (const Uuid id : targets) {
        const DownloadTask* task = downloads_.task(id);
        if (!task || !std::ranges::contains(statuses, task->status)) continue;
        const std::expected<StartOutcome, Error> started = co_await stopped_.after(downloads_.start(id));
        if (!started) {
            // It can have finished while the start waited.
            if (!downloads_.task(id)) continue;
            ++counts.refused;
            log_(LogLevel::Warn, std::format("cannot start download {}: {}", id.text(), started.error().message));
        } else if (*started == StartOutcome::Started) {
            ++counts.done;
        } else if (*started == StartOutcome::Busy) {
            ++counts.busy;
        }
    }
    co_return counts;
}

QueueOperations::Result QueueOperations::deleteTasks(std::vector<Uuid> targets) {
    thread_.check();
    if (targets.empty()) co_return std::nullopt;
    co_return co_await saved(co_await deleteBatch(std::move(targets)));
}

QueueOperations::Result QueueOperations::deleteFolderTasks(std::string folder) {
    thread_.check();
    co_return co_await saved(co_await deleteBatch(idsOf(folder)));
}

asio::awaitable<QueueOperations::FolderRemoval> QueueOperations::deleteFolder(std::string folder) {
    thread_.check();
    const auto configured = downloads_.config().folders.find(folder);
    if (configured == downloads_.config().folders.end()) {
        co_return FolderRemoval{
                .notice = notice::Failed{.refusal = {.kind = Refusal::Kind::FolderNotFound, .detail = folder}}};
    }
    if (configured->second.name == kDefaultFolderName) {
        co_return FolderRemoval{.notice = notice::Failed{.refusal = {.kind = Refusal::Kind::DefaultFolderDelete}}};
    }

    Removal removal = co_await removeEach(idsOf(folder));
    std::optional<Refusal> refusal;
    if (removal.busy > 0) {
        refusal = Refusal{.kind = Refusal::Kind::FolderBusy, .count = removal.busy};
    } else {
        const std::expected<void, ConfigError> updated = co_await stopped_.after(
                downloads_.updateConfig([folder](Config& config) -> std::expected<void, ConfigError> {
                    config.folders.erase(folder);
                    return {};
                }));
        if (!updated) {
            refusal = refusalOf(updated.error());
        } else {
            // A download that was added meanwhile would stay in a folder that no list shows.
            Removal late = co_await removeEach(idsOf(folder));
            std::ranges::move(late.deleted, std::back_inserter(removal.deleted));
        }
    }

    const bool changed = !removal.deleted.empty();
    keep(std::move(removal.deleted));
    FolderRemoval result{.removed = !refusal};
    if (refusal) result.notice = notice::Failed{.refusal = std::move(*refusal)};
    // The downloads can be gone although the folder stays.
    if (changed) result.notice = co_await saved(std::move(result.notice));
    co_return result;
}

QueueOperations::Result QueueOperations::deleteBatch(std::vector<Uuid> targets) {
    Removal removal = co_await removeEach(std::move(targets));
    keep(std::move(removal.deleted));
    if (removal.busy > 0) co_return notice::Busy{.count = removal.busy};
    co_return std::nullopt;
}

void QueueOperations::keep(std::vector<Deleted> batch) {
    if (batch.empty()) return;
    undo_.push_back(std::move(batch));
    if (undo_.size() > kMaxUndoBatches) undo_.pop_front();
}

std::vector<Uuid> QueueOperations::idsOf(const std::string& folder) const {
    std::vector<Uuid> ids;
    downloads_.visitTasks([&](const DownloadTask& task) {
        if (task.folder_id == folder) ids.push_back(task.id);
    });
    return ids;
}

asio::awaitable<QueueOperations::Removal> QueueOperations::removeEach(std::vector<Uuid> targets) {
    // In the order of the queue, which is the order in which they are put back, with where each of them stands.
    const std::set<Uuid> wanted(targets.begin(), targets.end());
    std::vector<Uuid> ids;
    std::map<Uuid, Uuid> behind;
    std::string folder;
    size_t unplaced = 0;  // the last of `ids` that no download of their folder has stayed behind yet
    downloads_.visitTasks([&](const DownloadTask& task) {
        if (task.folder_id != folder) {
            folder = task.folder_id;
            unplaced = 0;
        }
        if (wanted.contains(task.id)) {
            ids.push_back(task.id);
            ++unplaced;
            return;
        }
        for (; unplaced > 0; --unplaced) behind.emplace(ids[ids.size() - unplaced], task.id);
    });

    auto removed = co_await stopped_.after(downloads_.remove(ids));
    Removal removal;
    for (size_t i = 0; i < removed.size(); ++i) {
        if (!removed[i]) {
            ++removal.busy;
            log_(LogLevel::Warn, removed[i].error().message());
            continue;
        }
        if (!*removed[i]) continue;
        Deleted deleted{.task = std::move(**removed[i])};
        if (const auto next = behind.find(ids[i]); next != behind.end()) deleted.before = next->second;
        DownloadTask entry = deleted.task;
        // History shows what the list showed. The status that this depends on is overwritten here.
        entry.retry_count = retriesMade(entry);
        entry.status = DownloadStatus::Deleted;
        downloads_.addToHistory(std::move(entry));
        removal.deleted.push_back(std::move(deleted));
    }
    co_return removal;
}

QueueOperations::Result QueueOperations::undoDelete() {
    thread_.check();
    if (undo_.empty()) co_return std::nullopt;
    // Off the stack before it is put back: what is refused does not come back with a second undo.
    std::vector<Deleted> batch = std::move(undo_.back());
    undo_.pop_back();

    notice::Restored restored;
    for (Deleted& deleted : batch) {
        const Uuid id = deleted.task.id;
        const AddReport report = co_await stopped_.after(downloads_.addTask(std::move(deleted.task)));
        if (report.added.empty()) {
            ++restored.refused;
            continue;
        }
        ++restored.restored;
        if (report.added.front().start_error) ++restored.not_started;
        // Fails when that download is gone, or this one went to another folder; it stays at the end then.
        if (deleted.before) static_cast<void>(downloads_.moveBefore(id, *deleted.before));
        // Only the entry that the delete made: a run that has completed since has one of its own.
        const DownloadTask* entry = downloads_.historyTask(id);
        if (entry && entry->status == DownloadStatus::Deleted) downloads_.removeFromHistory(id);
    }
    if (restored.restored == 0) co_return restored;
    co_return co_await saved(restored);
}

QueueOperations::Result QueueOperations::reorder(std::vector<Uuid> targets, ReorderTo to) {
    thread_.check();
    const std::set<Uuid> wanted(targets.begin(), targets.end());
    std::map<std::string, std::vector<Place>> folders;
    downloads_.visitTasks([&](const DownloadTask& task) {
        folders[task.folder_id].push_back({.id = task.id, .target = wanted.contains(task.id)});
    });

    bool moved = false;
    const auto move = [&](const std::expected<void, Error>& result) {
        moved = true;
        // Of a download that is being recorded as completed.
        if (!result) log_(LogLevel::Warn, std::format("cannot move a download: {}", result.error().message));
    };
    for (auto& [folder, places] : folders) {
        switch (to) {
            case ReorderTo::Up:
                // Each target passes the row before it; one at the top, or behind a target that stays, stays.
                for (size_t i = 1; i < places.size(); ++i) {
                    if (!places[i].target || places[i - 1].target) continue;
                    move(downloads_.moveBefore(places[i].id, places[i - 1].id));
                    std::swap(places[i - 1], places[i]);
                }
                break;
            case ReorderTo::Down:
                for (size_t i = places.size(); i-- > 1;) {
                    if (!places[i - 1].target || places[i].target) continue;
                    move(i + 1 < places.size() ? downloads_.moveBefore(places[i - 1].id, places[i + 1].id)
                                               : downloads_.moveToBottom(places[i - 1].id));
                    std::swap(places[i - 1], places[i]);
                }
                break;
            case ReorderTo::Top:
                // Nothing to do when the targets are at the top already.
                if (std::ranges::is_partitioned(places, &Place::target)) break;
                // The last one first, so that each goes in front of those after it.
                for (size_t i = places.size(); i-- > 0;) {
                    if (places[i].target) move(downloads_.moveToTop(places[i].id));
                }
                break;
            case ReorderTo::Bottom:
                if (std::ranges::is_partitioned(places, [](const Place& place) { return !place.target; })) break;
                for (const Place& place : places) {
                    if (place.target) move(downloads_.moveToBottom(place.id));
                }
                break;
        }
    }
    if (!moved) co_return std::nullopt;
    co_return co_await saved(std::nullopt);
}

QueueOperations::Result QueueOperations::resumeAll() {
    thread_.check();
    const BatchCounts counts =
            co_await stopped_.after(downloads_.startAll({.statuses = {DownloadStatus::Paused, DownloadStatus::Error}}));
    co_return co_await saved(failureNotice(counts));
}

QueueOperations::Result QueueOperations::pauseAll() {
    thread_.check();
    const BatchCounts counts = co_await stopped_.after(downloads_.pauseAll(std::nullopt));
    co_return co_await saved(failureNotice(counts));
}

QueueOperations::Result QueueOperations::startFolder(std::string folder) {
    thread_.check();
    const BatchCounts counts = co_await stopped_.after(
            downloads_.startAll({.folder_id = std::move(folder), .statuses = {DownloadStatus::Pending}}));
    co_return co_await saved(failureNotice(counts));
}

QueueOperations::Result QueueOperations::stopFolder(std::string folder) {
    thread_.check();
    const BatchCounts counts = co_await stopped_.after(downloads_.pauseAll(std::move(folder)));
    co_return co_await saved(failureNotice(counts));
}

QueueOperations::Result QueueOperations::setMaxConcurrent(uint32_t limit) {
    thread_.check();
    const std::expected<void, ConfigError> updated = co_await stopped_.after(
            downloads_.updateConfig([limit](Config& config) -> std::expected<void, ConfigError> {
                config.download.max_concurrent = limit;
                return {};
            }));
    if (updated) co_return std::nullopt;
    co_return notice::Failed{.refusal = refusalOf(updated.error())};
}

void QueueOperations::clearHistory() {
    thread_.check();
    downloads_.clearHistory();
}

size_t QueueOperations::undoBatches() const {
    thread_.check();
    return undo_.size();
}

QueueOperations::Result QueueOperations::saved(std::optional<Notice> notice) {
    const std::expected<void, Error> written = co_await stopped_.after(downloads_.save());
    if (written) co_return notice;
    log_(LogLevel::Error, std::format("cannot save the queue: {}", written.error().message));
    co_return notice::SaveFailed{.error = written.error().message};
}

}  // namespace dwso
