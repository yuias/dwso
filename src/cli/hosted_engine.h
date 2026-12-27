#ifndef DWSO_CLI_HOSTED_ENGINE_H_
#define DWSO_CLI_HOSTED_ENGINE_H_

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "base/error.h"
#include "cli/error.h"
#include "cli/streams.h"
#include "cli/writer.h"
#include "engine/engine.h"
#include "log/app_log.h"
#include "platform/windows/pipe_server.h"

// The engine of one config directory with its control pipe being served, as the daemon and the window have it.

namespace dwso {

// The control pipe as its host uses it. The functions are called in the order in which they are listed.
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

struct HostedContext {
    EngineOptions engine;  // runHosted sets what writes to the log
    std::expected<std::string, Error> pipe_name;
    ControlPipe& pipe;
    // Held from before the pipe is claimed until it is served.
    TakeWriterLock take_writer_lock;
    // A client asked this process to end and has its reply. On the engine thread.
    std::function<void()> request_stop;
    std::string version{};
    uint32_t pid = 0;
    AppLog& log;
    Streams io;
    // A file that did not load ends the start with its error, before the pipe is served. Else its warning is written
    // and the requests that would save it are refused.
    bool refuse_broken_files = false;
    // The folder of an `add` of the pipe that names none; see HostOptions.
    std::function<std::string()> default_folder{};
    // Called after the pipe has stopped serving and the last save, while the name of the pipe is still taken, with why
    // that save failed. Its result is that of runHosted.
    std::function<int(const std::optional<std::string>& save_error)> ended;
};

// Takes the name of the pipe, loads the files, serves the pipe, and calls `ready` on the calling thread. When that
// returns, the pipe stops, then the engine saves and ends, then the name is given up, also when `ready` throws. An
// error: the start was refused, and `ready` was not called.
std::expected<int, CliError> runHosted(HostedContext context, const std::function<void(Engine&)>& ready);

}  // namespace dwso

#endif  // DWSO_CLI_HOSTED_ENGINE_H_
