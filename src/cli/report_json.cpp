#include "cli/report_json.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glaze/glaze.hpp>

#include "base/uuid.h"
#include "cli/report.h"
#include "model/completion_log.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/header_rules.h"
#include "model/json.h"
#include "model/messages.h"
#include "model/task.h"

namespace dwso {

// The objects that are written, with the keys in their order. Not an unnamed namespace: glaze finds
// the names of the members through a declaration that needs a type with linkage.
namespace json_wire {

struct Added {
    std::span<const AddedTask> added{};
    std::span<const SkippedUrl> skipped{};
};

struct Waited {
    std::string_view outcome{};
    std::optional<glz::raw_json> task = std::nullopt;
};

struct Referrer {
    std::string_view policy{};
    std::optional<std::string> custom = std::nullopt;
};

struct Download {
    std::string default_directory{};
    uint32_t max_concurrent = 0;
    std::optional<uint32_t> max_concurrent_per_folder = std::nullopt;
    std::optional<uint32_t> parallel_folder_count = std::nullopt;
    uint32_t retry_count = 0;
    uint64_t retry_delay_secs = 0;
    std::string user_agent{};
    Referrer referrer{};
    uint64_t claim_wait_ms = 0;
};

struct Scripts {
    bool enabled = false;
    std::string directory{};
    uint64_t timeout_secs = 0;
    std::map<std::string, bool> files{};
};

struct Folder {
    std::string name{};
    std::string save_path{};
    bool auto_date_directory = false;
    bool auto_start_downloads = false;
    bool prevent_duplicate_url = false;
    std::optional<bool> scripts_enabled = std::nullopt;
    std::optional<std::map<std::string, bool>> script_files = std::nullopt;
    std::optional<uint32_t> max_concurrent = std::nullopt;
    std::optional<std::string> user_agent = std::nullopt;
    std::optional<Referrer> referrer = std::nullopt;
    std::optional<std::map<std::string, std::string>> default_headers = std::nullopt;
};

struct Config {
    General general{};
    Download download{};
    Network network{};
    Scripts scripts{};
    Gui gui{};
    std::map<std::string, std::vector<std::string>> keybindings{};
    std::map<std::string, Folder> folders{};
};

struct ListedFolder {
    std::string id{};
    std::string name{};
    std::string save_path{};
    bool auto_date_directory = false;
    bool auto_start_downloads = false;
    std::optional<bool> scripts_enabled = std::nullopt;
    std::optional<uint32_t> max_concurrent = std::nullopt;
};

struct ShownFolder {
    std::string id{};
    std::string name{};
    std::string save_path{};
    bool auto_date_directory = false;
    bool auto_start_downloads = false;
    std::optional<bool> scripts_enabled = std::nullopt;
    std::optional<uint32_t> max_concurrent = std::nullopt;
    std::optional<std::string> user_agent = std::nullopt;
    std::map<std::string, std::string> default_headers{};
    std::optional<std::map<std::string, bool>> script_files = std::nullopt;
};

struct QueueCounts {
    uint64_t total = 0;
    uint64_t pending = 0;
    uint64_t downloading = 0;
    uint64_t paused = 0;
    uint64_t completed = 0;
    uint64_t error = 0;
};

struct Bytes {
    uint64_t total = 0;
    uint64_t downloaded = 0;
};

struct HistoryCounts {
    uint64_t completed = 0;
    uint64_t errors = 0;
    glz::raw_json avg_duration_secs{};
};

struct Stats {
    QueueCounts queue{};
    Bytes bytes{};
    HistoryCounts history{};
};

struct ManagerState {
    uint64_t total_tasks = 0;
    uint64_t active_downloads = 0;
    std::vector<Uuid> task_ids{};
};

struct FolderSlot {
    uint64_t total = 0;
    uint64_t active = 0;
    std::vector<Uuid> task_ids{};
};

struct QueueCheck {
    uint64_t total_tasks = 0;
    std::span<const std::string> issues{};
    bool is_valid = false;
};

struct Manifest {
    std::string_view name{};
    std::string_view description{};
    std::string_view path{};
    std::string_view type{};
    std::span<const std::string> allowed_origins{};
};

}  // namespace json_wire

namespace {

// The whole text is indented here, so that the parts which are written on their own are indented too. Writing to a
// string has no error to report.
std::string indented(const std::string& compact) { return glz::prettify_json<json::kPretty>(compact) + "\n"; }

// Without the unset members, as the records of queue.json.
template <class T>
std::string withoutUnset(const T& value) {
    return indented(glz::write<json::kCompact>(value).value());
}

// With `null` for an unset member.
template <class T>
std::string withNulls(const T& value) {
    return indented(glz::write<json::kCompactWithNulls>(value).value());
}

std::string_view outcomeName(WaitOutcome outcome) {
    switch (outcome) {
        case WaitOutcome::Completed: return "completed";
        case WaitOutcome::Failed: return "failed";
        case WaitOutcome::Paused: return "paused";
        case WaitOutcome::Removed: return "removed";
        case WaitOutcome::Timeout: break;
    }
    return "timeout";
}

std::map<std::string, std::string> maskedHeaders(const std::map<std::string, std::string>& headers) {
    std::map<std::string, std::string> masked;
    for (const auto& [name, value] : headers) masked.emplace(name, shownHeaderValue(name, value));
    return masked;
}

json_wire::Referrer referrerOf(const Referrer& referrer) {
    json_wire::Referrer wire{.policy = referrerPolicyName(referrer.policy)};
    if (!referrer.custom.empty()) wire.custom = referrer.custom;
    return wire;
}

json_wire::Folder folderOf(const Folder& folder) {
    json_wire::Folder wire{.name = folder.name,
                           .save_path = folder.save_path,
                           .auto_date_directory = folder.auto_date_directory,
                           .auto_start_downloads = folder.auto_start_downloads,
                           .prevent_duplicate_url = folder.prevent_duplicate_url,
                           .scripts_enabled = folder.scripts_enabled,
                           .script_files = folder.script_files,
                           .max_concurrent = folder.max_concurrent,
                           .user_agent = folder.user_agent};
    if (folder.referrer) wire.referrer = referrerOf(*folder.referrer);
    if (!folder.default_headers.empty()) wire.default_headers = maskedHeaders(folder.default_headers);
    return wire;
}

}  // namespace

std::string scriptListJson(std::span<const ScriptState> scripts) { return withoutUnset(scripts); }

std::string listJson(std::span<const DownloadTask> tasks) {
    std::vector<DownloadTask> masked;
    masked.reserve(tasks.size());
    for (const DownloadTask& task : tasks) masked.push_back(maskedTask(task));
    return withoutUnset(masked);
}

std::string taskJson(const DownloadTask& task, bool show_secrets) {
    return show_secrets ? withoutUnset(task) : withoutUnset(maskedTask(task));
}

std::string addedJson(const response::Added& reply) {
    return withNulls(json_wire::Added{.added = reply.added, .skipped = reply.skipped});
}

std::string waitedJson(const response::Waited& reply) {
    json_wire::Waited wire{.outcome = outcomeName(reply.outcome)};
    // The task leaves its unset members out, although the object around it writes `null`.
    if (reply.task) wire.task = glz::raw_json{glz::write<json::kCompact>(maskedTask(*reply.task)).value()};
    return withNulls(wire);
}

std::string daemonStatusJson(const DaemonStatus& status) { return withoutUnset(status); }

std::string configJson(const Config& config) {
    const Download& download = config.download;
    const Scripts& scripts = config.scripts;
    json_wire::Config wire{.general = config.general,
                           .download = {.default_directory = download.default_directory,
                                        .max_concurrent = download.max_concurrent,
                                        .max_concurrent_per_folder = download.max_concurrent_per_folder,
                                        .parallel_folder_count = download.parallel_folder_count,
                                        .retry_count = download.retry_count,
                                        .retry_delay_secs = download.retry_delay_secs,
                                        .user_agent = download.user_agent,
                                        .referrer = referrerOf(download.referrer),
                                        .claim_wait_ms = download.claim_wait_ms},
                           .network = config.network,
                           .scripts = {.enabled = scripts.enabled,
                                       .directory = scripts.directory,
                                       .timeout_secs = scripts.timeout_secs,
                                       .files = scripts.files},
                           .gui = config.gui,
                           .keybindings = config.keybindings};
    for (const auto& [id, folder] : config.folders) wire.folders.emplace(id, folderOf(folder));
    return withoutUnset(wire);
}

std::string folderListJson(const Config& config) {
    std::vector<json_wire::ListedFolder> folders;
    for (const std::string& id : sortedFolderKeys(config)) {
        const Folder& folder = config.folders.at(id);
        folders.push_back({.id = id,
                           .name = folder.name,
                           .save_path = folder.save_path,
                           .auto_date_directory = folder.auto_date_directory,
                           .auto_start_downloads = folder.auto_start_downloads,
                           .scripts_enabled = folder.scripts_enabled,
                           .max_concurrent = folder.max_concurrent});
    }
    return withNulls(folders);
}

std::string folderJson(const std::string& id, const Folder& folder) {
    return withNulls(json_wire::ShownFolder{.id = id,
                                            .name = folder.name,
                                            .save_path = folder.save_path,
                                            .auto_date_directory = folder.auto_date_directory,
                                            .auto_start_downloads = folder.auto_start_downloads,
                                            .scripts_enabled = folder.scripts_enabled,
                                            .max_concurrent = folder.max_concurrent,
                                            .user_agent = folder.user_agent,
                                            .default_headers = maskedHeaders(folder.default_headers),
                                            .script_files = folder.script_files});
}

std::string historyJson(std::span<const CompletedEntry> entries) {
    // Each entry as its line in the completion log, which has all its keys.
    std::string compact = "[";
    for (const CompletedEntry& entry : entries) {
        if (compact.size() > 1) compact += ',';
        compact += encodeCompleted(entry);
    }
    return indented(compact + "]");
}

std::string statisticsJson(const Statistics& statistics) {
    return withoutUnset(json_wire::Stats{
            .queue = {.total = statistics.total,
                      .pending = statistics.pending,
                      .downloading = statistics.downloading,
                      .paused = statistics.paused,
                      .completed = statistics.completed,
                      .error = statistics.error},
            .bytes = {.total = statistics.total_bytes, .downloaded = statistics.downloaded_bytes},
            .history = {.completed = statistics.history_completed,
                        .errors = statistics.history_errors,
                        .avg_duration_secs = glz::raw_json{jsonFloat(statistics.average_duration_secs)}}});
}

std::string managerStateJson(std::span<const DownloadTask> tasks, size_t active) {
    json_wire::ManagerState state{.total_tasks = tasks.size(), .active_downloads = active};
    for (const DownloadTask& task : tasks) state.task_ids.push_back(task.id);
    return withoutUnset(state);
}

std::string folderSlotsJson(std::span<const DownloadTask> tasks) {
    std::map<std::string, json_wire::FolderSlot> folders;
    for (const DownloadTask& task : tasks) {
        json_wire::FolderSlot& slot = folders[task.folder_id];
        ++slot.total;
        if (task.status == DownloadStatus::Downloading) ++slot.active;
        slot.task_ids.push_back(task.id);
    }
    return withoutUnset(folders);
}

std::string queueCheckJson(size_t total, std::span<const std::string> issues) {
    return withoutUnset(json_wire::QueueCheck{.total_tasks = total, .issues = issues, .is_valid = issues.empty()});
}

std::string bridgeManifestJson(std::string_view path, std::span<const std::string> origins) {
    const json_wire::Manifest manifest{.name = "com.dwso.bridge",
                                       .description = "dwso URL bridge",
                                       .path = path,
                                       .type = "stdio",
                                       .allowed_origins = origins};
    return glz::prettify_json<json::kPretty>(glz::write<json::kCompact>(manifest).value());
}

}  // namespace dwso
