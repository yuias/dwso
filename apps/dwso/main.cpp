// The download manager. It reads its command line and connects what runs the command to Windows.

#include <windows.h>

#include <wil/resource.h>

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <chrono>
#include <csignal>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/utf.h"
#include "cli/arguments.h"
#include "cli/bridge_command.h"
#include "cli/daemon.h"
#include "cli/error.h"
#include "cli/file_commands.h"
#include "cli/log_commands.h"
#include "cli/route.h"
#include "cli/script_commands.h"
#include "cli/streams.h"
#include "cli/task_commands.h"
#include "cli/tui_mode.h"
#include "cli/window_mode.h"
#include "cli/writer.h"
#include "engine/engine.h"
#include "log/app_log.h"
#include "model/pipe_name.h"
#include "platform/windows/console.h"
#include "platform/windows/folders.h"
#include "platform/windows/pipe_client.h"
#include "platform/windows/pipe_server.h"
#include "platform/windows/proxy_settings.h"
#include "platform/windows/registry.h"
#include "platform/windows/writer_lock.h"

namespace dwso {
namespace {

constexpr std::chrono::milliseconds kStopProbePeriod(200);  // of `daemon stop`
constexpr std::chrono::milliseconds kProgressPeriod(500);   // of `start --wait`
constexpr std::chrono::milliseconds kFollowPeriod(100);     // of `logs -f`

AppLog* g_log = nullptr;  // for onAbort, while there is one
// Where wmain tells an exception. A start of the window or the terminal interface sets it, which may have no console.
ErrorSink g_sink = ErrorSink::Stderr;

// An exception that leaves a thread ends the program through abort(). The terminate handler of the runtime is one for
// each thread, so the signal of abort(), which is one for the process, is what sees the exception of every thread.
void onAbort(int /*signal*/) {
    std::string text = "aborted";
    if (const std::exception_ptr error = std::current_exception()) {
        try {
            std::rethrow_exception(error);
        } catch (const std::exception& exception) {
            text = std::format("unhandled exception: {}", exception.what());
        } catch (...) {
            text = "unhandled exception of an unknown type";
        }
    }
    if (g_log != nullptr) g_log->write(LogSeverity::Error, text);
    writeError(std::format("dwso: {}\n", text));
}

Streams standardStreams() {
    // Nothing is left to do for a reader that has closed.
    return {.out = [](std::string_view text) { writeOutput(text); },
            .err = [](std::string_view text) { writeError(text); }};
}

EngineOptions engineOptions(const ConfigDir& dir) {
    return {.config_dir = dir, .default_directory = pathText(defaultDownloadDirectory()), .proxy = readProxySources()};
}

class WindowsControlPipe final : public ControlPipe {
public:
    std::expected<void, ClaimError> claim(std::string_view name) override {
        auto claimed = claimPipe(name);
        if (!claimed) return std::unexpected(std::move(claimed.error()));
        claimed_ = std::move(*claimed);
        return {};
    }

    void serve(const asio::any_io_executor& engine, PipeHandlers handlers) override {
        server_ = std::make_unique<PipeServer>(engine, std::move(*claimed_), std::move(handlers));
    }

    asio::awaitable<void> stop(std::chrono::milliseconds limit) override {
        if (!server_) co_return;
        name_ = co_await server_->stop(limit);
        server_.reset();
    }

    void release() override {
        name_.reset();
        claimed_.reset();
    }

private:
    std::optional<ClaimedPipe> claimed_{};
    std::unique_ptr<PipeServer> server_{};
    wil::unique_hfile name_{};  // keeps the name taken once the server has stopped
};

TakeWriterLock writerLockOf(const ConfigDir& dir) {
    return [dir](std::chrono::milliseconds wait) -> std::expected<WriterHold, Error> {
        auto taken = WriterLock::tryTake(dir, wait);
        if (!taken) return std::unexpected(std::move(taken.error()));
        if (!*taken) return WriterHold();
        return std::make_shared<WriterLock>(std::move(**taken));
    };
}

int runHeadless(const ConfigDir& dir, AppLog& log) {
    StopEvent stop;
    WindowsControlPipe pipe;
    return runDaemon({.engine = engineOptions(dir),
                      .pipe_name = pipeName(dir, pipeOverride()),
                      .pipe = pipe,
                      .take_writer_lock = writerLockOf(dir),
                      .wait_for_stop = [&stop] { stop.wait(); },
                      .request_stop = [&stop] { stop.set(); },
                      .version = std::string(programVersion()),
                      .pid = GetCurrentProcessId(),
                      .log = log,
                      .io = standardStreams()});
}

// The window or, with --tui, the terminal interface.
int runFront(bool tui, const ConfigDir& dir, AppLog& log) {
    WindowsControlPipe pipe;
    FrontEndContext context{.engine = engineOptions(dir),
                            .pipe_name = pipeName(dir, pipeOverride()),
                            .pipe = pipe,
                            .take_writer_lock = writerLockOf(dir),
                            .version = std::string(programVersion()),
                            .about_version = versionWithCommit(),
                            .pid = GetCurrentProcessId(),
                            .log = log,
                            .sink = g_sink};
    return tui ? runTui(std::move(context)) : runWindow(std::move(context));
}

DaemonLink linkTo(const std::string& pipe) {
    return {.probe = [pipe] { return probeDaemon(pipe); },
            .send =
                    [pipe](const Request& request, std::optional<std::chrono::milliseconds> limit) {
                        return sendRequest(pipe, request, limit);
                    },
            .now = [] { return std::chrono::steady_clock::now(); },
            .pause = [] { std::this_thread::sleep_for(kStopProbePeriod); }};
}

int written(const CommandResult& result) {
    const Streams io = standardStreams();
    io.err(result.warnings);
    io.out(result.output);
    io.err(result.errors);
    return result.code;
}

int runLogs(const Command& command, const ConfigDir& dir, AppLog& log) {
    // Only `logs -f` has an end to wait for. Ctrl+C ends the other commands as Windows does it.
    const auto* logs = std::get_if<command::Logs>(&command);
    std::optional<StopEvent> stop;
    if (logs && logs->follow) stop.emplace();
    return runLogCommand(command, {.config_dir = dir,
                                   .default_directory = pathText(defaultDownloadDirectory()),
                                   .log = log,
                                   .out = writeOutput,
                                   .err = standardStreams().err,
                                   .wait = [&stop] { return !stop || stop->waitFor(kFollowPeriod); }});
}

// The command, in this process.
int runHere(const Command& command, const ConfigDir& dir, AppLog& log) {
    switch (handlerOf(command)) {
        case Handler::Downloads:
            return runOwnCommand(command, {.engine = [&dir] { return engineOptions(dir); },
                                           .log = log,
                                           .io = standardStreams(),
                                           .pause = [] { std::this_thread::sleep_for(kProgressPeriod); }});
        case Handler::Files:
            return written(runFileCommand(
                    command, {.config_dir = dir, .default_directory = pathText(defaultDownloadDirectory())}));
        case Handler::Logs: return runLogs(command, dir, log);
        case Handler::Bridge:
            return written(runBridgeCommand(command, {.manifest_dir = localDataFolder().transform(
                                                              [](const auto& local) { return local / "dwso"; }),
                                                      .program = programPath(),
                                                      .registry = userBridgeRegistry()}));
        case Handler::Scripts:
            return written(runScriptCommand(
                    command,
                    {.config_dir = dir, .default_directory = pathText(defaultDownloadDirectory()), .log = log}));
        case Handler::None: break;
    }
    throw std::logic_error("a command that does not run in this process");
}

int runOne(const Command& command, const ConfigDir& dir, AppLog& log) {
    return runCommand(command, {.pipe_name = pipeName(dir, pipeOverride()),
                                .connect = linkTo,
                                .take_writer_lock = writerLockOf(dir),
                                .run_here = [&dir, &log](const Command& here) { return runHere(here, dir, log); },
                                .io = standardStreams()});
}

int run(const Arguments& arguments, const ConfigDir& dir, AppLog& log) {
    if (arguments.command) return runOne(*arguments.command, dir, log);
    if (arguments.global.headless) return runHeadless(dir, log);
    return runFront(arguments.global.tui, dir, log);
}

int start(std::vector<std::string> command_line) {
    const auto arguments = parseArguments(std::move(command_line));
    if (!arguments) {
        // Help, the version or a usage error. Nothing is created for them.
        writeOutput(arguments.error().output);
        writeError(arguments.error().error);
        return arguments.error().code;
    }

    // The window and the terminal interface can be started without a console, where standard error is lost. Asked
    // before anything is done that could fail.
    const bool front_end = !arguments->command && !arguments->global.headless;
    if (front_end) g_sink = errorSink(stdioFacts());

    const auto& config = arguments->global.config;
    const auto dir =
            resolveConfigDir(processConfigDirLookup(config ? std::optional(pathFromText(*config)) : std::nullopt));
    if (!dir) {
        showError(g_sink, std::format("dwso: find the config directory: {}", dir.error().message));
        return exit_code::kError;
    }

    AppLog log(dir->logsDir(), arguments->global.verbose);
    g_log = &log;
    const auto forget_log = wil::scope_exit([] { g_log = nullptr; });
    std::signal(SIGABRT, onAbort);

    // `logs` writes nothing, so that the last lines that it shows are not its own.
    if (commandName(*arguments) != "logs") {
        log.write(LogSeverity::Info, std::format("starting dwso {} ({})", programVersion(), commandName(*arguments)));
        log.write(LogSeverity::Trace, std::format("CLI arguments: {}", loggedArguments(*arguments)));
    }
    if (const auto error = log.openError()) {
        writeError(std::format("Warning: file logging is off: {}\n", *error));
    }
    return run(*arguments, *dir, log);
}

}  // namespace
}  // namespace dwso

int wmain(int argc, wchar_t** argv) {
    try {
        std::vector<std::string> command_line;
        for (int i = 1; i < argc; ++i) {
            const std::wstring_view argument = argv[i];
            command_line.push_back(dwso::toUtf8(std::u16string(argument.begin(), argument.end())));
        }
        return dwso::start(std::move(command_line));
    } catch (const std::exception& exception) {
        dwso::showError(dwso::g_sink, std::format("dwso: {}", exception.what()));
        return dwso::exit_code::kError;
    }
}
