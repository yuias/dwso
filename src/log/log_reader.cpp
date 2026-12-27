#include "log/log_reader.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <glaze/glaze.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "base/time.h"
#include "base/utf.h"
#include "log/app_log.h"

namespace dwso {
// A named namespace, because glaze needs the names of its members.
namespace log_wire {

struct Read {
    std::string time{};
    std::string level{};
    std::string msg{};
};

}  // namespace log_wire

namespace {

// The options that glz::opts does not have as members.
struct ReadOptions : glz::opts {
    bool validate_skipped = true;
    bool validate_trailing_whitespace = true;
};
constexpr ReadOptions kRead = [] {
    ReadOptions options{};
    options.null_terminated = false;  // the text is a view
    options.error_on_unknown_keys = false;
    options.error_on_missing_keys = true;
    return options;
}();

std::string lineText(std::string_view bytes) {
    while (bytes.ends_with('\r')) bytes.remove_suffix(1);
    return toUtf8(toUtf16(bytes));
}

}  // namespace

std::optional<LogSeverity> parseLogSeverity(std::string_view text) {
    std::string name(trimWhiteSpace(text));
    std::ranges::transform(name, name.begin(),
                           [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    if (name == "trace") return LogSeverity::Trace;
    if (name == "debug") return LogSeverity::Debug;
    if (name == "info") return LogSeverity::Info;
    if (name == "warn" || name == "warning") return LogSeverity::Warn;
    if (name == "error") return LogSeverity::Error;
    return std::nullopt;
}

std::optional<LogLine> parseLogLine(std::string_view line) {
    if (!isUtf8(line)) return std::nullopt;
    log_wire::Read read;
    if (glz::read<kRead>(read, line)) return std::nullopt;
    // That read does not check the values of the keys that it does not know, so the line is read once more as a whole.
    glz::skip all{};
    if (glz::read<kRead>(all, line)) return std::nullopt;

    const auto time = parseTimestamp(read.time);
    const auto level = parseLogSeverity(read.level);
    if (!time || !level) return std::nullopt;
    return LogLine{.time = *time, .level = *level, .message = std::move(read.msg)};
}

bool keepLogLine(std::optional<LogSeverity> min, std::string_view line) {
    if (!min) return true;
    const auto parsed = parseLogLine(line);
    return !parsed || parsed->level >= *min;
}

std::vector<std::string_view> lastLogLines(std::string_view text, std::optional<LogSeverity> min, size_t count) {
    std::vector<std::string_view> kept;
    // From the end, so that only the lines that are needed are parsed.
    while (!text.empty() && kept.size() < count) {
        if (text.ends_with('\n')) text.remove_suffix(1);
        const size_t start = text.rfind('\n') + 1;  // 0 without a line feed
        std::string_view line = text.substr(start);
        text = text.substr(0, start);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (!line.empty() && keepLogLine(min, line)) kept.push_back(line);
    }
    std::ranges::reverse(kept);
    return kept;
}

std::expected<std::optional<std::filesystem::path>, Error> currentLogFile(const std::filesystem::path& directory) {
    const auto names = fileNames(directory);
    if (!names) {
        if (names.error().not_found) return std::nullopt;
        return std::unexpected(Error{names.error().message});
    }
    std::optional<std::filesystem::path> newest;
    std::string newest_name;
    for (const std::filesystem::path& name : *names) {
        // The date in the name sorts in the order of the days.
        std::string text = pathText(name);
        if (text.starts_with("app-") && text.ends_with(".jsonl") && text > newest_name) {
            newest = directory / name;
            newest_name = std::move(text);
        }
    }
    return newest;
}

std::expected<LogTail, Error> LogTail::open(std::filesystem::path file) {
    const auto size = fileSize(file);
    if (!size) return std::unexpected(Error{std::format("open {}: there is no such file", pathText(file))});
    return LogTail(std::move(file), *size);
}

std::expected<std::vector<std::string>, Error> LogTail::poll(const std::filesystem::path& directory) {
    std::vector<std::string> lines;
    while (true) {
        if (const auto read = readAvailable(lines); !read) return std::unexpected(read.error());
        const auto latest = currentLogFile(directory);
        if (!latest) return std::unexpected(latest.error());
        if (!*latest || (*latest)->filename() == file_.filename()) break;
        // The old file may have gained lines between the read above and the look for a newer one.
        if (const auto read = readAvailable(lines); !read) return std::unexpected(read.error());
        if (!pending_.empty()) lines.push_back(lineText(std::exchange(pending_, {})));
        file_ = **latest;
        offset_ = 0;
    }
    std::erase_if(lines, [](const std::string& line) { return line.empty(); });
    return lines;
}

std::expected<void, Error> LogTail::readAvailable(std::vector<std::string>& lines) {
    const auto content = readFile(file_, offset_);
    if (!content) {
        if (content.error().not_found) return {};  // deleted by someone, so there is nothing to add
        return std::unexpected(Error{content.error().message});
    }
    offset_ += content->size();
    pending_ += *content;
    size_t start = 0;
    for (size_t end = 0; (end = pending_.find('\n', start)) != std::string::npos; start = end + 1) {
        lines.push_back(lineText(std::string_view(pending_).substr(start, end - start)));
    }
    pending_.erase(0, start);
    return {};
}

}  // namespace dwso
