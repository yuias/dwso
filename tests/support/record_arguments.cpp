// Stands in for dwso.exe in the tests of dwsow. It records its arguments, one in each line, and then its command line,
// in a file beside it and on standard output, writes its process id to another file, repeats its standard input, and
// stays until a file `go` appears beside it, for at most 10 seconds.

#include <windows.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>

#include "base/file.h"
#include "base/utf.h"
#include "platform/windows/folders.h"

namespace {

void write(DWORD stream, std::string_view text) {
    DWORD written = 0;
    WriteFile(GetStdHandle(stream), text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

std::string utf8(std::wstring_view text) { return dwso::toUtf8(std::u16string(text.begin(), text.end())); }

}  // namespace

int wmain(int argc, wchar_t** argv) {
    const auto program = dwso::programPath();
    if (!program) return 100;
    const std::filesystem::path directory = program->parent_path();

    std::string record;
    for (int i = 1; i < argc; ++i) record += utf8(argv[i]) + "\n";
    record += utf8(GetCommandLineW()) + "\n";
    if (!dwso::writeAtomic(directory / "record.txt", record)) return 101;
    if (!dwso::writeAtomic(directory / "pid.txt", std::to_string(GetCurrentProcessId()))) return 101;
    std::array<char, 4096> input{};
    DWORD count = 0;
    while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), input.data(), static_cast<DWORD>(input.size()), &count, nullptr) &&
           count > 0) {
        write(STD_OUTPUT_HANDLE, {input.data(), count});
    }
    write(STD_ERROR_HANDLE, "to standard error\n");
    write(STD_OUTPUT_HANDLE, record + "waiting\n");

    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!std::filesystem::exists(directory / "go")) {
        if (std::chrono::steady_clock::now() > end) return 102;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    write(STD_OUTPUT_HANDLE, "released\n");
    return 0;
}
