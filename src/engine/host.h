#ifndef DWSO_ENGINE_HOST_H_
#define DWSO_ENGINE_HOST_H_

#include <asio/awaitable.hpp>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "base/paths.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/engine.h"
#include "model/messages.h"
#include "model/task.h"

// Answers the requests of the control pipe against the engine. The pipe server
// and the commands that run in their own process use it alike, so that their replies and exit codes are equal.

namespace dwso {

struct HostOptions {
    ConfigDir config_dir;
    std::string pipe_name{};
    std::string version{};
    uint32_t pid = 0;
    // Of the LoadReport. While one is set, the requests that change the queue are refused.
    std::optional<std::string> config_error = std::nullopt;
    std::optional<std::string> queue_error = std::nullopt;
    bool may_start = true;  // false: an `add` starts nothing
    // The folder of an `add` that names none, asked on the engine thread. Without it, or when it gives an empty text,
    // that is the default folder of the configuration.
    std::function<std::string()> default_folder{};
};

// Whether the request can change the queue.
bool isMutating(const Request& request);

// How the download of a `wait` ended.
struct FinalState {
    WaitOutcome outcome = WaitOutcome::Completed;
    std::optional<DownloadTask> task = std::nullopt;
};

// Nothing while the download goes on. Used on the engine thread.
std::optional<FinalState> finalState(const Downloads& downloads, Uuid id);

// Used on the engine thread. It outlives Engine::shutdown().
class Host {
public:
    Host(Engine& engine, HostOptions options) : engine_(engine), options_(std::move(options)) {}
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    // The reply to a `shutdown` is all that happens here; whoever serves the request ends the process. A `wait` ends
    // by itself when its coroutine is cancelled.
    asio::awaitable<Response> answer(Request request);

private:
    asio::awaitable<Response> handle(request::Ping ping);
    asio::awaitable<Response> handle(request::Status status);
    asio::awaitable<Response> handle(request::Shutdown shutdown);
    asio::awaitable<Response> handle(request::Add add);
    asio::awaitable<Response> handle(request::List list);
    asio::awaitable<Response> handle(request::Get get);
    asio::awaitable<Response> handle(request::Start start);
    asio::awaitable<Response> handle(request::Pause pause);
    asio::awaitable<Response> handle(request::Remove remove);
    asio::awaitable<Response> handle(request::StartAll start_all);
    asio::awaitable<Response> handle(request::PauseAll pause_all);
    asio::awaitable<Response> handle(request::Modify modify);
    asio::awaitable<Response> handle(request::Wait wait);
    asio::awaitable<Response> handle(request::ReloadScripts reload);
    asio::awaitable<Response> handle(request::SetScriptEnabled set_enabled);
    asio::awaitable<Response> handle(request::Move move);
    asio::awaitable<Response> handle(request::Priority priority);
    asio::awaitable<Response> handle(request::ConfigGet config_get);
    asio::awaitable<Response> handle(request::ConfigSet config_set);

    Engine& engine_;
    const HostOptions options_;
    const std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
};

}  // namespace dwso

#endif  // DWSO_ENGINE_HOST_H_
