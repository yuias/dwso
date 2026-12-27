#include "cli/log_commands.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/file.h"
#include "base/utf.h"
#include "cli/error.h"
#include "cli/report.h"
#include "cli/report_json.h"
#include "cli/streams.h"
#include "log/log_reader.h"
#include "model/completion_log.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/queue_file.h"
#include "model/settings.h"
#include "model/task.h"
#include "model/text.h"

namespace dwso {
namespace {

constexpr uint64_t kDefaultLines = 50;  // of `logs` without -n

int fail(const LogContext& context, std::string message, int code = exit_code::kError) {
    context.err(std::format("Error: {}\n", message));
    return code;
}

// Ill-formed UTF-8, which a log can have after a crash, becomes U+FFFD.
std::string wellFormed(std::string_view bytes) { return toUtf8(toUtf16(bytes)); }

// ----- logs -----

// Until the reader closes or the wait says so.
int follow(const std::filesystem::path& file, std::optional<LogSeverity> min, const LogContext& context) {
    // At the end of the file before the notice, so that no line written after the notice is missed.
    auto tail = LogTail::open(file);
    if (!tail) return fail(context, "open the log file: " + tail.error().message);
    if (!context.out(followingLogText())) return exit_code::kSuccess;
    while (true) {
        const auto lines = tail->poll(context.config_dir.logsDir());
        if (!lines) return fail(context, "read the log file: " + lines.error().message);
        for (const std::string& line : *lines) {
            if (keepLogLine(min, line) && !context.out(line + "\n")) return exit_code::kSuccess;
        }
        if (context.wait()) return exit_code::kSuccess;
    }
}

int run(const command::Logs& command, const LogContext& context) {
    std::optional<LogSeverity> min;
    if (command.level) {
        min = parseLogSeverity(*command.level);
        if (!min) {
            return fail(context, "unknown log level " + dwso::quoted(trimWhiteSpace(*command.level)),
                        exit_code::kInvalidInput);
        }
    }
    const std::filesystem::path directory = context.config_dir.logsDir();
    const auto file = currentLogFile(directory);
    if (!file) return fail(context, "find the log file: " + file.error().message);
    if (!*file) return fail(context, "Log file not found in " + pathText(directory));
    if (command.follow) return follow(**file, min, context);

    const auto content = readFile(**file);
    if (!content) return fail(context, std::format("read {}: {}", pathText(**file), content.error().message));
    const std::string text = wellFormed(*content);
    const std::vector<std::string_view> shown = lastLogLines(text, min, command.lines.value_or(kDefaultLines));
    std::string output;
    for (const std::string_view line : shown) {
        output += line;
        output += '\n';
    }
    context.out(output);
    // On standard error, so that standard output has the log lines only.
    context.err(linesShownText(shown.size()));
    return exit_code::kSuccess;
}

// ----- history and statistics -----

// The configuration and the queue as the file has it, with the warnings about them.
struct Files {
    Config config;
    std::vector<DownloadTask> tasks{};
};

Files load(const LogContext& context) {
    ConfigFile config_file(context.config_dir.configFile(), context.default_directory);
    Files files{.config = config_file.load()};
    std::optional<std::string> queue_error;
    QueueFile queue_file(context.config_dir.queueFile());
    if (auto tasks = queue_file.load()) {
        files.tasks = std::move(*tasks);
    } else {
        queue_error = tasks.error().message;
    }
    context.err(loadWarningText(config_file.error(), queue_error));
    return files;
}

// `--folder`: the key, else the name, else the text as it is, because a folder that the completion log names can be
// gone.
std::optional<std::string> folderOf(const Config& config, const std::optional<std::string>& given) {
    if (!given) return std::nullopt;
    return resolveFolderId(config, *given).value_or(*given);
}

// The entries of the completion log, oldest file first. With `today`, those of that local day, which are all in the
// file of that name.
std::expected<std::vector<CompletedEntry>, std::string> completions(
        const LogContext& context, const std::optional<std::string>& folder,
        std::optional<std::chrono::year_month_day> today = std::nullopt) {
    const std::filesystem::path directory = context.config_dir.logsDir();
    const auto found = fileNames(directory);
    if (!found) {
        if (found.error().not_found) return std::vector<CompletedEntry>{};
        return std::unexpected(std::format("read {}: {}", pathText(directory), found.error().message));
    }
    const std::string today_name =
            today ? std::format("completed-{:%Y%m%d}.jsonl", std::chrono::sys_days(*today)) : std::string();
    std::vector<std::string> names;
    for (const std::filesystem::path& file : *found) {
        std::string name = pathText(file);
        // The application log is in this directory too.
        if (!name.starts_with("completed-") || !name.ends_with(".jsonl")) continue;
        if (today && name != today_name) continue;
        names.push_back(std::move(name));
    }
    std::ranges::sort(names);

    std::vector<CompletedEntry> entries;
    for (const std::string& name : names) {
        const std::filesystem::path path = directory / pathFromText(name);
        const auto content = readFile(path);
        if (!content) return std::unexpected(std::format("read {}: {}", pathText(path), content.error().message));
        const std::string text = wellFormed(*content);
        for (const auto part : std::views::split(text, '\n')) {
            const std::string_view line = trimWhiteSpace(std::string_view(part));
            if (line.empty()) continue;
            auto entry = decodeCompleted(line);
            if (!entry) {
                context.log.write(LogSeverity::Warn, "failed to parse completion entry in " + name);
                continue;
            }
            if (folder && entry->folder_id != *folder) continue;
            if (today && !(entry->completed_at && context.local_date(*entry->completed_at) == *today)) continue;
            entries.push_back(std::move(*entry));
        }
    }
    return entries;
}

int run(const command::History& command, const LogContext& context) {
    const Files files = load(context);
    std::optional<std::chrono::year_month_day> today;
    if (command.today) today = context.local_date(context.clock());
    const auto entries = completions(context, folderOf(files.config, command.folder), today);
    if (!entries) return fail(context, entries.error());
    context.out(command.json ? historyJson(*entries) : historyText(*entries));
    return exit_code::kSuccess;
}

int run(const command::Stats& command, const LogContext& context) {
    const Files files = load(context);
    const std::optional<std::string> folder = folderOf(files.config, command.folder);
    Statistics statistics;
    for (const DownloadTask& task : files.tasks) {
        if (folder && task.folder_id != *folder) continue;
        ++statistics.total;
        statistics.total_bytes += task.size.value_or(0);
        statistics.downloaded_bytes += task.downloaded;
        switch (task.status) {
            case DownloadStatus::Pending: ++statistics.pending; break;
            case DownloadStatus::Downloading: ++statistics.downloading; break;
            case DownloadStatus::Paused: ++statistics.paused; break;
            case DownloadStatus::Completed: ++statistics.completed; break;
            case DownloadStatus::Error: ++statistics.error; break;
            case DownloadStatus::Deleted: break;
        }
    }
    const auto entries = completions(context, folder);
    if (!entries) return fail(context, entries.error());
    double duration = 0;
    for (const CompletedEntry& entry : *entries) {
        if (entry.status == "completed") {
            ++statistics.history_completed;
            duration += entry.duration_secs.value_or(0);
        } else {
            ++statistics.history_errors;
        }
    }
    if (statistics.history_completed > 0) {
        statistics.average_duration_secs = duration / static_cast<double>(statistics.history_completed);
    }
    context.out(command.json ? statisticsJson(statistics) : statisticsText(statistics));
    return exit_code::kSuccess;
}

}  // namespace

int runLogCommand(const Command& command, const LogContext& context) {
    return std::visit(
            [&context](const auto& body) -> int {
                if constexpr (requires { run(body, context); }) {
                    return run(body, context);
                } else {
                    return fail(context, "this command does not read the logs");
                }
            },
            command);
}

}  // namespace dwso
