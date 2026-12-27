#ifndef DWSO_CLI_STREAMS_H_
#define DWSO_CLI_STREAMS_H_

#include <format>
#include <functional>
#include <string>
#include <string_view>

#include "cli/error.h"

namespace dwso {

// Where a command writes, as it goes: standard output and standard error in the program.
struct Streams {
    std::function<void(std::string_view)> out;
    std::function<void(std::string_view)> err;
};

// What a command that has nothing to show before it ends says, and its exit code. `warnings` go to standard error
// before `output` does, `errors` after it.
struct CommandResult {
    int code = exit_code::kSuccess;
    std::string warnings{};
    std::string output{};
    std::string errors{};
};

// Writes `Error: <message>` and gives the exit code.
inline int failed(const Streams& io, const CliError& error) {
    io.err(std::format("Error: {}\n", error.message));
    return error.code;
}

}  // namespace dwso

#endif  // DWSO_CLI_STREAMS_H_
