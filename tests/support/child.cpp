// The program that the tests of Process start. What it does is chosen by its first argument.

#include <windows.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

#include "base/utf.h"

namespace {

void write(DWORD stream, std::string_view text) {
    DWORD written = 0;
    WriteFile(GetStdHandle(stream), text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

std::string utf8(std::wstring_view text) { return dwso::toUtf8(std::u16string(text.begin(), text.end())); }

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 100;
    const std::wstring_view mode = argv[1];
    if (mode == L"copy") {
        // Standard input to standard output, a text to standard error, and the given exit code.
        std::array<char, 4096> buffer{};
        DWORD count = 0;
        while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), buffer.data(), static_cast<DWORD>(buffer.size()), &count,
                        nullptr) &&
               count > 0) {
            write(STD_OUTPUT_HANDLE, {buffer.data(), count});
        }
        write(STD_ERROR_HANDLE, "copied");
        return argc > 2 ? std::stoi(argv[2]) : 0;
    }
    if (mode == L"report") {
        // The further arguments, the working directory and the variable DWSO_EXAMPLE, one in each line.
        for (int i = 2; i < argc; ++i) write(STD_OUTPUT_HANDLE, utf8(argv[i]) + "\n");
        write(STD_OUTPUT_HANDLE, utf8(std::filesystem::current_path().native()) + "\n");
        std::array<wchar_t, 256> value{};
        const DWORD length = GetEnvironmentVariableW(L"DWSO_EXAMPLE", value.data(), static_cast<DWORD>(value.size()));
        write(STD_OUTPUT_HANDLE, utf8({value.data(), length}) + "\n");
        return 0;
    }
    if (mode == L"parent") {
        // Starts another of itself, which holds the same standard output, and both stay.
        std::wstring command_line = L"\"" + std::wstring(argv[0]) + L"\" stay";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION information{};
        if (!CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup,
                            &information)) {
            return 101;
        }
        CloseHandle(information.hThread);
        CloseHandle(information.hProcess);
    }
    write(STD_OUTPUT_HANDLE, "staying\n");
    Sleep(60'000);
    return 0;
}
