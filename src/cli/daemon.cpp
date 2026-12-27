#include "cli/daemon.h"

#include <wil/resource.h>

#include <algorithm>
#include <asio/awaitable.hpp>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "base/file.h"
#include "base/paths.h"
#include "cli/engine_access.h"
#include "cli/error.h"
#include "cli/report.h"
#include "engine/host.h"
#include "model/config.h"
#include "model/message_json.h"
#include "model/messages.h"

namespace dwso {
namespace {

// Longer than a command waits for a download to stop, which is 2 seconds by default.
constexpr std::chrono::seconds kPipeStopLimit(3);

CliError claimFailure(const ClaimError& error, std::string_view pipe_name) {
    switch (error.kind) {
        case ClaimError::Kind::AlreadyRunning:
            return {.code = exit_code::kAlreadyRunning,
                    .message = std::format("dwso is already running (pid {}) for this config directory",
                                           error.pid ? std::to_string(*error.pid) : std::string("unknown"))};
        case ClaimError::Kind::InvalidName:
            return {.message = std::format("invalid pipe name \"{}\": {}", pipe_name, error.message)};
        case ClaimError::Kind::Other: break;
    }
    return {.message = std::format("failed to bind the control pipe: {}", error.message)};
}

bool hasScripts(const ConfigDir& dir, const Scripts& scripts) {
    if (!scripts.enabled) return false;
    // An absolute directory replaces that of the configuration.
    const auto files = fileNames(dir.path() / pathFromText(scripts.directory));
    return files &&
           std::ranges::any_of(*files, [](const std::filesystem::path& file) { return file.extension() == ".js"; });
}

}  // namespace

int runDaemon(DaemonContext context) {
    if (!context.pipe_name) return failed(context.io, {.message = context.pipe_name.error().message});
    const std::string pipe_name = *context.pipe_name;

    // Until the pipe is served, a command that changes a file in its own process would not see this daemon: the writer
    // lock keeps it from doing so while the files are loaded, and lets it find the daemon afterwards.
    auto taken = context.take_writer_lock(kWriterWait);
    if (!taken) return failed(context.io, writerLockFailed(taken.error()));
    WriterHold hold = std::move(*taken);  // declared first: given up after everything below
    if (!hold) return failed(context.io, writerBusy());

    // The name is claimed before anything is loaded, so that a second daemon neither reads nor writes the files.
    if (const auto claimed = context.pipe.claim(pipe_name); !claimed) {
        return failed(context.io, claimFailure(claimed.error(), pipe_name));
    }
    // What is declared from here on is destroyed before the name is given up.
    const auto release = wil::scope_exit([&context] { context.pipe.release(); });

    const ConfigDir dir = context.engine.config_dir;
    context.engine.auto_start = true;
    writeToLog(context.engine, context.log);
    const std::unique_ptr<Engine> engine = Engine::start(std::move(context.engine));
    logLoaded(*engine, context.log);

    const LoadReport& loaded = engine->loadReport();
    context.io.err(loadWarningText(loaded.config_error, loaded.queue_error));
    const Config config =
            callEngine(*engine, [](Downloads& downloads) -> asio::awaitable<Config> { co_return downloads.config(); });
    // Without its file the configuration is the default one, which says nothing about scripts.
    if (!loaded.config_error && hasScripts(dir, config.scripts)) {
        constexpr std::string_view kWarning = "this version runs no scripts; downloads that need one may fail";
        context.io.err(std::format("Warning: {}\n", kWarning));
        context.log.write(LogSeverity::Warn, kWarning);
    }

    // The host and this flag are used by the handlers of the pipe, so they live until the engine has ended.
    Host host(*engine, {.config_dir = dir,
                        .pipe_name = pipe_name,
                        .version = context.version,
                        .pid = context.pid,
                        .config_error = loaded.config_error,
                        .queue_error = loaded.queue_error});
    std::atomic<bool> requested = false;

    // Also when the serving fails: the pipe stops and is destroyed on the engine thread, and then the queue is saved.
    auto end = wil::scope_exit([&engine, &context] {
        callEngine(*engine, [&context](Downloads&) { return context.pipe.stop(kPipeStopLimit); });
        engine->shutdown();
    });
    callEngine(*engine, [&](Downloads&) -> asio::awaitable<void> {
        context.pipe.serve(engine->executor(),
                           {.answer =
                                    [&host, &context](Request request) {
                                        context.log.write(LogSeverity::Trace,
                                                          std::format("request: {}", requestType(request)));
                                        return host.answer(std::move(request));
                                    },
                            // Only when the client has its reply.
                            .answered =
                                    [&context, &requested](const Request& request) {
                                        if (!std::holds_alternative<request::Shutdown>(request)) return;
                                        requested = true;
                                        context.log.write(LogSeverity::Info, "shutdown requested, shutting down");
                                        context.request_stop();
                                    },
                            .log = [&context](LogSeverity severity,
                                              const std::string& message) { context.log.write(severity, message); }});
        co_return;
    });
    hold.reset();  // here, on the thread that took it

    context.io.out(std::format("dwso daemon running (pid {}, pipe {})\n", context.pid, pipe_name));
    context.log.write(LogSeverity::Info, std::format("daemon running on {}", pipe_name));
    context.wait_for_stop();
    if (!requested) context.log.write(LogSeverity::Info, "interrupted, shutting down");
    end.reset();

    if (const std::optional<std::string>& error = engine->saveError()) {
        return failed(context.io, {.message = "failed to save the queue: " + *error});
    }
    context.log.write(LogSeverity::Info, "daemon stopped");
    return exit_code::kSuccess;
}

}  // namespace dwso
