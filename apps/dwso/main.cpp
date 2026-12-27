// The download manager. In this version it only reads its command line: the commands and the daemon are not there yet.

#include <windows.h>

#include <wil/resource.h>

#include <csignal>
#include <exception>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/utf.h"
#include "cli/arguments.h"
#include "cli/error.h"
#include "log/app_log.h"
#include "platform/windows/console.h"
#include "platform/windows/folders.h"

namespace dwso {
namespace {

AppLog* g_log = nullptr;  // for onAbort, while there is one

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

// Writes `Error: <message>` and gives the exit code.
int failed(const CliError& error) {
    writeError(std::format("Error: {}\n", error.message));
    return error.code;
}

int run(const Arguments& arguments) {
    if (!arguments.command && !arguments.global.headless) {
        const std::string_view mode = arguments.global.tui ? "the terminal interface" : "the window";
        return failed({.message = std::format("{} is not available in this version yet; run dwso --headless", mode)});
    }
    if (commandName(arguments).starts_with("script ")) {
        return failed({.message = "scripts are not available in this version yet"});
    }
    return failed({.message = "not implemented yet"});
}

int start(std::vector<std::string> command_line) {
    const auto arguments = parseArguments(std::move(command_line));
    if (!arguments) {
        // Help, the version or a usage error. Nothing is created for them.
        writeOutput(arguments.error().output);
        writeError(arguments.error().error);
        return arguments.error().code;
    }

    const auto& config = arguments->global.config;
    const auto dir =
            resolveConfigDir(processConfigDirLookup(config ? std::optional(pathFromText(*config)) : std::nullopt));
    if (!dir) {
        writeError(std::format("dwso: find the config directory: {}\n", dir.error().message));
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
    return run(*arguments);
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
        dwso::writeError(std::format("dwso: {}\n", exception.what()));
        return dwso::exit_code::kError;
    }
}
