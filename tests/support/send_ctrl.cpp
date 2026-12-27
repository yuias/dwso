// Sends Ctrl+C or Ctrl+Break to one process, as the keys in its console do: `send_ctrl <pid> c|break`. It is a
// program of its own, because it has to leave its console for that of the process.

#include <windows.h>

#include <wil/resource.h>

#include <cstdlib>
#include <string_view>

namespace {

HANDLE g_received = nullptr;

BOOL WINAPI onControl(DWORD /*event*/) {
    SetEvent(g_received);
    return TRUE;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return 2;
    const DWORD pid = std::wcstoul(argv[1], nullptr, 10);
    const DWORD event = std::wstring_view(argv[2]) == L"break" ? CTRL_BREAK_EVENT : CTRL_C_EVENT;
    FreeConsole();
    if (!AttachConsole(pid)) return 3;
    // The event reaches every process of the console, so it is sent only when there is nobody else in it.
    DWORD processes[3] = {};
    if (GetConsoleProcessList(processes, 3) != 2) return 4;

    wil::unique_event received(wil::EventOptions::ManualReset);
    g_received = received.get();
    SetConsoleCtrlHandler(nullptr, FALSE);
    if (!SetConsoleCtrlHandler(onControl, TRUE)) return 5;
    if (!GenerateConsoleCtrlEvent(event, 0)) return 6;
    // Its own copy shows that the console has handed the event out.
    return received.wait(10000) ? 0 : 7;
}
