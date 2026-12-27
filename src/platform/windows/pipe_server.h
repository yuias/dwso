#ifndef DWSO_PLATFORM_WINDOWS_PIPE_SERVER_H_
#define DWSO_PLATFORM_WINDOWS_PIPE_SERVER_H_

#include <windows.h>

#include <wil/resource.h>

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "base/thread_check.h"
#include "log/app_log.h"
#include "model/messages.h"
#include "platform/windows/pipe_client.h"

// The server of the control pipe: the claim of the name, which there is
// one of for each config directory, and the connections, each of which answers one request after the other.

namespace dwso {

struct ClaimError {
    enum class Kind {
        AlreadyRunning,  // the name has an instance of another process
        InvalidName,
        Other,
    };

    Kind kind = Kind::Other;
    std::optional<uint32_t> pid = std::nullopt;  // of the dwso that runs, when it answers
    std::string message{};                       // of InvalidName and Other
};

// The first instance of a pipe, which keeps others from serving the name.
class ClaimedPipe {
private:
    ClaimedPipe(wil::unique_hfile first, std::wstring name) : first_(std::move(first)), name_(std::move(name)) {}

    friend std::expected<ClaimedPipe, ClaimError> claimPipe(std::string_view name,
                                                            const std::function<DaemonProbe(std::string_view)>& probe);
    friend class PipeServer;

    wil::unique_hfile first_;
    std::wstring name_;
};

// From any thread. A name that is taken is asked who holds it with `probe`, so that this can block for about 2.5
// seconds.
std::expected<ClaimedPipe, ClaimError> claimPipe(
        std::string_view name, const std::function<DaemonProbe(std::string_view)>& probe = probeDaemon);

// Called on the engine thread. They are kept as long as a coroutine of the server is, which can be longer than the
// server itself, so what they refer to outlives the execution context or its last run.
struct PipeHandlers {
    // The answer to a `wait` is cancelled when its client leaves, and then has to end.
    std::function<asio::awaitable<Response>(Request)> answer;
    // The reply to the request was written, or could not be.
    std::function<void(const Request&)> answered;
    // Never with the text of a request.
    std::function<void(LogSeverity, std::string)> log;
};

struct PipeServerState;

// Used on the engine thread only, and destroyed before the execution context is. An exception that leaves a handler
// leaves the run of the context.
class PipeServer {
public:
    // Serves at once.
    PipeServer(asio::any_io_executor engine, ClaimedPipe pipe, PipeHandlers handlers);
    // Closes everything at once. An answer that has not come is not waited for.
    ~PipeServer();
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    // Takes no further client, closes the connections that wait for a request or answer a `wait`, lets the others
    // finish their reply until `limit`, and closes what is left. The name stays taken while the returned handle is
    // open, also after the server and the context are gone; a client gets no answer meanwhile.
    asio::awaitable<wil::unique_hfile> stop(std::chrono::milliseconds limit);

private:
    std::shared_ptr<PipeServerState> state_;
    ThreadCheck thread_;
};

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_PIPE_SERVER_H_
