#include "platform/windows/pipe_server.h"

#include <windows.h>

#include <wil/resource.h>

#include <array>
#include <asio/any_io_executor.hpp>
#include <asio/as_tuple.hpp>
#include <asio/async_result.hpp>
#include <asio/awaitable.hpp>
#include <asio/bind_cancellation_slot.hpp>
#include <asio/buffer.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/co_spawn.hpp>
#include <asio/error.hpp>
#include <asio/read_until.hpp>
#include <asio/steady_timer.hpp>
#include <asio/use_awaitable.hpp>
#include <asio/windows/overlapped_ptr.hpp>
#include <asio/windows/stream_handle.hpp>
#include <asio/write.hpp>
#include <chrono>
#include <cstddef>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>

#include "base/error.h"
#include "base/utf.h"
#include "model/message_json.h"
#include "model/messages.h"
#include "model/pipe_name.h"
#include "platform/windows/pipe_client.h"

namespace dwso {
namespace {

constexpr size_t kMaxRequestLine = 65536 + 1;  // with the line feed
constexpr DWORD kBufferBytes = 64 * 1024;
constexpr std::chrono::milliseconds kClaimPause(200);
// After a failure of the listening instance, so that one that lasts does not keep the thread busy.
constexpr std::chrono::seconds kRetryPause(1);

std::error_code systemError(DWORD code) { return {static_cast<int>(code), std::system_category()}; }

// Invalid on failure, with the cause in GetLastError().
wil::unique_hfile createInstance(const std::wstring& name, DWORD open_mode) {
    return wil::unique_hfile(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | open_mode,
                                              PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                              PIPE_UNLIMITED_INSTANCES, kBufferBytes, kBufferBytes, 0, nullptr));
}

void rethrow(const std::exception_ptr& error) {
    if (error) std::rethrow_exception(error);
}

// ConnectNamedPipe, for which Asio has no operation. The handle has to be in the stream_handle, which is what ties it
// to the completion port.
asio::awaitable<std::error_code> connectClient(asio::windows::stream_handle& pipe) {
    const auto token = asio::as_tuple(asio::use_awaitable);
    auto [error] = co_await asio::async_initiate<decltype(token), void(std::error_code)>(
            [&pipe](auto handler) {
                asio::windows::overlapped_ptr overlapped(
                        pipe.get_executor(),
                        [done = std::move(handler)](const std::error_code& result, size_t /*bytes*/) mutable {
                            std::move(done)(result);
                        });
                const BOOL connected = ConnectNamedPipe(pipe.native_handle(), overlapped.get());
                const DWORD code = connected ? ERROR_SUCCESS : GetLastError();
                if (connected || code == ERROR_IO_PENDING) {
                    overlapped.release();  // the completion port reports the end
                } else if (code == ERROR_PIPE_CONNECTED || code == ERROR_NO_DATA) {
                    // A client has connected, or has connected and left again, before this call.
                    overlapped.complete({}, 0);
                } else {
                    overlapped.complete(systemError(code), 0);
                }
            },
            token);
    co_return error;
}

// One client. Shared by the coroutines that serve it, and by the set of the server while it is served.
struct Connection {
    explicit Connection(asio::windows::stream_handle handle)
        : pipe(std::move(handle)), wake(pipe.get_executor(), asio::steady_timer::time_point::max()) {}

    void close() {
        std::error_code ignored;
        pipe.close(ignored);
        wake.cancel();
    }

    asio::windows::stream_handle pipe;
    std::string received{};  // read, and not yet taken as a line
    bool replying = false;   // a request that is not to be given up is being answered

    // Of the `wait` that is being answered.
    asio::cancellation_signal cancel{};
    std::optional<Response> answer{};
    asio::steady_timer wake;  // never expires; cancelled when `answer` is there or the pipe is closed
    bool watching = false;    // a read for the end of the input is pending
    bool abandoned = false;   // nobody waits for the answer any more
};

}  // namespace

// Shared by the server and its coroutines. It does not know the server, which may be gone before them.
struct PipeServerState {
    PipeServerState(const asio::any_io_executor& engine, std::wstring pipe_name, PipeHandlers functions)
        : executor(engine),
          name(std::move(pipe_name)),
          handlers(std::move(functions)),
          listening(engine),
          retry(engine),
          ended(engine) {}

    void log(LogSeverity severity, std::string message) const {
        if (handlers.log) handlers.log(severity, std::move(message));
    }

    // Takes no further client. The connections are left to the caller.
    void stopListening() {
        stopping = true;
        std::error_code ignored;
        // Closing alone cancels what is pending only for the last handle of an instance.
        listening.cancel(ignored);
        listening.close(ignored);
        retry.cancel();
    }

    const asio::any_io_executor executor;
    const std::wstring name;
    const PipeHandlers handlers;
    asio::windows::stream_handle listening;  // the newest instance
    asio::steady_timer retry;                // the pause after a failure
    asio::steady_timer ended;                // cancelled when a connection has ended
    std::set<std::shared_ptr<Connection>> connections{};
    bool stopping = false;
};

namespace {

// The answer to a `wait`; nothing when the client has left meanwhile or the server stops.
asio::awaitable<std::optional<Response>> answerWait(std::shared_ptr<PipeServerState> state,
                                                    std::shared_ptr<Connection> connection, Request request) {
    asio::co_spawn(
            state->executor, state->handlers.answer(std::move(request)),
            asio::bind_cancellation_slot(connection->cancel.slot(),
                                         [state, connection](const std::exception_ptr& error, Response response) {
                                             if (connection->abandoned) return;  // it ends with the cancellation
                                             rethrow(error);
                                             connection->answer = std::move(response);
                                             connection->wake.cancel();
                                             std::error_code ignored;
                                             if (connection->watching) connection->pipe.cancel(ignored);
                                         }));

    bool left = false;
    // With bytes of a further request there already, the end of the input cannot be seen before they are read.
    if (connection->received.empty()) {
        std::array<char, 4096> bytes{};
        connection->watching = true;
        const auto [error, count] =
                co_await connection->pipe.async_read_some(asio::buffer(bytes), asio::as_tuple(asio::use_awaitable));
        connection->watching = false;
        connection->received.append(bytes.data(), count);
        // With the answer there, the error is that of the read which the answer has cancelled.
        left = error && !connection->answer;
    }
    while (!left && !connection->answer && !state->stopping) {
        co_await connection->wake.async_wait(asio::as_tuple(asio::use_awaitable));
    }
    if (!connection->answer) {
        connection->abandoned = true;
        connection->cancel.emit(asio::cancellation_type::terminal);
        co_return std::nullopt;
    }
    co_return std::exchange(connection->answer, std::nullopt);
}

asio::awaitable<void> serveConnection(std::shared_ptr<PipeServerState> state, std::shared_ptr<Connection> connection) {
    state->log(LogSeverity::Debug, "control pipe client connected");
    while (!state->stopping) {
        const auto [error, length] = co_await asio::async_read_until(
                connection->pipe, asio::dynamic_buffer(connection->received, kMaxRequestLine), '\n',
                asio::as_tuple(asio::use_awaitable));
        if (state->stopping) break;
        if (error == asio::error::not_found) {
            state->log(LogSeverity::Warn, "control pipe request exceeds 65536 bytes; closing connection");
            break;
        }
        if (error) {
            if (error != asio::error::eof && error != asio::error::broken_pipe) {
                state->log(LogSeverity::Warn, "control pipe read error: " + errorText(error));
            }
            break;
        }
        const std::string line = connection->received.substr(0, length - 1);
        connection->received.erase(0, length);
        if (trimWhiteSpace(line).empty()) continue;

        const std::expected<Request, Error> request = decodeRequest(line);
        std::optional<Response> response;
        if (request && std::holds_alternative<request::Wait>(*request)) {
            response = co_await answerWait(state, connection, *request);
            if (!response) break;
            connection->replying = true;
        } else {
            connection->replying = true;
            if (request) {
                response = co_await state->handlers.answer(*request);
            } else {
                response = response::Error{.code = ErrorCode::InvalidInput,
                                           .message = "invalid request: " + request.error().message};
            }
        }

        const std::string reply = encodeResponse(*response) + '\n';
        const auto [write_error, written] =
                co_await asio::async_write(connection->pipe, asio::buffer(reply), asio::as_tuple(asio::use_awaitable));
        if (write_error) {
            state->log(LogSeverity::Warn, "failed to write control response: " + errorText(write_error));
        }
        // The request has been carried out, whether or not the client has heard of it.
        if (request && state->handlers.answered) state->handlers.answered(*request);
        connection->replying = false;
        if (write_error) break;
    }
    // Closed and not disconnected, which would discard a reply that the client has not read.
    connection->close();
    state->connections.erase(connection);
    state->ended.cancel();
    state->log(LogSeverity::Debug, "control pipe client disconnected");
}

asio::awaitable<void> acceptClients(std::shared_ptr<PipeServerState> state) {
    while (!state->stopping) {
        const std::error_code error = co_await connectClient(state->listening);
        if (state->stopping) co_return;
        if (error) state->log(LogSeverity::Error, "control pipe accept failed: " + errorText(error));

        // The next instance comes before this one is served or closed, so that the name always has one.
        wil::unique_hfile next = createInstance(state->name, 0);
        while (!next) {
            state->log(LogSeverity::Error,
                       "failed to create the next control pipe instance: " + errorText(systemError(GetLastError())));
            state->retry.expires_after(kRetryPause);
            co_await state->retry.async_wait(asio::as_tuple(asio::use_awaitable));
            if (state->stopping) co_return;
            next = createInstance(state->name, 0);
        }
        asio::windows::stream_handle connected =
                std::exchange(state->listening, asio::windows::stream_handle(state->executor, next.release()));

        if (error) {
            state->retry.expires_after(kRetryPause);
            co_await state->retry.async_wait(asio::as_tuple(asio::use_awaitable));
            continue;
        }
        auto connection = std::make_shared<Connection>(std::move(connected));
        state->connections.insert(connection);
        asio::co_spawn(state->executor, serveConnection(state, std::move(connection)), rethrow);
    }
}

}  // namespace

std::expected<ClaimedPipe, ClaimError> claimPipe(std::string_view name,
                                                 const std::function<DaemonProbe(std::string_view)>& probe) {
    using Kind = ClaimError::Kind;
    if (const auto valid = validatePipeName(name); !valid) {
        return std::unexpected(ClaimError{.kind = Kind::InvalidName, .message = valid.error().message});
    }
    const std::u16string wide = toUtf16(name);
    const std::wstring pipe_name(wide.begin(), wide.end());

    for (bool retried = false;; retried = true) {
        wil::unique_hfile first = createInstance(pipe_name, FILE_FLAG_FIRST_PIPE_INSTANCE);
        if (first) return ClaimedPipe(std::move(first), pipe_name);
        const DWORD code = GetLastError();
        // What the flag for the first instance gives when there is one.
        if (code != ERROR_ACCESS_DENIED) {
            return std::unexpected(ClaimError{.kind = Kind::Other, .message = errorText(systemError(code))});
        }
        if (retried) return std::unexpected(ClaimError{.kind = Kind::AlreadyRunning});
        const DaemonProbe holder = probe(name);
        if (holder.kind == DaemonProbe::Kind::Running) {
            return std::unexpected(ClaimError{.kind = Kind::AlreadyRunning, .pid = holder.pid});
        }
        // A holder that does not answer may be a process that is just ending.
        std::this_thread::sleep_for(kClaimPause);
    }
}

PipeServer::PipeServer(asio::any_io_executor engine, ClaimedPipe pipe, PipeHandlers handlers)
    : state_(std::make_shared<PipeServerState>(engine, std::move(pipe.name_), std::move(handlers))) {
    state_->listening.assign(pipe.first_.release());
    asio::co_spawn(engine, acceptClients(state_), rethrow);
}

PipeServer::~PipeServer() {
    thread_.check();
    state_->stopListening();
    for (const std::shared_ptr<Connection>& connection : state_->connections) connection->close();
}

asio::awaitable<wil::unique_hfile> PipeServer::stop(std::chrono::milliseconds limit) {
    thread_.check();
    const std::shared_ptr<PipeServerState> state = state_;
    wil::unique_hfile name;
    if (!DuplicateHandle(GetCurrentProcess(), state->listening.native_handle(), GetCurrentProcess(), name.put(), 0,
                         FALSE, DUPLICATE_SAME_ACCESS)) {
        state->log(LogSeverity::Error,
                   "cannot keep the name of the control pipe: " + errorText(systemError(GetLastError())));
    }
    state->stopListening();
    for (const std::shared_ptr<Connection>& connection : state->connections) {
        if (!connection->replying) connection->close();
    }

    state->ended.expires_after(limit);
    while (!state->connections.empty() && std::chrono::steady_clock::now() < state->ended.expiry()) {
        co_await state->ended.async_wait(asio::as_tuple(asio::use_awaitable));
    }
    for (const std::shared_ptr<Connection>& connection : state->connections) connection->close();
    co_return name;
}

}  // namespace dwso
