#include "cli/front_end.h"

#include <exception>
#include <format>
#include <utility>

#include "cli/engine_access.h"
#include "cli/error.h"
#include "cli/frame_limit.h"
#include "platform/windows/folders.h"

namespace dwso {

void QuitRelay::request() {
    const std::scoped_lock lock(mutex_);
    requested_ = true;
    if (quit_) quit_();
}

void QuitRelay::attach(std::function<void()> quit) {
    const std::scoped_lock lock(mutex_);
    quit_ = std::move(quit);
    if (quit_ && requested_) quit_();
}

ControllerOptions controllerOptions(const FrontEndRun& run, std::function<void(UiEvent)> sink) {
    return {.config_dir = run.config_dir,
            .sink = std::move(sink),
            .select_folder = [&selected = run.selected_folder](const std::string& folder) { selected = folder; },
            .open_folder = openFolder,
            .log = [&log = run.log](LogLevel level,
                                    const std::string& message) { log.write(severityOf(level), message); }};
}

int runFrontEnd(FrontEndContext context, std::string_view name, const ShowFrontEnd& show) {
    ErrorSink sink = context.sink;
    try {
        const std::expected<std::optional<uint32_t>, Error> frames = frameLimit();
        if (!frames) {
            showError(sink, "Error: " + frames.error().message);
            return exit_code::kError;
        }

        // Both are used by the handlers of the pipe, so they live until the engine has ended.
        QuitRelay quit;
        std::string selected_folder;
        std::optional<FrontEndFailure> failure;
        std::optional<std::string> unsaved;

        context.engine.auto_start = false;  // interrupted downloads are not started
        context.engine.run_scripts = true;
        const ConfigDir dir = context.engine.config_dir;
        const ProgramInfo program{.version = std::move(context.about_version),
                                  .pipe = context.pipe_name.value_or(std::string())};
        const std::expected<int, CliError> code =
                runHosted({.engine = std::move(context.engine),
                           .pipe_name = std::move(context.pipe_name),
                           .pipe = context.pipe,
                           .take_writer_lock = std::move(context.take_writer_lock),
                           .request_stop = [&quit] { quit.request(); },
                           .version = std::move(context.version),
                           .pid = context.pid,
                           .log = context.log,
                           // Nothing is written to them: a file that did not load ends the start.
                           .io = {.out = [](std::string_view /*text*/) {},
                                  .err = [](std::string_view text) { writeError(text); }},
                           .refuse_broken_files = true,
                           .default_folder = [&selected_folder] { return selected_folder; },
                           .ended =
                                   [&context, &unsaved, name](const std::optional<std::string>& save_error) {
                                       unsaved = save_error;
                                       if (save_error) return exit_code::kError;
                                       context.log.write(LogSeverity::Info, std::format("{} closed", name));
                                       return exit_code::kSuccess;
                                   }},
                          [&](Engine& engine) {
                              try {
                                  failure = show({.engine = engine,
                                                  .config_dir = dir,
                                                  .log = context.log,
                                                  .frames = *frames,
                                                  .program = program,
                                                  .quit = quit,
                                                  .selected_folder = selected_folder,
                                                  .sink = sink});
                              } catch (const std::exception& error) {
                                  // Kept, so that the engine ends as it does after a front end that was closed.
                                  failure = FrontEndFailure{.message = error.what()};
                              }
                          });
        if (!code) {
            showError(sink, "Error: " + code.error().message);
            return code.error().code;
        }
        // Told only now: a message box would otherwise hold back the last save until it is closed.
        if (failure && failure->refused) {
            context.log.write(LogSeverity::Error, failure->message);
            showError(sink, "Error: " + failure->message);
        } else if (failure) {
            context.log.write(LogSeverity::Error, std::format("the {} failed: {}", name, failure->message));
            showError(sink, std::format("dwso: the {} failed: {}", name, failure->message));
        }
        if (unsaved) showError(sink, "Error: failed to save the queue: " + *unsaved);
        return failure ? exit_code::kError : *code;
    } catch (const std::exception& error) {
        showError(sink, std::format("dwso: {}", error.what()));
        return exit_code::kError;
    }
}

}  // namespace dwso
