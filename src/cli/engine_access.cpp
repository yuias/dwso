#include "cli/engine_access.h"

#include <asio/awaitable.hpp>
#include <format>
#include <string>

#include "model/config.h"
#include "model/task.h"

namespace dwso {

void writeToLog(EngineOptions& options, AppLog& log) {
    options.log = [&log](LogLevel level, const std::string& message) {
        const LogSeverity severity = level == LogLevel::Error  ? LogSeverity::Error
                                     : level == LogLevel::Warn ? LogSeverity::Warn
                                                               : LogSeverity::Info;
        log.write(severity, message);
    };
    options.on_event = [&log](const Downloads& downloads, const DownloadEvent& event) {
        if (event.kind != DownloadEvent::Kind::Completed) return;
        if (const DownloadTask* task = downloads.historyTask(event.id)) {
            log.write(LogSeverity::Info, std::format("download completed: {} ({})", task->filename, event.id.text()));
        }
    };
}

void logLoaded(Engine& engine, AppLog& log) {
    const Config config =
            callEngine(engine, [](Downloads& downloads) -> asio::awaitable<Config> { co_return downloads.config(); });
    for (const std::string& problem : lookProblems(config.gui)) {
        log.write(LogSeverity::Warn, "config.toml: " + problem);
    }
    log.write(LogSeverity::Info,
              std::format("config loaded: {} folders, max_concurrent {}, retry_count {}", config.folders.size(),
                          config.download.max_concurrent, config.download.retry_count));
    if (!engine.loadReport().queue_error) log.write(LogSeverity::Info, "queue loaded");
}

}  // namespace dwso
