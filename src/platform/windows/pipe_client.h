#ifndef DWSO_PLATFORM_WINDOWS_PIPE_CLIENT_H_
#define DWSO_PLATFORM_WINDOWS_PIPE_CLIENT_H_

#include <chrono>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "model/messages.h"

// The client of the control pipe. Each call opens a connection of its own, checks who serves it before anything is
// sent, sends one line and reads one line. Nothing is started or searched for.

namespace dwso {

enum class PipeErrorKind {
    NotFound,  // no dwso serves this name
    Other,
};

struct PipeError {
    PipeErrorKind kind = PipeErrorKind::Other;
    std::string message;
};

// Sends `line` and returns the line of the reply, both without their line feed. `timeout` covers the two together,
// not the opening of the pipe, which waits for up to 2 seconds while every instance is taken. Without a timeout the
// call waits for as long as the server takes.
std::expected<std::string, PipeError> exchangeLine(std::string_view pipe_name, std::string_view line,
                                                   std::optional<std::chrono::milliseconds> timeout);

std::expected<Response, PipeError> sendRequest(std::string_view pipe_name, const Request& request,
                                               std::optional<std::chrono::milliseconds> timeout);

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_PIPE_CLIENT_H_
