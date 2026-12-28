// Starts the dwso.exe beside this program with the same arguments and without a console, and ends at once. dwso.exe is
// a console program, so that its commands can write to the shell that runs them. A shell therefore waits for it, and a
// shim of Scoop opens a console window for it that dwso cannot close. Neither happens with this program, which belongs
// to the window subsystem and starts dwso detached.

#include <windows.h>

#include <wil/resource.h>

#include <string>

namespace dwso {
namespace {

// This program does so little that std::filesystem, std::format and the libraries of dwso would be most of its size, so
// it calls Windows directly.

// An inheritable copy of a standard handle of this process. Null when it has none, as with a start from Explorer.
wil::unique_handle inheritableCopy(DWORD kind) {
    const HANDLE own = GetStdHandle(kind);
    wil::unique_handle copy;
    if (own != nullptr && own != INVALID_HANDLE_VALUE) {
        // The copy stays null for a handle that cannot be duplicated, which is one that the program does not have.
        DuplicateHandle(GetCurrentProcess(), own, GetCurrentProcess(), copy.put(), 0, TRUE, DUPLICATE_SAME_ACCESS);
    }
    return copy;
}

// The path of the dwso.exe beside this program.
std::wstring dwsoPath() {
    std::wstring path(MAX_PATH, L'\0');
    while (true) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length < path.size()) {
            path.resize(length);
            path.resize(path.rfind(L'\\') + 1);  // empty without a path, so that the start fails and is reported
            return path + L"dwso.exe";
        }
        path.resize(path.size() * 2);
    }
}

std::wstring errorText(DWORD error) {
    wil::unique_hlocal_string text;
    // With the mask the text has no line breaks and ends in a space.
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS |
                        FORMAT_MESSAGE_MAX_WIDTH_MASK;
    FormatMessageW(flags, nullptr, error, 0, reinterpret_cast<PWSTR>(text.put()), 0, nullptr);
    return (text ? text.get() : L"") + (L"(os error " + std::to_wstring(error) + L")");
}

// `arguments` is the command line after the name of the program. It is passed on as it is: split and quoted again, it
// could differ.
int run(const wchar_t* arguments) {
    const std::wstring dwso = dwsoPath();
    std::wstring command_line = L"\"" + dwso + L"\"";
    if (*arguments != L'\0') command_line += std::wstring(L" ") + arguments;

    const wil::unique_handle input = inheritableCopy(STD_INPUT_HANDLE);
    const wil::unique_handle output = inheritableCopy(STD_OUTPUT_HANDLE);
    const wil::unique_handle error_output = inheritableCopy(STD_ERROR_HANDLE);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (input || output || error_output) {
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = input.get();
        startup.hStdOutput = output.get();
        startup.hStdError = error_output.get();
    }

    wil::unique_process_information process;
    if (!CreateProcessW(dwso.c_str(), command_line.data(), nullptr, nullptr, TRUE, DETACHED_PROCESS, nullptr, nullptr,
                        &startup, &process)) {
        const std::wstring text = L"Cannot start dwso.\n" + dwso + L": " + errorText(GetLastError());
        MessageBoxW(nullptr, text.c_str(), L"dwso", MB_OK | MB_ICONERROR);
        return 1;
    }
    // Windows lets a program come to the front when the one in front started it. That is this program, so it passes the
    // right on. Without it the window of dwso opens behind the others, which is no reason to fail.
    AllowSetForegroundWindow(process.dwProcessId);
    return 0;
}

}  // namespace
}  // namespace dwso

int WINAPI wWinMain(HINSTANCE /*instance*/, HINSTANCE /*previous*/, PWSTR arguments, int /*show*/) {
    return dwso::run(arguments);
}
