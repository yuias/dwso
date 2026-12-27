#include "cli/window_mode.h"

#include <windows.h>

#include <ole2.h>
#include <wil/resource.h>
#include <wil/result.h>

#include <chrono>
#include <cmath>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "cli/window_state.h"
#include "contract/event.h"
#include "contract/intent.h"
#include "engine/downloads.h"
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

// The window from its making to its closing; the controller has stopped when this returns. Gives why the window failed,
// if it did.
std::optional<FrontEndFailure> showWindow(const FrontEndRun& run) {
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
    run.quit.attach([&window] { window.post(ui_event::Quit{}); });
    const auto leave = wil::scope_exit([&run] { run.quit.attach(nullptr); });

    // After the window, so that it stops while the window can still be given its events.
    Controller running(run.engine, controllerOptions(run, [&window](UiEvent event) { window.post(std::move(event)); }));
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

    if (!window.failure().empty()) return FrontEndFailure{.message = window.failure()};
    write_state();
    return std::nullopt;
}

}  // namespace

int runWindow(WindowModeContext context) { return runFrontEnd(std::move(context), "window", showWindow); }

}  // namespace dwso
