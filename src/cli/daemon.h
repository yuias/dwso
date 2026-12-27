#ifndef DWSO_CLI_DAEMON_H_
#define DWSO_CLI_DAEMON_H_

#include <cstdint>
#include <expected>
#include <functional>
#include <string>

#include "base/error.h"
#include "cli/hosted_engine.h"
#include "cli/streams.h"
#include "cli/writer.h"
#include "engine/engine.h"
#include "log/app_log.h"

// `dwso --headless`: runs the downloads of one config directory and serves its control pipe.

namespace dwso {

struct DaemonContext {
    EngineOptions engine;  // runDaemon sets auto_start and what writes to the log
    std::expected<std::string, Error> pipe_name;
    ControlPipe& pipe;
    // Held from before the pipe is claimed until it is served.
    TakeWriterLock take_writer_lock;
    // Returns when the daemon is asked to end: by the console, or by request_stop.
    std::function<void()> wait_for_stop;
    std::function<void()> request_stop;
    std::string version{};
    uint32_t pid = 0;
    AppLog& log;
    Streams io;
};

// Serves until it is asked to end, and gives the exit code. The queue is saved after the pipe has stopped serving, and
// the name of the pipe is given up after that save, so that a command that finds the name free reads what was saved.
int runDaemon(DaemonContext context);

}  // namespace dwso

#endif  // DWSO_CLI_DAEMON_H_
