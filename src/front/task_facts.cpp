#include "front/task_facts.h"

#include <algorithm>

#include "base/lowercase.h"
#include "model/header_rules.h"
#include "model/http_advice.h"

namespace dwso {

// The advice belongs to the last status, and only a status of an error has one: a download that lost its connection
// after a 200 is explained by its message alone.
std::optional<TaskError> errorOf(const DownloadTask& task) {
    if (!task.error_message) return std::nullopt;
    const long status = task.last_status_code.value_or(0);
    if (status < 400 || status >= 600) return TaskError{.text = *task.error_message};
    const HttpAdvice advice = httpAdvice(status);
    const std::string title = "HTTP " + std::to_string(status) + " - " + advice.title;
    return TaskError{.text = title + "  " + advice.advice, .title = title.size()};
}

ShownHeaders headersOf(const DownloadTask& task) {
    ShownHeaders out;
    std::vector<std::pair<std::string, std::string>> sorted;  // by the name without regard to case
    for (const auto& [name, value] : task.headers) {
        std::string lower = toLowercase(name);
        if (lower == "referer") {
            out.referrer = shownHeaderValue(name, value);
        } else {
            sorted.emplace_back(std::move(lower), name);
        }
    }
    std::ranges::sort(sorted);
    for (const auto& [lower, name] : sorted) {
        out.others.emplace_back(name, shownHeaderValue(name, task.headers.at(name)));
    }
    return out;
}

std::string_view statusTextId(const DownloadTask& task) {
    // It has no slot yet.
    if (task.status == DownloadStatus::Downloading && !task.started_at) return "gui-status-waiting";
    return statusTextId(task.status);
}

std::string_view statusTextId(DownloadStatus status) {
    switch (status) {
        case DownloadStatus::Pending: return "gui-status-pending";
        case DownloadStatus::Downloading: return "gui-status-downloading";
        case DownloadStatus::Paused: return "gui-status-paused";
        case DownloadStatus::Completed: return "gui-status-completed";
        case DownloadStatus::Error: return "gui-status-error";
        case DownloadStatus::Deleted: return "gui-status-deleted";
    }
    return "gui-status-pending";
}

Running running(const Snapshot& snapshot) {
    Running out;
    for (const FolderEntry& folder : snapshot.folders) {
        for (const Row& row : folder.rows) {
            if (row.shownStatus() != DownloadStatus::Downloading) continue;
            ++out.count;
            out.speed += row.speed.value_or(0);
        }
    }
    return out;
}

}  // namespace dwso
