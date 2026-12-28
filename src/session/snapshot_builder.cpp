#include "session/snapshot_builder.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "base/file.h"
#include "base/time.h"
#include "model/config.h"
#include "model/settings.h"
#include "model/task.h"

namespace dwso {
namespace {

// The whole seconds between two times; 0 when the second is not later. queue.json can have times so far apart that
// their difference does not fit into the signed count of a duration.
uint64_t secondsBetween(Timestamp from, Timestamp to) {
    if (to <= from) return 0;
    const uint64_t nanoseconds = static_cast<uint64_t>(to.time_since_epoch().count()) -
                                 static_cast<uint64_t>(from.time_since_epoch().count());
    return nanoseconds / std::nano::den;
}

// The record counts the failed attempts, the first one too. The one that ended a download in Error had no retry
// after it. A file can also have such a record without any attempt.
uint32_t retriesMade(const DownloadTask& task) {
    if (task.status == DownloadStatus::Error && task.retry_count > 0) return task.retry_count - 1;
    return task.retry_count;
}

Row rowOf(const Downloads& downloads, const DownloadTask& task, Timestamp now) {
    Row row{.id = task.id,
            .url = task.url,
            .name = task.filename,
            .status = task.status,
            .waiting = task.status == DownloadStatus::Downloading && !task.started_at,
            .in_flight = downloads.runState(task.id) != RunState::Idle,
            .size = task.size,
            .downloaded = task.downloaded,
            .speed = downloads.speed(task.id),
            .retries = retriesMade(task)};
    if (row.size && row.speed) {
        const uint64_t left = *row.size > row.downloaded ? *row.size - row.downloaded : 0;
        const double seconds = static_cast<double>(left) / *row.speed;
        // The size is what a server claims, so the time can be larger than the integer holds.
        constexpr double kTooLong = 0x1p63;
        row.remaining = seconds < kTooLong ? static_cast<uint64_t>(seconds) : std::numeric_limits<uint64_t>::max();
    }
    if (task.started_at && task.status == DownloadStatus::Downloading) {
        row.elapsed = secondsBetween(*task.started_at, now);
    } else if (task.started_at && task.completed_at && task.status == DownloadStatus::Completed) {
        row.elapsed = secondsBetween(*task.started_at, *task.completed_at);
    }
    return row;
}

}  // namespace

Snapshot buildSnapshot(const Downloads& downloads, const SnapshotInput& input, BuildCounts& counts) {
    ++counts.builds;
    const Config& config = downloads.config();
    Snapshot snapshot{.limit = downloads.limits().total,
                      .active = downloads.hasRuns(),
                      .undo_batches = input.undo_batches,
                      .skip_preview = config.general.skip_download_preview,
                      .gui = config.gui,
                      .keybindings = config.keybindings,
                      .translator = input.translator};

    for (const auto& [id, folder] : config.folders) {
        snapshot.folders.push_back({.id = id,
                                    .name = folder.name.empty() ? id : folder.name,
                                    .save_path = folder.save_path,
                                    .is_default = folder.name == kDefaultFolderName});
    }
    std::ranges::sort(snapshot.folders, [](const FolderEntry& left, const FolderEntry& right) {
        return std::tie(left.name, left.id) < std::tie(right.name, right.id);
    });
    std::map<std::string_view, size_t> places;
    for (size_t i = 0; i < snapshot.folders.size(); ++i) places.emplace(snapshot.folders[i].id, i);

    // A task of a folder that the configuration does not have is in no list.
    downloads.visitTasks([&](const DownloadTask& task) {
        const auto place = places.find(task.folder_id);
        if (place != places.end()) snapshot.folders[place->second].rows.push_back(rowOf(downloads, task, input.now));
    });
    for (const DownloadTask& task : downloads.history()) {
        snapshot.history.push_back(rowOf(downloads, task, input.now));
    }

    if (input.focus) {
        const DownloadTask* task = downloads.task(*input.focus);
        if (!task) task = downloads.historyTask(*input.focus);
        if (task) {
            snapshot.focused = FocusedTask{.task = *task, .directory = pathText(saveDirectory(config, *task))};
            ++counts.task_copies;
        }
    }
    return snapshot;
}

}  // namespace dwso
