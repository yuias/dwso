#include "cli/script_commands.h"

#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/file.h"
#include "base/thread.h"
#include "cli/error.h"
#include "cli/report.h"
#include "cli/report_json.h"
#include "engine/script_hooks.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/task.h"
#include "script/engine.h"
#include "script/events.h"
#include "script/files.h"

namespace dwso {
namespace {

// The configuration, with the warning when it did not load.
Config loadConfig(const ScriptContext& context, CommandResult& result) {
    ConfigFile file(context.config_dir.configFile(), context.default_directory);
    Config config = file.load();
    result.warnings = loadWarningText(file.error(), std::nullopt);
    return config;
}

void fail(CommandResult& result, int code, std::string_view message) {
    result.code = code;
    std::format_to(std::back_inserter(result.errors), "Error: {}\n", message);
}

void run(const command::ScriptList& command, const ScriptContext& context, CommandResult& result) {
    const Config config = loadConfig(context, result);
    if (!config.scripts.enabled) {
        // A program that reads JSON gets JSON also then.
        result.output = command.json ? scriptListJson({}) : "Scripts are globally disabled\n";
        return;
    }
    std::vector<ScriptState> scripts;
    for (const std::filesystem::path& file : scanScriptFiles(scriptsDirectory(context.config_dir, config.scripts))) {
        std::string name = pathText(file);
        const auto found = config.scripts.files.find(name);
        const bool enabled = found == config.scripts.files.end() || found->second;
        if (enabled || !command.enabled_only) scripts.push_back({.name = std::move(name), .enabled = enabled});
    }
    result.output = command.json ? scriptListJson(scripts) : scriptListText(scripts);
}

// The names of the script API, and their spelling with underscores.
std::optional<ScriptEvent> eventOfArgument(std::string_view argument) {
    if (argument == "before_request") return ScriptEvent::BeforeRequest;
    if (argument == "headers_received") return ScriptEvent::HeadersReceived;
    if (argument == "error_occurred") return ScriptEvent::Error;
    return scriptEventOf(argument);
}

// Loads this file alone and runs its beforeRequest handlers on an event that has the URL only. The switches do not
// count: the script that is named is the one under test.
void run(const command::ScriptTest& command, const ScriptContext& context, CommandResult& result) {
    if (command.name.empty() || command.name.find_first_of("/\\") != std::string::npos) {
        fail(result, exit_code::kInvalidInput, std::format("invalid script name: \"{}\"", command.name));
        return;
    }
    const Config config = loadConfig(context, result);
    ScriptOptions options = scriptOptions(context.config_dir, config.scripts);
    const std::optional<std::string> file = findScript(options.directory, command.name);
    if (!file) {
        fail(result, exit_code::kNotFound, "Script not found: " + command.name);
        return;
    }
    const std::optional<ScriptEvent> event = eventOfArgument(command.event);
    if (!event) {
        fail(result, exit_code::kInvalidInput,
             std::format("Invalid event: {}. Valid events: beforeRequest, headersReceived, authRequired, completed, "
                         "errorOccurred, progress",
                         command.event));
        return;
    }
    result.output = scriptTestText(command.name, scriptEventName(*event), command.url);

    options.now = context.now;
    options.log = [&context](LogLevel level, const std::string& message) {
        const LogSeverity severity = level == LogLevel::Error  ? LogSeverity::Error
                                     : level == LogLevel::Warn ? LogSeverity::Warn
                                                               : LogSeverity::Info;
        context.log.write(severity, message);
    };
    // The machine needs the stack of the script thread.
    Thread thread(2 * options.limits.stack_bytes, [&] {
        const auto engine = ScriptEngine::create(options);
        if (!engine) {
            fail(result, exit_code::kError, "Cannot run scripts: " + engine.error().message);
            return;
        }
        if (const auto loaded = (*engine)->loadOnly(*file); !loaded) {
            fail(result, exit_code::kError, std::format("Failed to load script {}: {}", *file, loaded.error().message));
            return;
        }
        if (*event != ScriptEvent::BeforeRequest) {
            result.output += "Note: Only 'beforeRequest' event is currently supported for testing\n";
            return;
        }
        BeforeRequestEvent request{.url = command.url};
        const HandlerReport done = (*engine)->run(request, ScriptSwitches{});
        for (const std::string& error : done.errors) fail(result, exit_code::kError, error);
        if (done.errors.empty()) result.output += scriptResultText(request, done.stopped);
    });
    thread.join();
}

void run(const command::ScriptReload& /*command*/, const ScriptContext& /*context*/, CommandResult& result) {
    result.output =
            "No dwso daemon is running; there is nothing to reload.\n"
            "Start one with 'dwso --headless' to enable live script reload.\n";
}

}  // namespace

CommandResult runScriptCommand(const Command& command, const ScriptContext& context) {
    CommandResult result;
    std::visit(
            [&](const auto& body) {
                if constexpr (requires { run(body, context, result); }) {
                    run(body, context, result);
                } else {
                    throw std::logic_error("not a command on scripts");
                }
            },
            command);
    return result;
}

}  // namespace dwso
