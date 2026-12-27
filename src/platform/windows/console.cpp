#include "platform/windows/console.h"

#include <windows.h>

#include <wil/resource.h>

#include <algorithm>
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
