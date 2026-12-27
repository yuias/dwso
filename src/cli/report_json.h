#ifndef DWSO_CLI_REPORT_JSON_H_
#define DWSO_CLI_REPORT_JSON_H_

#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include "model/completion_log.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task.h"

// Everything that `--json` prints: indented by 2 and ending in a line feed, with a fixed order of the keys and
// with nulls. The values of headers that can be credentials are masked here, as in report.h.

namespace dwso {

struct ScriptState;
struct Statistics;

// ----- downloads -----

std::string listJson(std::span<const DownloadTask> tasks);
// `status` and `debug task`. With `show_secrets` the headers are as the task has them.
std::string taskJson(const DownloadTask& task, bool show_secrets);
std::string addedJson(const response::Added& reply);
std::string waitedJson(const response::Waited& reply);

// ----- the daemon -----

std::string daemonStatusJson(const DaemonStatus& status);

// ----- configuration and folders -----

// `config show`: the keys of config.toml, without the unset ones and the hidden setting of the scripts.
std::string configJson(const Config& config);
std::string folderListJson(const Config& config);
std::string folderJson(const std::string& id, const Folder& folder);

// ----- scripts -----

// `script list`.
std::string scriptListJson(std::span<const ScriptState> scripts);

// ----- history and statistics -----

std::string historyJson(std::span<const CompletedEntry> entries);
std::string statisticsJson(const Statistics& statistics);

// ----- debug -----

std::string managerStateJson(std::span<const DownloadTask> tasks, size_t active);
std::string folderSlotsJson(std::span<const DownloadTask> tasks);
std::string queueCheckJson(size_t total, std::span<const std::string> issues);

// ----- bridge -----

// The host manifest that Chrome reads, a file, without a line feed at the end.
std::string bridgeManifestJson(std::string_view path, std::span<const std::string> origins);

}  // namespace dwso

#endif  // DWSO_CLI_REPORT_JSON_H_
