#ifndef DWSO_TESTS_SUPPORT_PROCESS_H_
#define DWSO_TESTS_SUPPORT_PROCESS_H_

#include <windows.h>

#include <wil/resource.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dwso::testing {

// Windows compares the names of environment variables without case.
struct EnvironmentNameLess {
    bool operator()(const std::wstring& left, const std::wstring& right) const {
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};
using Environment = std::map<std::wstring, std::wstring, EnvironmentNameLess>;

Environment currentEnvironment();

struct ProcessOptions {
    std::filesystem::path program;
    std::vector<std::wstring> arguments;  // without the name of the program
    std::filesystem::path working_directory;
    Environment environment;  // the whole environment of the process
    std::chrono::milliseconds limit = std::chrono::seconds(30);
    std::wstring raw_arguments = {};  // after the others, put on the command line as it is
};

// A process without a console window, in a job that ends it, and whatever it started, with this object or when it has
// run for `limit`.
class Process {
public:
    explicit Process(const ProcessOptions& options);  // throws std::system_error when the program cannot be started
    ~Process();
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    // Writes to standard input. A process that has ended or closed it does not take the rest.
    void writeInput(std::string_view data);
    void closeInput() { input_.reset(); }

    // Waits until standard output holds `text`. False when the output ended without it.
    bool waitForOutput(std::string_view text);

    // Waits for the end of the process and returns its exit code. Empty when the limit ended it.
    std::optional<uint32_t> wait();

    // The same, but what the process started goes on running until wait() or the end of this object.
    std::optional<uint32_t> waitForExit();

    std::string output() { return text(output_); }
    std::string errorOutput() { return text(error_output_); }

private:
    // What one thread reads from a pipe of the process.
    struct Stream {
        wil::unique_handle pipe;
        std::mutex mutex;
        std::condition_variable changed;
        std::string data;
        bool ended = false;
        std::thread reader;
    };

    static void read(Stream& stream);
    static std::string text(Stream& stream);
    void endJob();

    wil::unique_handle job_;
    wil::unique_handle process_;
    wil::unique_handle input_;
    Stream output_;
    Stream error_output_;
    std::thread watchdog_;
    std::atomic<bool> timed_out_ = false;
};

}  // namespace dwso::testing

#endif  // DWSO_TESTS_SUPPORT_PROCESS_H_
