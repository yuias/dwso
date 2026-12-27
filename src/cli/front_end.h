#ifndef DWSO_CLI_FRONT_END_H_
#define DWSO_CLI_FRONT_END_H_

#include <cstdint>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "base/error.h"
#include "base/paths.h"
#include "cli/hosted_engine.h"
#include "cli/writer.h"
#include "contract/event.h"
#include "engine/engine.h"
#include "front/program_info.h"
#include "log/app_log.h"
#include "platform/windows/console.h"
#include "session/controller.h"

// What the window and the terminal interface share: each is what the user sees of an engine that also serves its
// control pipe, and both start and end it in the same way.

namespace dwso {

struct FrontEndContext {
    EngineOptions engine;  // runFrontEnd sets what starts by itself
    std::expected<std::string, Error> pipe_name;
    ControlPipe& pipe;
    TakeWriterLock take_writer_lock;
    std::string version{};
    std::string about_version{};  // of About and Help, which also names the commit
    uint32_t pid = 0;
    AppLog& log;
    // Where an error is told while the process has its console, which it gives up once the window is there.
    ErrorSink sink = ErrorSink::Stderr;
};

// Passes the request of a client of the pipe to end on to the front end. The pipe is served from before the front end
// is made until after it is gone, and a request that comes before it must not be lost.
class QuitRelay {
public:
    // From the engine thread.
    void request();
    // How the front end is told, also of a request that has come already. `quit` does not wait. Empty before what it
    // uses is destroyed.
    void attach(std::function<void()> quit);

private:
    std::mutex mutex_;
    std::function<void()> quit_;
    bool requested_ = false;
};

// What a front end gets to run on.
struct FrontEndRun {
    Engine& engine;
    const ConfigDir& config_dir;
    AppLog& log;
    std::optional<uint32_t> frames;  // of frameLimit()
    const ProgramInfo& program;
    QuitRelay& quit;
    std::string& selected_folder;  // of the engine thread
    ErrorSink& sink;               // the front end sets it when it gives up the console
};

// The options of the controller of a front end that gets the events through `sink`, on the engine thread.
ControllerOptions controllerOptions(const FrontEndRun& run, std::function<void(UiEvent)> sink);

// Why a front end ended with an error.
struct FrontEndFailure {
    std::string message{};
    // It did not begin and changed nothing: the message is told as the error of a start.
    bool refused = false;
};

// The front end from its making to its end; its controller has stopped when this returns.
using ShowFrontEnd = std::function<std::optional<FrontEndFailure>(const FrontEndRun&)>;

// Starts the engine and its pipe, calls `show` on the calling thread, saves the queue and then tells what failed.
// `name` is what the log and the errors call the front end. Gives the exit code.
int runFrontEnd(FrontEndContext context, std::string_view name, const ShowFrontEnd& show);

}  // namespace dwso

#endif  // DWSO_CLI_FRONT_END_H_
