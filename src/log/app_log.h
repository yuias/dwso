#ifndef DWSO_LOG_APP_LOG_H_
#define DWSO_LOG_APP_LOG_H_

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "base/time.h"

// The application log, `logs/app-YYYY-MM-DD.jsonl`, one JSON object in each line. Its
// days are those of local time: the date in a name is the local one, and `time` in a line is the local time with its
// offset from UTC.

namespace spdlog {
class logger;  // NOLINT(readability-identifier-naming)
}  // namespace spdlog

namespace dwso {

// From the least to the most severe.
enum class LogSeverity { Trace, Debug, Info, Warn, Error };

// The name that the files have: `TRACE`, `DEBUG`, `INFO`, `WARN` or `ERROR`.
std::string_view logSeverityName(LogSeverity severity);

// Used from any thread. The file is opened with the first line and again when the date changes, so that nothing is
// created before there is a line. It is shared with the other processes of the config directory. A line that cannot be
// written is dropped, and no failure of the log reaches the caller.
class AppLog {
public:
    // Info and above are written, and everything with `verbose`. The rest is for tests: `on_write` is called with the
    // bytes of each write to the file, and `offset` gives how far local time is ahead of UTC at a moment.
    AppLog(std::filesystem::path directory, bool verbose, std::function<Timestamp()> clock = now,
           std::function<void(std::string_view)> on_write = {},
           std::function<std::chrono::seconds(Timestamp)> offset = localOffset);
    ~AppLog();
    AppLog(const AppLog&) = delete;
    AppLog& operator=(const AppLog&) = delete;

    // Ill-formed UTF-8 in the message becomes U+FFFD.
    void write(LogSeverity severity, std::string_view message);
    // Why the file could not be opened for the first line, given once. Nothing is written then.
    std::optional<std::string> openError();

private:
    class Sink;

    std::function<Timestamp()> clock_;
    std::shared_ptr<Sink> sink_;
    std::unique_ptr<spdlog::logger> logger_;
};

}  // namespace dwso

#endif  // DWSO_LOG_APP_LOG_H_
