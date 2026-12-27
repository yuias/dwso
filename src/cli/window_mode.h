#ifndef DWSO_CLI_WINDOW_MODE_H_
#define DWSO_CLI_WINDOW_MODE_H_

#include <cstdint>
#include <expected>
#include <string>

#include "base/error.h"
#include "cli/hosted_engine.h"
#include "cli/writer.h"
#include "engine/engine.h"
#include "log/app_log.h"
#include "platform/windows/console.h"

// `dwso` without a command: the window on the engine of one config directory, which also serves its control pipe.

namespace dwso {

struct WindowModeContext {
    EngineOptions engine;  // runWindow sets what starts by itself
    std::expected<std::string, Error> pipe_name;
    ControlPipe& pipe;
    TakeWriterLock take_writer_lock;
    std::string version{};
    std::string about_version{};  // of About, which also names the commit
    uint32_t pid = 0;
    AppLog& log;
    // Where an error is told while the process has its console, which it gives up once the window is there.
    ErrorSink sink = ErrorSink::Stderr;
};

// Returns when the window has been closed and the queue saved, with the exit code. Errors are told before it returns.
// With DWSO_GUI_EXIT_AFTER_FRAMES set, as the tests set it, the window is not shown: with 1 it closes after its first
// frame, and with more it stays until a client of the pipe asks it to end, because a hidden window gets no other frame.
int runWindow(WindowModeContext context);

}  // namespace dwso

#endif  // DWSO_CLI_WINDOW_MODE_H_
