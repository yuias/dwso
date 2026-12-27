#include "cli/report.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/time.h"
#include "cli/error.h"
#include "cli/report_json.h"
#include "model/completion_log.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/header_rules.h"
#include "model/messages.h"
#include "model/task.h"
#include "model/text.h"

namespace dwso {
namespace {

std::string_view statusName(DownloadStatus status) {
    switch (status) {
        case DownloadStatus::Pending: return "Pending";
        case DownloadStatus::Downloading: return "Downloading";
        case DownloadStatus::Paused: return "Paused";
        case DownloadStatus::Completed: return "Completed";
        case DownloadStatus::Error: return "Error";
        case DownloadStatus::Deleted: return "Deleted";
    }
    return "";
}

std::string_view statusSymbol(DownloadStatus status) {
    switch (status) {
        case DownloadStatus::Pending:
        case DownloadStatus::Paused: return "⏸";
        case DownloadStatus::Downloading: return "⬇";
        case DownloadStatus::Completed: return "✓";
        case DownloadStatus::Error: return "✗";
        case DownloadStatus::Deleted: return "🗑";
    }
    return "";
}

std::string taskLine(const DownloadTask& task) {
    const std::string progress =
            task.size ? std::format("{}%", percent(task.downloaded, *task.size)) : formatSize(task.downloaded);
    return std::format("{} {} [{}] {}\n", statusSymbol(task.status), task.id.text(), progress, task.filename);
}

// `  id - filename (Status)`, as the debug commands list a task.
std::string debugTaskLine(const DownloadTask& task) {
    return std::format("  {} - {} ({})\n", task.id.text(), task.filename, statusName(task.status));
}

std::string numberedIssues(std::span<const std::string> issues) {
    std::string text;
    for (size_t i = 0; i < issues.size(); ++i) std::format_to(std::back_inserter(text), "{}. {}\n", i + 1, issues[i]);
    return text;
}

// The URL with its user and password masked.
std::string withoutLogin(std::string_view url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) return std::string(url);
    const size_t start = scheme + 3;
    const std::string_view authority = url.substr(start, url.find_first_of("/\\?#", start) - start);
    const size_t at = authority.rfind('@');
    if (at == std::string_view::npos) return std::string(url);
    return std::format("{}<redacted>{}", url.substr(0, start), url.substr(start + at));
}

}  // namespace

DownloadTask maskedTask(DownloadTask task) {
    for (auto& [name, value] : task.headers) value = std::string(shownHeaderValue(name, value));
    return task;
}

std::string listText(std::span<const DownloadTask> tasks) {
    if (tasks.empty()) return "No downloads in queue.\n";
    std::string text;
    for (const DownloadTask& task : tasks) text += taskLine(task);
    return text;
}

std::string statusText(const DownloadTask& task, bool in_history) {
    std::string text;
    const auto out = std::back_inserter(text);
    std::format_to(out, "ID: {}\nURL: {}\nFilename: {}\nFolder: {}\nStatus: {}\n", task.id.text(), task.url,
                   task.filename, task.folder_id, statusName(task.status));
    if (task.size) std::format_to(out, "Size: {}\n", formatSize(*task.size));
    if (task.downloaded > 0) {
        std::format_to(out, "Downloaded: {}\n", formatSize(task.downloaded));
        if (task.size) std::format_to(out, "Progress: {}%\n", percent(task.downloaded, *task.size));
    }
    if (task.resume_supported) text += "Resume: Supported\n";
    std::format_to(out, "Created: {}\n", localTimeText(task.created_at));
    if (task.started_at) std::format_to(out, "Started: {}\n", localTimeText(*task.started_at));
    if (task.completed_at) std::format_to(out, "Completed: {}\n", localTimeText(*task.completed_at));
    text += '\n';
    if (in_history) text += "(from history)\n";
    return text;
}

std::string modifiedText(const DownloadTask& task) {
    std::string text = std::format("Modified download: {} (ID: {})\n", task.filename, task.id.text());
    if (task.headers.empty()) return text + "Headers: (none)\n";
    text += "Headers:\n";
    for (const auto& [name, value] : task.headers) {
        std::format_to(std::back_inserter(text), "  {}: {}\n", name, shownHeaderValue(name, value));
    }
    return text;
}

AddText addReport(const response::Added& reply, bool quiet, bool json) {
    AddText report;
    if (json) {
        report.output = addedJson(reply);
    } else {
        for (const AddedTask& task : reply.added) {
            report.output += quiet ? task.id.text() + "\n"
                                   : std::format("Added download: {} (ID: {})\n", task.url, task.id.text());
        }
    }
    for (const AddedTask& task : reply.added) {
        if (task.start_error) {
            std::format_to(std::back_inserter(report.errors), "Warning: could not start {}: {}\n", task.url,
                           *task.start_error);
        }
    }
    report.errors += skippedText(reply.skipped);

    const bool all_invalid = !reply.skipped.empty() && std::ranges::all_of(reply.skipped, [](const SkippedUrl& url) {
        return url.reason == "invalid_url";
    });
    if (!reply.added.empty()) {
        report.code = exit_code::kSuccess;
    } else {
        report.code = all_invalid ? exit_code::kInvalidInput : exit_code::kError;
    }
    return report;
}

std::string skippedText(std::span<const SkippedUrl> skipped) {
    std::string text;
    for (const SkippedUrl& url : skipped) {
        std::format_to(std::back_inserter(text), "{}: {}\n",
                       url.reason == "duplicate" ? "Skipped duplicate URL" : "Skipping invalid URL", url.url);
    }
    return text;
}

std::string noUrlsText() { return "No URLs found in file\n"; }

std::string batchAddedText(size_t added, std::string_view file) {
    return std::format("Added {} download(s) from {}\n", added, file);
}

std::string nothingAddedText(std::string_view file) {
    return std::format("Warning: no downloads were added from {}\n", file);
}

std::string waitedText(WaitOutcome outcome) {
    switch (outcome) {
        case WaitOutcome::Completed: return "Download completed\n";
        case WaitOutcome::Failed: return "Download failed\n";
        case WaitOutcome::Paused: return "Download paused\n";
        case WaitOutcome::Removed: return "Download removed\n";
        case WaitOutcome::Timeout: break;
    }
    return "Timed out waiting for download\n";
}

std::string progressText(const DownloadTask& task) {
    if (!task.size) return std::format("\rDownloaded: {}   ", formatSize(task.downloaded));
    return std::format("\r[{:3}%] {} / {}   ", percent(task.downloaded, *task.size), formatSize(task.downloaded),
                       formatSize(*task.size));
}

std::string retryText(uint32_t retry_count) {
    return std::format("\nRetrying (attempt {})...\n", uint64_t{retry_count} + 1);
}

std::string clearedText(size_t removed) { return std::format("Removed {} download(s)\n", removed); }

std::string pongText(const response::Pong& pong) {
    return std::format("dwso daemon running (pid {}, protocol {})\n", pong.pid, pong.protocol);
}

std::string daemonStatusText(const DaemonStatus& status) {
    return std::format(
            "pid: {}\nversion: {}\nprotocol: {}\nuptime_secs: {}\npipe: {}\nconfig_dir: {}\nscripts_active: {}\n"
            "pending: {}\ndownloading: {}\npaused: {}\nerror: {}\nhistory: {}\n",
            status.pid, status.version, status.protocol, status.uptime_secs, status.pipe_name, status.config_dir,
            status.scripts_active, status.pending, status.downloading, status.paused, status.error, status.history);
}

std::string daemonStoppedText() { return "dwso daemon stopped\n"; }

std::string loadWarningText(const std::optional<std::string>& config_error,
                            const std::optional<std::string>& queue_error) {
    std::string text;
    if (config_error) {
        std::format_to(std::back_inserter(text),
                       "Warning: {}\nUsing the default configuration; commands that save are refused until config.toml "
                       "is fixed.\n",
                       *config_error);
    }
    if (queue_error) {
        std::format_to(std::back_inserter(text),
                       "Warning: {}\nStarting with an empty queue; commands that save are refused until queue.json is "
                       "fixed.\n",
                       *queue_error);
    }
    return text;
}

std::string configSetText(std::string_view key, std::string_view value) {
    return std::format("Configuration updated: {} = {}\n", key, value);
}

std::expected<std::string, Error> configText(const Config& config) {
    Config shown = config;
    // Not one of the dotted keys, so not part of what `config show` shows.
    shown.scripts.heap_limit_factor.reset();
    for (auto& [id, folder] : shown.folders) {
        for (auto& [name, value] : folder.default_headers) value = std::string(shownHeaderValue(name, value));
    }
    return encodeConfig(shown);
}

std::vector<std::string> sortedFolderKeys(const Config& config) {
    std::vector<std::pair<std::string, std::string>> entries;  // name and key
    for (const auto& [id, folder] : config.folders) entries.emplace_back(folder.name.empty() ? id : folder.name, id);
    std::ranges::sort(entries);
    std::vector<std::string> keys;
    for (auto& [name, key] : entries) keys.push_back(std::move(key));
    return keys;
}

std::string folderListText(const Config& config) {
    if (config.folders.empty()) return "No folders configured\n";
    std::string text = std::format("Folders ({} total)\n\n", config.folders.size());
    const auto out = std::back_inserter(text);
    for (const std::string& id : sortedFolderKeys(config)) {
        const Folder& folder = config.folders.at(id);
        std::format_to(out, "Name: {}\n  ID: {}\n  Path: {}\n  Auto-Date Directory: {}\n  Auto-Start: {}\n",
                       folder.name, id, folder.save_path, folder.auto_date_directory, folder.auto_start_downloads);
        if (folder.scripts_enabled) {
            std::format_to(out, "  Scripts: {}\n", *folder.scripts_enabled ? "enabled" : "disabled");
        }
        if (folder.max_concurrent) std::format_to(out, "  Max Concurrent: {}\n", *folder.max_concurrent);
        text += '\n';
    }
    return text;
}

std::string folderCreatedText(std::string_view name, std::string_view path, bool auto_start) {
    return std::format("Created folder: {}\n  Path: {}\n  Auto-Start: {}\n", name, path, auto_start);
}

std::string folderShowText(const Folder& folder) {
    std::string text =
            std::format("Folder: {}\n\nSave Path: {}\nAuto-Date Directory: {}\nAuto-Start Downloads: {}\n", folder.name,
                        folder.save_path, folder.auto_date_directory, folder.auto_start_downloads);
    const auto out = std::back_inserter(text);
    constexpr std::string_view kInherited = "(inherit from application)";
    if (folder.scripts_enabled) {
        std::format_to(out, "Scripts Enabled: {}\n", *folder.scripts_enabled);
    } else {
        std::format_to(out, "Scripts Enabled: {}\n", kInherited);
    }
    if (folder.max_concurrent) {
        std::format_to(out, "Max Concurrent: {}\n", *folder.max_concurrent);
    } else {
        std::format_to(out, "Max Concurrent: {}\n", kInherited);
    }
    if (folder.user_agent) std::format_to(out, "User-Agent: {}\n", *folder.user_agent);
    if (!folder.default_headers.empty()) {
        text += "\nDefault Headers:\n";
        for (const auto& [name, value] : folder.default_headers) {
            std::format_to(out, "  {}: {}\n", name, shownHeaderValue(name, value));
        }
    }
    if (folder.script_files && !folder.script_files->empty()) {
        text += "\nScript Files:\n";
        for (const auto& [name, enabled] : *folder.script_files) {
            std::format_to(out, "  {} - {}\n", name, enabled ? "enabled" : "disabled");
        }
    }
    return text;
}

std::string folderChangedText(std::string_view key, std::string_view value) {
    return std::format("Updated {} to {}\n", key, value);
}

std::string folderDeletedText(std::string_view name, size_t removed) {
    return std::format(
            "Deleted folder: {}\nRemoved {} download(s) from the queue\n"
            "Note: Files in the folder's save path were not deleted\n",
            name, removed);
}

std::string exportedQueueText(size_t tasks, std::string_view file) {
    return std::format("Exported {} task(s) to {}\n", tasks, file);
}

std::string exportedConfigText(std::string_view file) { return std::format("Exported configuration to {}\n", file); }

ImportReport importedQueueReport(size_t imported, size_t existing, size_t orphaned, std::string_view file) {
    ImportReport report{.output = std::format("Imported {} task(s) from {}\n", imported, file)};
    if (existing > 0) report.errors = std::format("Skipped {} task(s) already in the queue\n", existing);
    if (orphaned > 0) {
        std::format_to(std::back_inserter(report.errors),
                       "Warning: {} imported task(s) belong to folders that do not exist in this configuration\n",
                       orphaned);
    }
    return report;
}

std::string importedConfigText(std::string_view file, std::string_view summary) {
    return std::format(
            "Imported configuration from {}\n{}\n"
            "Note: Application restart may be required for some settings to take effect\n",
            file, summary);
}

std::string resetConfigText(std::string_view summary) {
    return std::format("Reset configuration to defaults\n{}\nNote: Application restart may be required\n", summary);
}

std::string generatingText(uint64_t count) { return std::format("Generating {} test task(s)...\n", count); }

std::string generatedText(uint64_t count) { return std::format("Generated {} test task(s)\n", count); }

std::string queueResetText(size_t removed) { return std::format("Removed all {} task(s) from queue\n", removed); }

std::string scriptListText(std::span<const ScriptState> scripts) {
    std::string text = std::format("Scripts ({} total)\n\n", scripts.size());
    for (const ScriptState& script : scripts) {
        std::format_to(std::back_inserter(text), "{} {}\n", script.enabled ? "✓ enabled " : "✗ disabled", script.name);
    }
    return text;
}

std::string scriptTestText(std::string_view name, std::string_view event, std::string_view url) {
    return std::format("Testing script: {}\nEvent: {}\nURL: {}\n\n", name, event, withoutLogin(url));
}

std::string scriptResultText(const BeforeRequestEvent& event, bool stopped) {
    std::string text = std::format("Execution result: {}\n\nModified context:\n  URL: {}\n",
                                   stopped ? "Stop" : "Continue", withoutLogin(event.url));
    if (event.user_agent) std::format_to(std::back_inserter(text), "  User-Agent: {}\n", *event.user_agent);
    if (!event.headers.empty()) text += "  Headers:\n";
    for (const auto& [name, value] : event.headers) {
        std::format_to(std::back_inserter(text), "    {}: {}\n", name, shownHeaderValue(name, value));
    }
    return text;
}

std::string followingLogText() { return "Following log file (Ctrl+C to stop)...\n"; }

std::string linesShownText(size_t lines) { return std::format("({} lines shown)\n", lines); }

std::string historyText(std::span<const CompletedEntry> entries) {
    if (entries.empty()) return "No completion history found\n";
    std::string text = std::format("Completion History ({} entries)\n\n", entries.size());
    const auto out = std::back_inserter(text);
    for (const CompletedEntry& entry : entries) {
        const std::string duration =
                entry.duration_secs ? std::format("{:.1f}s", *entry.duration_secs) : std::string("N/A");
        std::format_to(out, "{} {} [{}] {}\n", entry.status == "completed" ? "✓" : "✗", entry.filename, entry.folder_id,
                       duration);
        if (entry.error_message) std::format_to(out, "  Error: {}\n", *entry.error_message);
    }
    return text;
}

std::string statisticsText(const Statistics& statistics) {
    std::string text = std::format(
            "Download Statistics\n\nQueue:\n  Total: {}\n  Pending: {}\n  Downloading: {}\n  Paused: {}\n"
            "  Completed: {}\n  Error: {}\n\nBytes:\n  Total: {}\n  Downloaded: {}\n\nHistory (all-time):\n"
            "  Completed: {}\n  Errors: {}\n",
            statistics.total, statistics.pending, statistics.downloading, statistics.paused, statistics.completed,
            statistics.error, formatSize(statistics.total_bytes), formatSize(statistics.downloaded_bytes),
            statistics.history_completed, statistics.history_errors);
    if (statistics.history_completed > 0) {
        std::format_to(std::back_inserter(text), "  Avg Duration: {:.1f}s\n", statistics.average_duration_secs);
    }
    return text;
}

std::string managerStateText(std::span<const DownloadTask> tasks, size_t active) {
    std::string text = std::format("Download Manager State\n\nTotal Tasks: {}\nActive Downloads: {}\n\nTask IDs:\n",
                                   tasks.size(), active);
    for (const DownloadTask& task : tasks) text += debugTaskLine(task);
    return text;
}

std::string folderSlotsText(std::span<const DownloadTask> tasks) {
    std::map<std::string_view, std::vector<const DownloadTask*>> folders;
    for (const DownloadTask& task : tasks) folders[task.folder_id].push_back(&task);
    std::string text = "Folder Slot States\n\n";
    for (const auto& [id, members] : folders) {
        const auto active = std::ranges::count(members, DownloadStatus::Downloading, &DownloadTask::status);
        std::format_to(std::back_inserter(text), "Folder: {} (Total: {}, Active: {})\n", id, members.size(), active);
        for (const DownloadTask* task : members) text += debugTaskLine(*task);
        text += '\n';
    }
    return text;
}

std::string debugTaskText(const DownloadTask& task) {
    std::string text = "Task Details\n\n";
    const auto out = std::back_inserter(text);
    std::format_to(out, "ID: {}\nURL: {}\nFilename: {}\nFolder: {}\nSave Path: {}\nStatus: {}\nSize: {}\n",
                   task.id.text(), task.url, task.filename, task.folder_id, task.save_path, statusName(task.status),
                   task.size ? formatSize(*task.size) : std::string("Unknown"));
    std::format_to(out, "Downloaded: {}\nPriority: {}\nResume Supported: {}\nRetry Count: {}\n",
                   formatSize(task.downloaded), task.priority, task.resume_supported, task.retry_count);
    std::format_to(out, "\nTimestamps:\n  Created: {}\n", localTimeText(task.created_at));
    if (task.started_at) std::format_to(out, "  Started: {}\n", localTimeText(*task.started_at));
    if (task.completed_at) std::format_to(out, "  Completed: {}\n", localTimeText(*task.completed_at));
    if (task.etag) std::format_to(out, "\nETag: {}\n", *task.etag);
    if (task.last_modified) std::format_to(out, "Last-Modified: {}\n", *task.last_modified);
    if (task.error_message) std::format_to(out, "\nError: {}\n", *task.error_message);
    if (!task.headers.empty()) {
        text += "\nHeaders:\n";
        for (const auto& [name, value] : task.headers) {
            std::format_to(out, "  {}: {}\n", name, shownHeaderValue(name, value));
        }
    }
    return text;
}

std::string validationText(std::span<const std::string> issues) {
    std::string text = "Validating Configuration...\n\n";
    if (issues.empty()) return text + "✓ Configuration is valid\n";
    std::format_to(std::back_inserter(text), "✗ Configuration has {} issue(s):\n\n", issues.size());
    return text + numberedIssues(issues);
}

std::string queueCheckText(size_t total, std::span<const std::string> issues) {
    std::string text = std::format("Queue Integrity Check\n\nTotal Tasks: {}\n", total);
    if (issues.empty()) return text + "\n✓ Queue is valid\n";
    std::format_to(std::back_inserter(text), "\n✗ Found {} issue(s):\n\n", issues.size());
    return text + numberedIssues(issues);
}

}  // namespace dwso
