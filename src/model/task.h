#ifndef DWSO_MODEL_TASK_H_
#define DWSO_MODEL_TASK_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/uuid.h"

// The records of queue.json. The names and the order of the members are those of the keys in the file.

namespace dwso {

enum class LogLevel { Info, Warn, Error };

struct LogEntry {
    Timestamp timestamp{};
    LogLevel level = LogLevel::Info;
    std::string message{};

    bool operator==(const LogEntry&) const = default;
};

enum class DownloadStatus { Pending, Downloading, Paused, Completed, Error, Deleted };

struct DownloadTask {
    Uuid id{};
    std::string url{};
    std::string filename{};
    std::string save_path{};  // text, so that it is written back unchanged
    std::string folder_id{};
    std::optional<uint64_t> size = std::nullopt;
    uint64_t downloaded = 0;
    DownloadStatus status = DownloadStatus::Pending;
    int32_t priority = 0;
    Timestamp created_at{};
    std::optional<Timestamp> started_at = std::nullopt;
    std::optional<Timestamp> completed_at = std::nullopt;
    std::map<std::string, std::string> headers{};
    std::optional<std::string> user_agent = std::nullopt;
    bool resume_supported = false;
    std::optional<std::string> etag = std::nullopt;
    std::optional<std::string> last_modified = std::nullopt;
    std::optional<std::string> error_message = std::nullopt;
    std::vector<LogEntry> logs{};
    uint32_t retry_count = 0;
    std::optional<uint16_t> last_status_code = std::nullopt;
    bool filename_settled = false;
    std::optional<std::string> user_filename = std::nullopt;

    bool operator==(const DownloadTask&) const = default;
};

}  // namespace dwso

#endif  // DWSO_MODEL_TASK_H_
