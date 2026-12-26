#include "support/pipe_server.h"

#include <windows.h>

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "base/utf.h"
#include "base/uuid.h"

namespace dwso::testing {

std::string testPipeName() { return R"(\\.\pipe\dwso-test-)" + Uuid::random().text(); }

PipeServer::PipeServer(std::string_view name, std::function<void(Connection&)> serve) : serve_(std::move(serve)) {
    const std::u16string wide = toUtf16(name);
    name_.assign(wide.begin(), wide.end());
    pipe_ = createInstance();
    thread_ = std::thread([this] { run(); });
}

PipeServer::~PipeServer() {
    stop_.SetEvent();
    thread_.join();
}

std::vector<std::string> PipeServer::lines() const {
    const std::lock_guard lock(mutex_);
    return lines_;
}

wil::unique_hfile PipeServer::createInstance() const {
    wil::unique_hfile pipe(CreateNamedPipeW(name_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                            PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                            PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, nullptr));
    if (!pipe) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "CreateNamedPipeW");
    }
    return pipe;
}

bool PipeServer::finish(HANDLE pipe, OVERLAPPED& overlapped, BOOL started, DWORD& count) {
    if (!started && GetLastError() != ERROR_IO_PENDING) return false;
    const std::array<HANDLE, 2> events{stop_.get(), overlapped.hEvent};
    if (WaitForMultipleObjects(static_cast<DWORD>(events.size()), events.data(), FALSE, INFINITE) == WAIT_OBJECT_0) {
        CancelIoEx(pipe, &overlapped);
        GetOverlappedResult(pipe, &overlapped, &count, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &overlapped, &count, TRUE) != FALSE;
}

void PipeServer::run() {
    while (!stop_.is_signaled()) {
        OVERLAPPED overlapped{};
        overlapped.hEvent = done_.get();
        DWORD count = 0;
        const BOOL connected = ConnectNamedPipe(pipe_.get(), &overlapped);
        const DWORD error = connected ? ERROR_SUCCESS : GetLastError();
        // A client may have connected, or connected and left again, before this call.
        const bool already = error == ERROR_PIPE_CONNECTED || error == ERROR_NO_DATA;
        if (!already) {
            SetLastError(error);
            if (!finish(pipe_.get(), overlapped, connected, count)) return;
        }
        Connection connection(*this, pipe_.get());
        serve_(connection);
        // The next instance comes first, so that the name never ceases to exist. Closing, unlike disconnecting,
        // leaves the client what it has not read.
        wil::unique_hfile next = createInstance();
        pipe_ = std::move(next);
    }
}

std::optional<std::string> PipeServer::Connection::readLine() {
    while (true) {
        const size_t end = read_.find('\n');
        if (end != std::string::npos) {
            std::string line = read_.substr(0, end);
            read_.erase(0, end + 1);
            const std::lock_guard lock(server_.mutex_);
            server_.lines_.push_back(line);
            return line;
        }
        std::array<char, 16384> buffer{};
        OVERLAPPED overlapped{};
        overlapped.hEvent = server_.done_.get();
        DWORD count = 0;
        const BOOL started = ReadFile(pipe_, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, &overlapped);
        if (!server_.finish(pipe_, overlapped, started, count)) return std::nullopt;
        read_.append(buffer.data(), count);
    }
}

bool PipeServer::Connection::write(std::string_view data) {
    while (!data.empty()) {
        OVERLAPPED overlapped{};
        overlapped.hEvent = server_.done_.get();
        DWORD count = 0;
        const auto size = static_cast<DWORD>(std::min<size_t>(data.size(), MAXDWORD));
        const BOOL started = WriteFile(pipe_, data.data(), size, nullptr, &overlapped);
        if (!server_.finish(pipe_, overlapped, started, count)) return false;
        data.remove_prefix(count);
    }
    return true;
}

void PipeServer::Connection::waitForClose() {
    while (readLine()) {
    }
}

}  // namespace dwso::testing
