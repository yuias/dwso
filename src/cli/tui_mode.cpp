#include "cli/tui_mode.h"

#include <windows.h>

#include <wil/resource.h>
#include <wil/result.h>

#include <array>
#include <chrono>
#include <expected>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "contract/event.h"
#include "contract/intent.h"
#include "platform/windows/console.h"
#include "platform/windows/terminal.h"
#include "session/controller.h"
#include "shell/windows/clipboard.h"
#include "tui/loop.h"
#include "tui/tui_screen.h"

namespace dwso {
namespace {

// The columns and lines that are drawn where there is no terminal to ask.
constexpr std::pair<int, int> kSizeWithoutTerminal{120, 40};

// The events of the core on their way to the thread of the loop.
class Inbox {
public:
    // From any thread.
    void put(UiEvent event) {
        {
            const std::scoped_lock lock(mutex_);
            events_.push_back(std::move(event));
        }
        signal_.SetEvent();
    }
    std::vector<UiEvent> take() {
        const std::scoped_lock lock(mutex_);
        return std::exchange(events_, {});
    }
    // Signalled when an event has come.
    HANDLE signal() const { return signal_.get(); }

private:
    std::mutex mutex_;
    std::vector<UiEvent> events_;
    wil::unique_event signal_{wil::EventOptions::None};  // reset by the wait that it ends
};

// The loop on the inbox and, when there is one, the terminal. Without a terminal nothing is typed, what is drawn is
// dropped, and there is no console that could ask the program to end.
class ProgramPort final : public TuiPort {
public:
    ProgramPort(Inbox& inbox, Terminal* terminal, const StopEvent* stop)
        : inbox_(inbox), terminal_(terminal), stop_(stop) {}

    Woke wait(std::optional<std::chrono::milliseconds> limit) override {
        std::array<HANDLE, 3> handles{};
        std::array<Woke, 3> wakes{};
        DWORD count = 0;
        const auto add = [&](HANDLE handle, Woke woke) {
            handles[count] = handle;
            wakes[count] = woke;
            ++count;
        };
        // Of those that are ready the wait takes the first. The stop is before the input, so that the closing of the
        // terminal ends the loop and is not a read that fails.
        if (stop_ != nullptr) add(stop_->handle(), Woke::Stop);
        add(inbox_.signal(), Woke::Events);
        if (terminal_ != nullptr) add(terminal_->input(), Woke::Input);
        const DWORD time = limit ? static_cast<DWORD>(limit->count()) : INFINITE;
        const DWORD result = ::WaitForMultipleObjects(count, handles.data(), FALSE, time);
        if (result == WAIT_TIMEOUT) return Woke::TimeOut;
        THROW_LAST_ERROR_IF(result >= WAIT_OBJECT_0 + count);
        return wakes[result - WAIT_OBJECT_0];
    }

    std::vector<UiEvent> takeEvents() override { return inbox_.take(); }

    std::expected<std::u16string, Error> read() override {
        if (terminal_ == nullptr) return std::u16string();
        return terminal_->read();
    }

    std::pair<int, int> size() override {
        if (terminal_ == nullptr) return kSizeWithoutTerminal;
        const COORD size = terminal_->size();
        return {size.X, size.Y};
    }

    void write(std::string_view frame) override {
        if (terminal_ != nullptr) terminal_->write(frame);
    }

    std::chrono::steady_clock::time_point now() override { return std::chrono::steady_clock::now(); }

private:
    Inbox& inbox_;
    Terminal* terminal_;
    const StopEvent* stop_;
};

class ProgramHost final : public CommandHost {
public:
    void send(Intent intent) override {
        if (controller != nullptr) controller->send(std::move(intent));
    }
    std::expected<UrlInput, ClipboardError> readUrls() override { return readClipboardUrls(); }
    bool writeClipboard(std::string_view text) override {
        // The clipboard wants a window that owns what is put into it. One that only takes messages is never seen.
        const wil::unique_hwnd owner(
                ::CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr));
        return owner && writeClipboardText(owner.get(), text);
    }

    Controller* controller = nullptr;  // once there is one
};

// The terminal interface from its making to its end; the console is as it was when this returns. `stop` is made here
// and lives longer.
std::optional<FrontEndFailure> showTui(const FrontEndRun& run, std::optional<StopEvent>& stop) {
    // Declared first, so that the console is given back after all that uses it.
    std::optional<Terminal> terminal;
    if (run.frames) {
        // Drawing changes the console that a process has, so it gives up the one of whoever started it.
        run.sink = detachConsole();
    } else {
        std::expected<Terminal, Error> opened = Terminal::open();
        if (!opened) return FrontEndFailure{.message = std::move(opened.error().message), .refused = true};
        terminal.emplace(std::move(*opened));
        // After the console exists, because a new console starts without handlers.
        stop.emplace();
    }

    Inbox inbox;
    run.quit.attach([&inbox] { inbox.put(ui_event::Quit{}); });
    const auto leave = wil::scope_exit([&run] { run.quit.attach(nullptr); });
    ProgramPort port(inbox, terminal ? &*terminal : nullptr, stop ? &*stop : nullptr);
    ProgramHost host;
    TuiScreen screen(host, run.program,
                     [&log = run.log](std::string_view warning) { log.write(LogSeverity::Warn, warning); });
    // After the inbox and the screen, so that it stops while they are there.
    Controller controller(run.engine, controllerOptions(run, [&inbox](UiEvent event) { inbox.put(std::move(event)); }));
    host.controller = &controller;

    const std::expected<void, Error> ran =
            runLoop(port, screen,
                    {.first_frame = [&log = run.log] { log.write(LogSeverity::Info, "first frame drawn"); },
                     .end_after_first_frame = run.frames && *run.frames <= 1,
                     .dropped =
                             [&log = run.log](std::string_view sequence) {
                                 log.write(LogSeverity::Trace, "ignored from the terminal: " + std::string(sequence));
                             }});
    if (!ran) return FrontEndFailure{.message = ran.error().message};
    return std::nullopt;
}

}  // namespace

int runTui(TuiModeContext context) {
    // Outlives the terminal interface, so that the closing of the terminal or a Ctrl+C during the last save does not
    // end the process before the queue is written.
    std::optional<StopEvent> stop;
    return runFrontEnd(std::move(context), "terminal interface",
                       [&stop](const FrontEndRun& run) { return showTui(run, stop); });
}

}  // namespace dwso
