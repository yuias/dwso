#include "platform/windows/console.h"

#include <windows.h>

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <system_error>

#include "base/utf.h"

namespace dwso {
namespace {

// Lives as long as the process: the handler runs on a thread of Windows, which could still be in it when a StopEvent
// is destroyed.
HANDLE stopHandle() {
    static const wil::unique_event event(wil::EventOptions::ManualReset);
    return event.get();
}

std::atomic<bool> g_interrupted = false;  // by Ctrl+C or Ctrl+Break

BOOL WINAPI onControl(DWORD event) {
    // The second one goes on to the handler of Windows, which ends the process.
    if ((event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) && g_interrupted.exchange(true)) return FALSE;
    SetEvent(stopHandle());
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) Sleep(INFINITE);
    return TRUE;
}

[[noreturn]] void fail(DWORD error, const char* what) {
    throw std::system_error(static_cast<int>(error), std::system_category(), what);
}

// False when it cannot be written, which for a console means that it is gone.
bool writeConsole(HANDLE console, std::string_view text) {
    const std::u16string wide = toUtf16(text);
    for (size_t done = 0; done < wide.size();) {
        const auto size = static_cast<DWORD>(std::min<size_t>(wide.size() - done, MAXDWORD));
        DWORD written = 0;
        if (!WriteConsoleW(console, wide.data() + done, size, &written, nullptr) || written == 0) return false;
        done += written;
    }
    return true;
}

}  // namespace

bool writeText(HANDLE output, std::string_view text) {
    if (output == nullptr || output == INVALID_HANDLE_VALUE) return true;
    DWORD mode = 0;
    if (GetConsoleMode(output, &mode)) return writeConsole(output, text);
    while (!text.empty()) {
        const auto size = static_cast<DWORD>(std::min<size_t>(text.size(), MAXDWORD));
        DWORD written = 0;
        if (!WriteFile(output, text.data(), size, &written, nullptr)) {
            const DWORD error = GetLastError();
            // A pipe whose reader has closed gives one of these.
            if (error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED) return false;
            // The process was given a handle that is closed.
            if (error == ERROR_INVALID_HANDLE) return true;
            fail(error, "cannot write the output");
        }
        text.remove_prefix(written);
    }
    return true;
}

bool writeOutput(std::string_view text) { return writeText(GetStdHandle(STD_OUTPUT_HANDLE), text); }

void writeError(std::string_view text) noexcept {
    try {
        writeText(GetStdHandle(STD_ERROR_HANDLE), text);
    } catch (...) {  // NOLINT(bugprone-empty-catch)
        // There is nowhere to report it.
    }
}

ErrorSink errorSink(const StdioFacts& facts) {
    if (facts.stderr_valid && !facts.stderr_is_console) return ErrorSink::Stderr;
    // A shell or a parent owns the console and shows what is written to it.
    if (facts.console_processes >= 2) return ErrorSink::Stderr;
    // A console without a window, as under a pseudo console, is read by whoever made it.
    if (facts.console_processes == 1 && !facts.console_window) return ErrorSink::Stderr;
    return ErrorSink::MessageBox;
}

ErrorSink sinkWithoutConsole(const StdioFacts& facts) {
    return facts.stderr_valid && !facts.stderr_is_console ? ErrorSink::Stderr : ErrorSink::MessageBox;
}

StdioFacts stdioFacts() {
    const HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
    const bool present = error != nullptr && error != INVALID_HANDLE_VALUE;
    DWORD mode = 0;
    // Too small for more than two, which still gives their number.
    std::array<DWORD, 2> processes{};
    return {.stderr_valid = present && GetFileType(error) != FILE_TYPE_UNKNOWN,
            .stderr_is_console = present && GetConsoleMode(error, &mode) != FALSE,
            .console_processes = GetConsoleProcessList(processes.data(), static_cast<DWORD>(processes.size())),
            .console_window = GetConsoleWindow() != nullptr};
}

ErrorSink detachConsole() {
    const ErrorSink sink = sinkWithoutConsole(stdioFacts());
    constexpr std::array<DWORD, 3> kStreams = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    // Asked first: once the console is gone its handles no longer answer.
    std::array<bool, kStreams.size()> on_console{};
    std::ranges::transform(kStreams, on_console.begin(), [](DWORD stream) {
        DWORD mode = 0;
        return GetConsoleMode(GetStdHandle(stream), &mode) != FALSE;
    });
    FreeConsole();  // fails without a console, which is the state that is wanted
    // A file that is opened from now on can get the value of a closed handle of the console, and what is written to the
    // stream would go into that file.
    for (size_t i = 0; i < kStreams.size(); ++i) {
        if (on_console[i]) SetStdHandle(kStreams[i], nullptr);
    }
    return sink;
}

void showError(ErrorSink sink, std::string_view message) noexcept {
    try {
        if (sink == ErrorSink::Stderr) {
            writeError(std::string(message) + "\n");
            return;
        }
        const std::u16string wide = toUtf16(message);
        MessageBoxW(nullptr, std::wstring(wide.begin(), wide.end()).c_str(), L"dwso", MB_OK | MB_ICONERROR);
    } catch (...) {  // NOLINT(bugprone-empty-catch)
        // There is nowhere else to tell it.
    }
}

StopEvent::StopEvent() {
    ResetEvent(stopHandle());
    g_interrupted = false;
    // A parent that started this process in a group of its own has turned Ctrl+C off for it.
    SetConsoleCtrlHandler(nullptr, FALSE);
    if (!SetConsoleCtrlHandler(onControl, TRUE)) fail(GetLastError(), "SetConsoleCtrlHandler");
}

StopEvent::~StopEvent() { SetConsoleCtrlHandler(onControl, FALSE); }

void StopEvent::set() { SetEvent(stopHandle()); }

void StopEvent::wait() const { WaitForSingleObject(stopHandle(), INFINITE); }

bool StopEvent::waitFor(std::chrono::milliseconds limit) const {
    const auto time = static_cast<DWORD>(std::clamp<long long>(limit.count(), 0, INFINITE - 1));
    return WaitForSingleObject(stopHandle(), time) == WAIT_OBJECT_0;
}

}  // namespace dwso
