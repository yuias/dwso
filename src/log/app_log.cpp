#include "log/app_log.h"

#include <spdlog/details/log_msg.h>
#include <spdlog/formatter.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/base_sink.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <functional>
#include <glaze/glaze.hpp>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/error.h"
#include "base/file.h"
#include "base/time.h"
#include "base/utf.h"

namespace dwso {
// A named namespace, because glaze needs the names of its members.
namespace log_wire {

struct Written {
    std::string time{};
    std::string_view level{};
    std::string msg{};
};

}  // namespace log_wire

namespace {

// Else a control character is written so that the line cannot be read.
struct WriteOptions : glz::opts {
    bool escape_control_characters = true;
};
constexpr WriteOptions kWrite{};

using Offset = std::function<std::chrono::seconds(Timestamp)>;

// Such as `2026-12-27T21:03:04.120+09:00`. It starts with the local date, which also names the file.
std::string localTimestamp(Timestamp time, std::chrono::seconds offset) {
    std::string text = formatTimestamp(time + offset);
    text.pop_back();  // the `Z`
    const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(std::chrono::abs(offset)).count();
    return text + std::format("{}{:02}:{:02}", offset.count() < 0 ? '-' : '+', minutes / 60, minutes % 60);
}

// The pattern of spdlog does not escape JSON, so the line is made here.
class LineFormatter final : public spdlog::formatter {
public:
    explicit LineFormatter(Offset offset) : offset_(std::move(offset)) {}

    void format(const spdlog::details::log_msg& msg, spdlog::memory_buf_t& line) override {
        const Timestamp time = std::chrono::time_point_cast<std::chrono::nanoseconds>(msg.time);
        const log_wire::Written written{.time = localTimestamp(time, offset_(time)),
                                        .level = logSeverityName(static_cast<LogSeverity>(msg.level)),
                                        .msg = toUtf8(toUtf16(msg.payload))};
        if (const auto json = glz::write<kWrite>(written)) line += *json + '\n';
    }
    std::unique_ptr<spdlog::formatter> clone() const override { return std::make_unique<LineFormatter>(offset_); }

private:
    const Offset offset_;
};

}  // namespace

// The levels are cast into those of spdlog and back.
static_assert(static_cast<int>(LogSeverity::Trace) == SPDLOG_LEVEL_TRACE);
static_assert(static_cast<int>(LogSeverity::Error) == SPDLOG_LEVEL_ERROR);

std::string_view logSeverityName(LogSeverity severity) {
    constexpr std::array<std::string_view, 5> kNames = {"TRACE", "DEBUG", "INFO", "WARN", "ERROR"};
    return kNames[static_cast<size_t>(severity)];
}

// The daily file of spdlog goes by the local date and takes narrow names. base_sink gives the mutex, which guards
// everything here. Its names are those of spdlog.
// NOLINTBEGIN(readability-identifier-naming)
class AppLog::Sink final : public spdlog::sinks::base_sink<std::mutex> {
public:
    Sink(std::filesystem::path directory, std::function<void(std::string_view)> on_write, const Offset& offset)
        : spdlog::sinks::base_sink<std::mutex>(std::make_unique<LineFormatter>(offset)),
          directory_(std::move(directory)),
          on_write_(std::move(on_write)),
          offset_(offset) {}

    std::optional<std::string> takeOpenError() {
        const std::lock_guard lock(mutex_);
        return std::exchange(open_error_, std::nullopt);
    }

private:
    void sink_it_(const spdlog::details::log_msg& msg) override {
        if (off_) return;
        const Timestamp time = std::chrono::time_point_cast<std::chrono::nanoseconds>(msg.time);
        const std::string name = std::format("app-{}.jsonl", localTimestamp(time, offset_(time)).substr(0, 10));
        if (!file_ || name != name_) {
            if (auto opened = open(name); opened) {
                file_ = std::move(*opened);
                name_ = name;
            } else {
                // A log that never opened stays off. A later day that cannot be opened loses this line only.
                if (!file_) {
                    off_ = true;
                    open_error_ = opened.error().message;
                }
                return;
            }
        }
        spdlog::memory_buf_t line;
        formatter_->format(msg, line);
        if (on_write_) on_write_(line);
        static_cast<void>(file_->append(line));  // there is nowhere to report it
    }

    void flush_() override {}

    std::expected<AppendFile, Error> open(const std::string& name) const {
        if (const auto made = createDirectories(directory_); !made) {
            return std::unexpected(Error{std::format("create {}: {}", pathText(directory_), made.error().message)});
        }
        return AppendFile::open(directory_ / name);
    }

    const std::filesystem::path directory_;
    const std::function<void(std::string_view)> on_write_;
    const Offset offset_;
    std::optional<AppendFile> file_;
    std::string name_;  // of file_
    std::optional<std::string> open_error_;
    bool off_ = false;
};
// NOLINTEND(readability-identifier-naming)

AppLog::AppLog(std::filesystem::path directory, bool verbose, std::function<Timestamp()> clock,
               std::function<void(std::string_view)> on_write, std::function<std::chrono::seconds(Timestamp)> offset)
    : clock_(std::move(clock)),
      sink_(std::make_shared<Sink>(std::move(directory), std::move(on_write), offset)),
      // Not from the registry of spdlog, where the name would have to be unique.
      logger_(std::make_unique<spdlog::logger>("dwso", sink_)) {
    logger_->set_level(verbose ? spdlog::level::trace : spdlog::level::info);
    // The default of spdlog prints to stderr.
    logger_->set_error_handler([](const std::string&) {});
}

AppLog::~AppLog() = default;

void AppLog::write(LogSeverity severity, std::string_view message) {
    logger_->log(std::chrono::time_point_cast<spdlog::log_clock::duration>(clock_()), spdlog::source_loc{},
                 static_cast<spdlog::level::level_enum>(severity), message);
}

std::optional<std::string> AppLog::openError() { return sink_->takeOpenError(); }

}  // namespace dwso
