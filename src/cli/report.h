#ifndef DWSO_CLI_REPORT_H_
#define DWSO_CLI_REPORT_H_

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/error.h"
#include "model/completion_log.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task.h"
#include "script/events.h"

// The texts of the results of the commands. Each function gives the text as it is written,
// with its line feeds. The values of headers that can be credentials are masked here, so that no caller can forget it.

namespace dwso {

// The task with the values of its sensitive headers masked.
DownloadTask maskedTask(DownloadTask task);

// ----- downloads -----

// `list`: one line for each download.
std::string listText(std::span<const DownloadTask> tasks);
// `status`, which shows no headers.
std::string statusText(const DownloadTask& task, bool in_history);
// `modify`: the headers, which are all that it changes.
std::string modifiedText(const DownloadTask& task);

struct AddText {
    std::string output{};  // for standard output
    std::string errors{};  // for standard error: what could not be started or queued
    int code = 0;          // the exit code
};
// `add`. `quiet` gives the ids alone, `json` the reply as JSON.
AddText addReport(const response::Added& reply, bool quiet, bool json);
// For standard error, one line for each URL that was not queued.
std::string skippedText(std::span<const SkippedUrl> skipped);

// `batch-add`.
std::string noUrlsText();
std::string batchAddedText(size_t added, std::string_view file);
std::string nothingAddedText(std::string_view file);  // for standard error

std::string waitedText(WaitOutcome outcome);
// `start --wait`: the line that is written again and again over itself, and the notice of a retry.
std::string progressText(const DownloadTask& task);
std::string retryText(uint32_t retry_count);

std::string clearedText(size_t removed);

// ----- the daemon -----

std::string pongText(const response::Pong& pong);
std::string daemonStatusText(const DaemonStatus& status);
std::string daemonStoppedText();

// For standard error: what to say about the files that did not load. Empty when both loaded.
std::string loadWarningText(const std::optional<std::string>& config_error,
                            const std::optional<std::string>& queue_error);

// ----- configuration and folders -----

std::string configSetText(std::string_view key, std::string_view value);
// `config show`: the text of config.toml, without the hidden setting of the scripts.
std::expected<std::string, Error> configText(const Config& config);

std::string folderListText(const Config& config);
std::string folderCreatedText(std::string_view name, std::string_view path, bool auto_start);
std::string folderShowText(const Folder& folder);
std::string folderChangedText(std::string_view key, std::string_view value);
std::string folderDeletedText(std::string_view name, size_t removed);

// The keys of the folders in the order in which they are listed: by name, where the key stands in for an empty one,
// and then by key.
std::vector<std::string> sortedFolderKeys(const Config& config);

// ----- export, import and test -----

std::string exportedQueueText(size_t tasks, std::string_view file);
std::string exportedConfigText(std::string_view file);

struct ImportReport {
    std::string output{};
    std::string errors{};
};
// `import queue`: `existing` were in the queue already, `orphaned` of the imported name a folder that is not there.
ImportReport importedQueueReport(size_t imported, size_t existing, size_t orphaned, std::string_view file);
// `summary` says what happened to the default folder.
std::string importedConfigText(std::string_view file, std::string_view summary);
std::string resetConfigText(std::string_view summary);
std::string generatingText(uint64_t count);
std::string generatedText(uint64_t count);
std::string queueResetText(size_t removed);

// ----- scripts -----

struct ScriptState {
    std::string name{};
    bool enabled = true;
};

// `script list`.
std::string scriptListText(std::span<const ScriptState> scripts);
// `script test`: what is under test, and what the handlers have left of the request. A login in the URL and the values
// of sensitive headers are masked.
std::string scriptTestText(std::string_view name, std::string_view event, std::string_view url);
std::string scriptResultText(const BeforeRequestEvent& event, bool stopped);

// ----- logs, history and statistics -----

std::string followingLogText();
std::string linesShownText(size_t lines);  // for standard error

std::string historyText(std::span<const CompletedEntry> entries);

// What `stats` shows: the queue, and the completion log.
struct Statistics {
    uint64_t total = 0;
    uint64_t pending = 0;
    uint64_t downloading = 0;
    uint64_t paused = 0;
    uint64_t completed = 0;
    uint64_t error = 0;
    uint64_t total_bytes = 0;
    uint64_t downloaded_bytes = 0;
    uint64_t history_completed = 0;
    uint64_t history_errors = 0;
    double average_duration_secs = 0;  // of the completed ones in the completion log
};
std::string statisticsText(const Statistics& statistics);

// ----- debug -----

std::string managerStateText(std::span<const DownloadTask> tasks, size_t active);
std::string folderSlotsText(std::span<const DownloadTask> tasks);
std::string debugTaskText(const DownloadTask& task);
std::string validationText(std::span<const std::string> issues);
std::string queueCheckText(size_t total, std::span<const std::string> issues);

}  // namespace dwso

#endif  // DWSO_CLI_REPORT_H_
