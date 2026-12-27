#ifndef DWSO_CLI_STREAMS_H_
#define DWSO_CLI_STREAMS_H_

#include <format>
#include <functional>
#include <string_view>

#include "cli/error.h"

namespace dwso {

// Where a command writes, as it goes: standard output and standard error in the program.
struct Streams {
    std::function<void(std::string_view)> out;
    std::function<void(std::string_view)> err;
};

// Writes `Error: <message>` and gives the exit code.
inline int failed(const Streams& io, const CliError& error) {
    io.err(std::format("Error: {}\n", error.message));
    return error.code;
}

}  // namespace dwso

#endif  // DWSO_CLI_STREAMS_H_
