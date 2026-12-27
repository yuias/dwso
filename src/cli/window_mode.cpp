#include "cli/window_mode.h"

#include <windows.h>

#include <ole2.h>
#include <wil/resource.h>
#include <wil/result.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <format>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "cli/engine_access.h"
#include "cli/error.h"
#include "cli/window_state.h"
#include "contract/event.h"
#include "contract/intent.h"
#include "engine/downloads.h"
#include "front/program_info.h"
#include "platform/windows/folders.h"
#include "session/controller.h"
#include "shell/windows/clipboard.h"
#include "shell/windows/d2d_canvas.h"
#include "shell/windows/system_look.h"
#include "shell/windows/window.h"
#include "ui/look_tokens.h"
#include "ui/main_window.h"

namespace dwso {
namespace {

// How long a log-off waits for the queue. Windows gives a program 5 seconds to answer.
constexpr std::chrono::seconds kSessionEndWait(4);

// How many frames a window that is not shown draws; nothing without the variable, when the window is shown.
std::expected<std::optional<uint32_t>, Error> frameLimit() {
    const std::optional<std::wstring> value = environmentVariable(L"DWSO_GUI_EXIT_AFTER_FRAMES");
    if (!value) return std::optional<uint32_t>();
    uint32_t frames = 0;
    for (const wchar_t digit : *value) {
        if (digit < L'0' || digit > L'9') return std::unexpected(Error{"DWSO_GUI_EXIT_AFTER_FRAMES is not a number"});
        // All that are above one mean the same.
        frames = std::min<uint32_t>(frames * 10 + static_cast<uint32_t>(digit - L'0'), 1000);
    }
    if (value->empty()) return std::unexpected(Error{"DWSO_GUI_EXIT_AFTER_FRAMES is not a number"});
    return frames;
}

// Passes the request of a client of the pipe to end on to the window. The pipe is served from before the window is made
// until after it is gone, and a request that comes before it must not be lost.
class QuitRelay {
public:
    // From the engine thread.
    void request() {
        const std::scoped_lock lock(mutex_);
        requested_ = true;
        if (window_ != nullptr) window_->post(ui_event::Quit{});
    }

    // The window that is told, also of a request that has come already; null before the window is destroyed.
    void attach(Window* window) {
        const std::scoped_lock lock(mutex_);
        window_ = window;
        if (window_ != nullptr && requested_) window_->post(ui_event::Quit{});
    }

private:
    std::mutex mutex_;
    Window* window_ = nullptr;
    bool requested_ = false;
};

// Handles messages until `done` holds or the window is destroyed.
template <class Done>
void handleMessages(const Window& window, Done done) {
    MSG message{};
    while (window.hwnd() != nullptr && !done()) {
        const BOOL got = ::GetMessageW(&message, nullptr, 0, 0);
        THROW_LAST_ERROR_IF(got == -1);
        if (got == 0) return;  // WM_QUIT
        ::TranslateMessage(&message);
        ::DispatchMessageW(&message);
    }
}

// Returns when queue.json is written, or after kSessionEndWait. The engine thread does the work meanwhile: it posts to
// the window and never waits for its thread.
void saveQueueAtLogOff(Engine& engine, AppLog& log) {
    const auto promise = std::make_shared<std::promise<std::expected<void, Error>>>();
    std::future<std::expected<void, Error>> saved = promise->get_future();
    // The coroutine owns all that it uses, because it goes on when the wait is given up.
    const bool accepted = engine.run([promise](Downloads& downloads) -> asio::awaitable<void> {
        promise->set_value(co_await downloads.save());
    });
    if (!accepted) return;
    if (saved.wait_for(kSessionEndWait) != std::future_status::ready) {
        log.write(LogSeverity::Warn, "the queue was not saved at log-off in time");
    } else if (const std::expected<void, Error> result = saved.get(); !result) {
        log.write(LogSeverity::Error, "the queue was not saved at log-off: " + result.error().message);
    }
}

struct WindowRun {
    Engine& engine;
    const ConfigDir& config_dir;
    AppLog& log;
    std::optional<uint32_t> frames;
    const ProgramInfo& program;
    QuitRelay& quit;
    std::string& selected_folder;  // of the engine thread
    ErrorSink& sink;
};

// The window from its making to its closing; the controller has stopped when this returns. Gives why the window failed,
// if it did.
std::optional<std::string> showWindow(const WindowRun& run) {
    // Declared first, so that it outlives every COM object. Drops need OLE, which also initialises COM.
    THROW_IF_FAILED(::OleInitialize(nullptr));
    const auto ole = wil::scope_exit([] { ::OleUninitialize(); });

    Controller* controller = nullptr;  // what the window sends to, once there is one
    WindowServices services;
    services.send = [&controller](Intent intent) {
        if (controller != nullptr) controller->send(std::move(intent));
    };
    services.read_urls = readClipboardUrls;
    services.system_dark = systemUsesDark;
    // A window that is not shown has no icon either.
    services.tray = !run.frames;
    std::function<void()> save_for_log_off;  // once there is something to save
    services.session_end = [&save_for_log_off] {
        if (save_for_log_off) save_for_log_off();
    };

    const std::filesystem::path state_file = run.config_dir.path() / kWindowStateFile;
    const auto warn = [&log = run.log](const std::string& message) { log.write(LogSeverity::Warn, message); };
    const WindowStateFile saved = loadWindowState(state_file, warn);

    const tokens::Sizes& sizes = tokens::kComfortable;
    Window window(L"dwso", {.cx = static_cast<LONG>(sizes.page_width), .cy = static_cast<LONG>(sizes.page_height)},
                  Renderer::Software, std::move(services), Caption::Own);
    run.sink = detachConsole();
    run.log.write(LogSeverity::Info, "console detached");

    MainWindow screen(window, systemUsesDark(), run.program);
    screen.setLayout(saved.layout);
    window.attach(screen);
    bool has_snapshot = false;
    window.setOnEvent([&screen, &has_snapshot](const UiEvent& event) {
        screen.onEvent(event);
        has_snapshot = has_snapshot || std::holds_alternative<ui_event::SnapshotChanged>(event);
    });
    window.place(SIZE{.cx = std::lround(saved.width), .cy = std::lround(saved.height)}, saved.maximised);
    const auto write_state = [&window, &screen, &state_file, &warn] {
        const WindowPlacement& placement = window.placement();
        const std::expected<void, Error> written =
                saveWindowState(state_file, {.width = static_cast<float>(placement.size.cx),
                                             .height = static_cast<float>(placement.size.cy),
                                             .maximised = placement.maximised,
                                             .layout = screen.layout()});
        if (!written) warn(written.error().message);
    };
    // The state first: it is written at once, while the queue can take as long as the disk does.
    save_for_log_off = [&write_state, &run] {
        write_state();
        saveQueueAtLogOff(run.engine, run.log);
    };
    // Before what it uses is destroyed.
    const auto forget = wil::scope_exit([&save_for_log_off] { save_for_log_off = nullptr; });
    run.quit.attach(&window);
    const auto leave = wil::scope_exit([&run] { run.quit.attach(nullptr); });

    // After the window, so that it stops while the window can still be given its events.
    Controller running(
            run.engine,
            {.config_dir = run.config_dir,
             .sink = [&window](UiEvent event) { window.post(std::move(event)); },
             .select_folder = [&selected = run.selected_folder](const std::string& folder) { selected = folder; },
             .open_folder = openFolder,
             .log = [&log = run.log](LogLevel level,
                                     const std::string& message) { log.write(severityOf(level), message); }});
    controller = &running;

    // The first frame has the downloads, so that the window neither opens empty nor changes its theme at once.
    handleMessages(window, [&has_snapshot] { return has_snapshot; });
    window.drawNow();
    if (window.hwnd() != nullptr && window.failure().empty()) {
        run.log.write(LogSeverity::Info, "first frame drawn");
        if (!run.frames) {
            // Only a window that is shown can be dropped on.
            if (const std::expected<void, std::string> accepted = window.acceptDrops(); !accepted) {
                run.log.write(LogSeverity::Warn, "drops from other programs are off: " + accepted.error());
            }
            window.show();
        } else if (*run.frames <= 1) {
            window.closeWindow();
        }
    }
    handleMessages(window, [] { return false; });

    if (!window.failure().empty()) return window.failure();
    write_state();
    return std::nullopt;
}

}  // namespace

int runWindow(WindowModeContext context) {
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
        std::optional<std::string> failure;
        std::optional<std::string> unsaved;

        context.engine.auto_start = false;  // the window does not start interrupted downloads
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
                                   [&context, &unsaved](const std::optional<std::string>& save_error) {
                                       unsaved = save_error;
                                       if (save_error) return exit_code::kError;
                                       context.log.write(LogSeverity::Info, "window closed");
                                       return exit_code::kSuccess;
                                   }},
                          [&](Engine& engine) {
                              try {
                                  failure = showWindow({.engine = engine,
                                                        .config_dir = dir,
                                                        .log = context.log,
                                                        .frames = *frames,
                                                        .program = program,
                                                        .quit = quit,
                                                        .selected_folder = selected_folder,
                                                        .sink = sink});
                              } catch (const std::exception& error) {
                                  // Kept, so that the engine ends as it does after a window that was closed.
                                  failure = error.what();
                              }
                          });
        if (!code) {
            showError(sink, "Error: " + code.error().message);
            return code.error().code;
        }
        // Told only now: a message box would otherwise hold back the last save until it is closed.
        if (failure) {
            context.log.write(LogSeverity::Error, "the window failed: " + *failure);
            showError(sink, "dwso: the window failed: " + *failure);
        }
        if (unsaved) showError(sink, "Error: failed to save the queue: " + *unsaved);
        return failure ? exit_code::kError : *code;
    } catch (const std::exception& error) {
        showError(sink, std::format("dwso: {}", error.what()));
        return exit_code::kError;
    }
}

}  // namespace dwso
