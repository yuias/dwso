#ifndef DWSO_CLI_WRITER_H_
#define DWSO_CLI_WRITER_H_

#include <chrono>
#include <expected>
#include <format>
#include <functional>
#include <memory>

#include "base/error.h"
#include "cli/error.h"

// The writer lock of a config directory as the daemon and the commands take it. A daemon holds it from before it claims
// the control pipe until it serves it, a command that changes a file in its own process for as long as it runs.

namespace dwso {

// The lock is held while this is not empty. It is emptied on the thread that took the lock.
using WriterHold = std::shared_ptr<void>;

// Waits at most `wait` for the lock. An empty hold: another has it.
using TakeWriterLock = std::function<std::expected<WriterHold, Error>(std::chrono::milliseconds wait)>;

inline constexpr std::chrono::seconds kWriterWait(10);

// Another had the lock for all of kWriterWait.
inline CliError writerBusy() {
    return {.code = exit_code::kAlreadyRunning,
            .message = "another dwso is working on this config directory; try again when it has ended"};
}

inline CliError writerLockFailed(const Error& error) {
    return {.message = std::format("failed to lock the config directory: {}", error.message)};
}

}  // namespace dwso

#endif  // DWSO_CLI_WRITER_H_
