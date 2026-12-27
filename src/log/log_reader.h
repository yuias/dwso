#ifndef DWSO_LOG_LOG_READER_H_
#define DWSO_LOG_LOG_READER_H_

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/time.h"
#include "log/app_log.h"

// Reading the application log, as `dwso logs` does.

namespace dwso {

// A line of the log. Its other keys are left out.
struct LogLine {
    Timestamp time{};
    LogSeverity level = LogSeverity::Info;
    std::string message{};
};

// `trace`, `debug`, `info`, `warn` or `warning`, and `error`, in any case.
std::optional<LogSeverity> parseLogSeverity(std::string_view text);
// Nothing for a text that is no line of the log.
std::optional<LogLine> parseLogLine(std::string_view line);

// Whether a line is shown when only those of `min` and above are asked for. A text that is no line of the log is always
// shown, because its level is not known.
bool keepLogLine(std::optional<LogSeverity> min, std::string_view line);
// The last `count` lines of `text` that are not empty and pass keepLogLine, without their line endings.
std::vector<std::string_view> lastLogLines(std::string_view text, std::optional<LogSeverity> min, size_t count);

// The application log in the directory with the latest date in its name. Nothing when there is none, also when there is
// no directory.
std::expected<std::optional<std::filesystem::path>, Error> currentLogFile(const std::filesystem::path& directory);

// The lines that are added to the log after this object was made. It goes on to the log of a later date.
class LogTail {
public:
    // Starts at the end of the file.
    static std::expected<LogTail, Error> open(std::filesystem::path file);

    // The lines that have been finished since the last call, without their line endings and without the empty ones.
    // Ill-formed UTF-8 becomes U+FFFD. `directory` is where a newer log is looked for.
    std::expected<std::vector<std::string>, Error> poll(const std::filesystem::path& directory);

private:
    LogTail(std::filesystem::path file, uint64_t offset) : file_(std::move(file)), offset_(offset) {}

    std::expected<void, Error> readAvailable(std::vector<std::string>& lines);

    std::filesystem::path file_;
    uint64_t offset_;
    std::string pending_;  // the start of a line that is not finished
};

}  // namespace dwso

#endif  // DWSO_LOG_LOG_READER_H_
