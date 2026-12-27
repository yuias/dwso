#include "cli/hosted_engine.h"

#include <wil/resource.h>

#include <asio/awaitable.hpp>
#include <chrono>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "base/paths.h"
#include "cli/engine_access.h"
#include "cli/report.h"
#include "engine/host.h"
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

}  // namespace

std::expected<int, CliError> runHosted(HostedContext context, const std::function<void(Engine&)>& ready) {
    if (!context.pipe_name) return std::unexpected(CliError{.message = context.pipe_name.error().message});
    const std::string pipe_name = *context.pipe_name;

    // Until the pipe is served, a command that changes a file in its own process would not see this process: the writer
    // lock keeps it from doing so while the files are loaded, and lets it find the pipe afterwards.
    auto taken = context.take_writer_lock(kWriterWait);
    if (!taken) return std::unexpected(writerLockFailed(taken.error()));
    WriterHold hold = std::move(*taken);  // declared first: given up after everything below
    if (!hold) return std::unexpected(writerBusy());

    // The name is claimed before anything is loaded, so that a second dwso neither reads nor writes the files.
    if (const auto claimed = context.pipe.claim(pipe_name); !claimed) {
        return std::unexpected(claimFailure(claimed.error(), pipe_name));
    }
    // What is declared from here on is destroyed before the name is given up.
    const auto release = wil::scope_exit([&context] { context.pipe.release(); });

    const ConfigDir dir = context.engine.config_dir;
    writeToLog(context.engine, context.log);
    const std::unique_ptr<Engine> engine = Engine::start(std::move(context.engine));

    const LoadReport& loaded = engine->loadReport();
    if (context.refuse_broken_files) {
        // The engine ends without writing anything: it has no change to save.
        const std::optional<std::string>& broken = loaded.config_error ? loaded.config_error : loaded.queue_error;
        if (broken) return std::unexpected(CliError{.message = *broken});
    }
    logLoaded(*engine, context.log);
    context.io.err(loadWarningText(loaded.config_error, loaded.queue_error));

    // The host is used by the handlers of the pipe, so it lives until the engine has ended.
    Host host(*engine, {.config_dir = dir,
                        .pipe_name = pipe_name,
                        .version = context.version,
                        .pid = context.pid,
                        .config_error = loaded.config_error,
                        .queue_error = loaded.queue_error,
                        .default_folder = context.default_folder});

    // Also when the serving or `ready` fails: the pipe stops and is destroyed on the engine thread, and then the queue
    // is saved.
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
                                    [&context](const Request& request) {
                                        if (!std::holds_alternative<request::Shutdown>(request)) return;
                                        context.log.write(LogSeverity::Info, "shutdown requested, shutting down");
                                        context.request_stop();
                                    },
                            .log = [&context](LogSeverity severity,
                                              const std::string& message) { context.log.write(severity, message); }});
        co_return;
    });
    hold.reset();  // here, on the thread that took it

    ready(*engine);
    end.reset();
    // Before the name is given up, as whatever is declared above.
    return context.ended(engine->saveError());
}

}  // namespace dwso
