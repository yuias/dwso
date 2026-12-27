#include "cli/daemon.h"

#include <atomic>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "cli/error.h"

namespace dwso {

int runDaemon(DaemonContext context) {
    // Set by the handlers of the pipe, so it lives until the engine has ended.
    std::atomic<bool> requested = false;
    context.engine.auto_start = true;
    context.engine.run_scripts = true;

    const std::expected<int, CliError> code = runHosted(
            {.engine = std::move(context.engine),
             .pipe_name = context.pipe_name,
             .pipe = context.pipe,
             .take_writer_lock = context.take_writer_lock,
             .request_stop =
                     [&context, &requested] {
                         requested = true;
                         context.request_stop();
                     },
             .version = context.version,
             .pid = context.pid,
             .log = context.log,
             .io = context.io,
             // Written here, so that they are there when the name of the pipe is free.
             .ended =
                     [&context](const std::optional<std::string>& save_error) {
                         if (save_error) {
                             return failed(context.io, {.message = "failed to save the queue: " + *save_error});
                         }
                         context.log.write(LogSeverity::Info, "daemon stopped");
                         return exit_code::kSuccess;
                     }},
            [&context, &requested](Engine& /*engine*/) {
                context.io.out(std::format("dwso daemon running (pid {}, pipe {})\n", context.pid, *context.pipe_name));
                context.log.write(LogSeverity::Info, std::format("daemon running on {}", *context.pipe_name));
                context.wait_for_stop();
                if (!requested) context.log.write(LogSeverity::Info, "interrupted, shutting down");
            });
    if (!code) return failed(context.io, code.error());
    return *code;
}

}  // namespace dwso
