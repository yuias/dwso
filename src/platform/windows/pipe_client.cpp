#include "platform/windows/pipe_client.h"

#include <windows.h>

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <optional>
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
#include "platform/windows/pipe_owner.h"

namespace dwso {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::seconds kBusyLimit(2);
constexpr std::chrono::milliseconds kBusyPause(50);
constexpr std::chrono::seconds kPingLimit(2);
constexpr size_t kMaxReplyBytes = 16 * 1024 * 1024;  // with the line feed

std::unexpected<PipeError> failure(std::string message, PipeErrorKind kind = PipeErrorKind::Other) {
    return std::unexpected(PipeError{kind, std::move(message)});
}

std::string systemText(DWORD code) {
    return errorText(std::error_code(static_cast<int>(code), std::system_category()));
}

std::unexpected<PipeError> transferFailure(DWORD code) {
    return failure(code == WAIT_TIMEOUT ? std::string("control pipe request timed out") : systemText(code));
}

// The overlapped calls on one connection, which share the time that the caller gives them.
class Transfer {
public:
    Transfer(HANDLE pipe, HANDLE event, std::optional<std::chrono::milliseconds> timeout)
        : pipe_(pipe), event_(event), timeout_(timeout) {}

    // Runs `start`, a ReadFile or WriteFile with the OVERLAPPED that it gets, and waits for it. Returns ERROR_SUCCESS
    // with the number of bytes in `count`, or the error; WAIT_TIMEOUT when the time ran out. The operation has ended
    // when this returns, so its buffer may go away.
    template <class Start>
    DWORD run(Start start, DWORD& count) const {
        OVERLAPPED overlapped{};
        overlapped.hEvent = event_;
        count = 0;
        if (!start(&overlapped)) {
            const DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING) return error;
        }
        if (GetOverlappedResultEx(pipe_, &overlapped, &count, remaining(), FALSE)) return ERROR_SUCCESS;
        const DWORD error = GetLastError();
        if (!HasOverlappedIoCompleted(&overlapped)) {
            CancelIoEx(pipe_, &overlapped);
            // Until the operation has ended, the system may write to the buffer and to `overlapped`.
            DWORD ignored = 0;
            GetOverlappedResult(pipe_, &overlapped, &ignored, TRUE);
        }
        return error == ERROR_IO_INCOMPLETE ? WAIT_TIMEOUT : error;  // the first when no time was left
    }

private:
    DWORD remaining() const {
        if (!timeout_) return INFINITE;
        // Subtracted this way round, a huge timeout does not overflow.
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start_);
        return static_cast<DWORD>(std::clamp<int64_t>((*timeout_ - elapsed).count(), 0, INFINITE - 1));
    }

    HANDLE pipe_;
    HANDLE event_;
    std::optional<std::chrono::milliseconds> timeout_;
    Clock::time_point start_ = Clock::now();
};

std::expected<wil::unique_hfile, PipeError> openPipe(std::string_view pipe_name, const std::function<bool()>& on_busy) {
    const auto valid = validatePipeName(pipe_name);
    if (!valid) return failure(std::format("invalid pipe name: {}", valid.error().message));

    const std::u16string wide = toUtf16(pipe_name);
    const std::wstring name(wide.begin(), wide.end());
    const auto deadline = Clock::now() + kBusyLimit;
    while (true) {
        // Without SECURITY_SQOS_PRESENT, a server may act as the user who connects.
        wil::unique_hfile pipe(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                                           nullptr));
        if (pipe) return pipe;
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            return failure(std::format("failed to open control pipe: {}", systemText(error)), PipeErrorKind::NotFound);
        }
        if (error == ERROR_ACCESS_DENIED) {
            return failure(
                    "access denied opening the control pipe (it is held by another user, or the host is running elevated while this command is not)");
        }
        if (error != ERROR_PIPE_BUSY) {
            return failure(std::format("failed to open control pipe: {}", systemText(error)));
        }
        if (on_busy) {
            if (!on_busy()) return failure("control pipe busy");
            continue;
        }
        if (Clock::now() >= deadline) return failure("control pipe busy");
        std::this_thread::sleep_for(kBusyPause);
    }
}

}  // namespace

std::expected<std::string, PipeError> exchangeLine(std::string_view pipe_name, std::string_view line,
                                                   std::optional<std::chrono::milliseconds> timeout,
                                                   const std::function<bool()>& on_busy) {
    const auto pipe = openPipe(pipe_name, on_busy);
    if (!pipe) return std::unexpected(pipe.error());
    // Before the first byte, which may already hold what only the own dwso may see.
    const auto owner = checkPipeOwner(pipe->get());
    if (!owner) return failure(owner.error().message);

    wil::unique_event_nothrow event;
    if (!event.try_create(wil::EventOptions::ManualReset, nullptr)) return failure(systemText(GetLastError()));
    const Transfer transfer(pipe->get(), event.get(), timeout);

    const std::string request = std::string(line) + '\n';
    for (std::string_view rest = request; !rest.empty();) {
        DWORD written = 0;
        const DWORD error = transfer.run(
                [&](OVERLAPPED* overlapped) {
                    const auto size = static_cast<DWORD>(std::min<size_t>(rest.size(), MAXDWORD));
                    return WriteFile(pipe->get(), rest.data(), size, nullptr, overlapped);
                },
                written);
        if (error != ERROR_SUCCESS) return transferFailure(error);
        rest.remove_prefix(written);
    }

    std::string reply;
    std::array<char, 16384> buffer{};
    while (true) {
        DWORD count = 0;
        const DWORD error = transfer.run(
                [&](OVERLAPPED* overlapped) {
                    const auto size = static_cast<DWORD>(std::min(buffer.size(), kMaxReplyBytes - reply.size()));
                    return ReadFile(pipe->get(), buffer.data(), size, nullptr, overlapped);
                },
                count);
        if (error == ERROR_BROKEN_PIPE) {
            return failure(reply.empty() ? "control pipe closed before responding"
                                         : "control pipe closed mid-response");
        }
        if (error != ERROR_SUCCESS) return transferFailure(error);
        const std::string_view chunk(buffer.data(), count);
        const size_t end = chunk.find('\n');
        reply += chunk.substr(0, end);
        if (end != std::string_view::npos) return reply;
        if (reply.size() == kMaxReplyBytes) return failure("host response exceeds 16 MiB");
    }
}

std::expected<Response, PipeError> sendRequest(std::string_view pipe_name, const Request& request,
                                               std::optional<std::chrono::milliseconds> timeout) {
    const auto reply = exchangeLine(pipe_name, encodeRequest(request), timeout);
    if (!reply) return std::unexpected(reply.error());
    auto response = decodeResponse(*reply);
    if (!response) return failure(response.error().message);
    return std::move(*response);
}

DaemonProbe probeDaemon(std::string_view pipe_name) {
    using Kind = DaemonProbe::Kind;
    const auto reply = sendRequest(pipe_name, request::Ping{}, kPingLimit);
    if (!reply) {
        if (reply.error().kind == PipeErrorKind::NotFound) return {.kind = Kind::NotRunning};
        return {.kind = Kind::Unreachable, .detail = reply.error().message};
    }
    const auto* pong = std::get_if<response::Pong>(&*reply);
    if (!pong) {
        return {.kind = Kind::Unreachable, .detail = std::format("unexpected reply to ping: {}", responseType(*reply))};
    }
    if (pong->protocol != kProtocolVersion) {
        return {.kind = Kind::Unreachable,
                .detail = std::format("protocol mismatch: host speaks {}, client speaks {}", pong->protocol,
                                      kProtocolVersion)};
    }
    return {.kind = Kind::Running, .pid = pong->pid};
}

}  // namespace dwso
