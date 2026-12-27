#ifndef DWSO_CLI_ERROR_H_
#define DWSO_CLI_ERROR_H_

#include <string>

#include "model/messages.h"

// The exit codes, which scripts rely on, and the failure of a command.

namespace dwso {

namespace exit_code {

inline constexpr int kSuccess = 0;
inline constexpr int kError = 1;
inline constexpr int kNotFound = 2;
inline constexpr int kUsage = 2;  // the same number as for not found
inline constexpr int kInvalidInput = 3;
inline constexpr int kAlreadyRunning = 4;  // also: a command that is refused while a daemon runs
inline constexpr int kUnreachable = 5;     // a daemon is needed or cannot be reached
inline constexpr int kTaskFailed = 6;
inline constexpr int kTaskPaused = 7;
inline constexpr int kTimeout = 8;

}  // namespace exit_code

// A command that failed: `message` is written after `Error: `.
struct CliError {
    int code = exit_code::kError;
    std::string message{};
};

// A command gets the same code whether a daemon answers it or it runs in its own process.
inline int exitCodeFor(ErrorCode code) {
    switch (code) {
        case ErrorCode::NotFound: return exit_code::kNotFound;
        case ErrorCode::InvalidInput: return exit_code::kInvalidInput;
        case ErrorCode::Unsupported:
        case ErrorCode::Internal: break;
    }
    return exit_code::kError;
}

// Of `wait` and `start --wait`.
inline int exitCodeFor(WaitOutcome outcome) {
    switch (outcome) {
        case WaitOutcome::Completed: return exit_code::kSuccess;
        case WaitOutcome::Failed: return exit_code::kTaskFailed;
        case WaitOutcome::Paused: return exit_code::kTaskPaused;
        case WaitOutcome::Removed: return exit_code::kNotFound;
        case WaitOutcome::Timeout: break;
    }
    return exit_code::kTimeout;
}

}  // namespace dwso

#endif  // DWSO_CLI_ERROR_H_
