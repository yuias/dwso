#include "support/process.h"

#include <windows.h>

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace dwso::testing {
namespace {

void check(BOOL succeeded, const char* call) {
    if (!succeeded) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), call);
    }
}

// As the C runtime of the started program splits its command line again.
void appendQuoted(std::wstring& line, std::wstring_view argument) {
    if (!line.empty()) line += L' ';
    line += L'"';
    size_t backslashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++backslashes;
        } else {
            // Backslashes count double only before a quote, which needs one more.
            if (c == L'"') line.append(backslashes + 1, L'\\');
            backslashes = 0;
        }
        line += c;
    }
    line.append(backslashes, L'\\');
    line += L'"';
}

// A pipe of which the process inherits one end.
struct Pipe {
    wil::unique_handle read;
    wil::unique_handle write;

    explicit Pipe(bool process_reads) {
        SECURITY_ATTRIBUTES inherited{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        check(CreatePipe(read.put(), write.put(), &inherited, 0), "CreatePipe");
        check(SetHandleInformation(process_reads ? write.get() : read.get(), HANDLE_FLAG_INHERIT, 0),
              "SetHandleInformation");
    }
};

}  // namespace

Environment currentEnvironment() {
    Environment environment;
    wchar_t* const block = GetEnvironmentStringsW();
    check(block != nullptr, "GetEnvironmentStringsW");
    for (const wchar_t* entry = block; *entry != L'\0';) {
        const std::wstring_view text = entry;
        // The names of the current directories of the drives begin with `=`.
        const size_t equals = text.find(L'=', 1);
        if (equals != std::wstring_view::npos) environment.emplace(text.substr(0, equals), text.substr(equals + 1));
        entry += text.size() + 1;
    }
    FreeEnvironmentStringsW(block);
    return environment;
}

Process::Process(const ProcessOptions& options) {
    job_.reset(CreateJobObjectW(nullptr, nullptr));
    check(job_ != nullptr, "CreateJobObjectW");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    check(SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)),
          "SetInformationJobObject");

    Pipe input(true);
    Pipe output(false);
    Pipe error_output(false);

    // The process gets these three handles only, and is in the job from its start.
    std::array<HANDLE, 3> handles{input.read.get(), output.write.get(), error_output.write.get()};
    HANDLE job = job_.get();
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
    std::vector<std::byte> buffer(size);
    auto* const attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    check(InitializeProcThreadAttributeList(attributes, 2, 0, &size), "InitializeProcThreadAttributeList");
    const std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, decltype(&DeleteProcThreadAttributeList)> list(
            attributes, &DeleteProcThreadAttributeList);
    check(UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(), sizeof(handles),
                                    nullptr, nullptr),
          "UpdateProcThreadAttribute");
    check(UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof(job), nullptr, nullptr),
          "UpdateProcThreadAttribute");

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = handles[0];
    startup.StartupInfo.hStdOutput = handles[1];
    startup.StartupInfo.hStdError = handles[2];
    startup.lpAttributeList = attributes;

    std::wstring command_line;
    appendQuoted(command_line, options.program.native());
    for (const std::wstring& argument : options.arguments) appendQuoted(command_line, argument);
    if (!options.raw_arguments.empty()) command_line += L' ' + options.raw_arguments;
    std::wstring environment;
    for (const auto& [name, value] : options.environment) {
        environment += name + L'=' + value;
        environment += L'\0';
    }
    environment += L'\0';

    PROCESS_INFORMATION information{};
    check(CreateProcessW(options.program.c_str(), command_line.data(), nullptr, nullptr, TRUE,
                         CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                         environment.data(), options.working_directory.c_str(), &startup.StartupInfo, &information),
          "CreateProcessW");
    CloseHandle(information.hThread);
    process_.reset(information.hProcess);

    input_ = std::move(input.write);
    output_.pipe = std::move(output.read);
    error_output_.pipe = std::move(error_output.read);
    output_.reader = std::thread(read, std::ref(output_));
    error_output_.reader = std::thread(read, std::ref(error_output_));
    watchdog_ = std::thread([this, limit = options.limit] {
        if (WaitForSingleObject(process_.get(), static_cast<DWORD>(limit.count())) == WAIT_TIMEOUT) {
            timed_out_ = true;
            endJob();
        }
    });
}

Process::~Process() {
    closeInput();
    endJob();
    WaitForSingleObject(process_.get(), INFINITE);
    watchdog_.join();
    if (output_.reader.joinable()) output_.reader.join();
    if (error_output_.reader.joinable()) error_output_.reader.join();
}

void Process::writeInput(std::string_view data) {
    while (!data.empty() && input_) {
        DWORD written = 0;
        const auto size = static_cast<DWORD>(std::min<size_t>(data.size(), MAXDWORD));
        if (!WriteFile(input_.get(), data.data(), size, &written, nullptr)) return;
        data.remove_prefix(written);
    }
}

bool Process::waitForOutput(std::string_view text) {
    std::unique_lock lock(output_.mutex);
    output_.changed.wait(lock, [&] { return output_.ended || output_.data.contains(text); });
    return output_.data.contains(text);
}

std::optional<uint32_t> Process::waitForExit() {
    WaitForSingleObject(process_.get(), INFINITE);  // the watchdog limits it
    if (timed_out_) return std::nullopt;
    DWORD code = 0;
    check(GetExitCodeProcess(process_.get(), &code), "GetExitCodeProcess");
    return code;
}

std::optional<uint32_t> Process::wait() {
    const std::optional<uint32_t> code = waitForExit();
    // What the process left behind would keep the pipes open.
    endJob();
    if (output_.reader.joinable()) output_.reader.join();
    if (error_output_.reader.joinable()) error_output_.reader.join();
    return code;
}

void Process::read(Stream& stream) {
    std::array<char, 4096> buffer{};
    DWORD count = 0;
    while (ReadFile(stream.pipe.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) {
        const std::lock_guard lock(stream.mutex);
        stream.data.append(buffer.data(), count);
        stream.changed.notify_all();
    }
    const std::lock_guard lock(stream.mutex);
    stream.ended = true;
    stream.changed.notify_all();
}

std::string Process::text(Stream& stream) {
    const std::lock_guard lock(stream.mutex);
    return stream.data;
}

void Process::endJob() { TerminateJobObject(job_.get(), 1); }

}  // namespace dwso::testing
