#ifndef DWSO_CLI_DAEMON_H_
#define DWSO_CLI_DAEMON_H_

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <string_view>

#include "base/error.h"
#include "cli/streams.h"
#include "cli/writer.h"
#include "engine/engine.h"
#include "log/app_log.h"
#include "platform/windows/pipe_server.h"

// `dwso --headless`: runs the downloads of one config directory and serves its control pipe.

namespace dwso {

// The control pipe as the daemon uses it. The functions are called in the order in which they are listed.
class ControlPipe {
public:
    virtual ~ControlPipe() = default;
    // Takes the name, so that no other dwso serves this config directory.
    virtual std::expected<void, ClaimError> claim(std::string_view name) = 0;
    // On the engine thread. Serves at once.
    virtual void serve(const asio::any_io_executor& engine, PipeHandlers handlers) = 0;
    // On the engine thread, and also after a serve() that failed. Ends the serving; the name stays taken.
    virtual asio::awaitable<void> stop(std::chrono::milliseconds limit) = 0;
    // Gives the name up.
    virtual void release() = 0;
};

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
