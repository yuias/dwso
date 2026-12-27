#include "engine/script_hooks.h"

#include <algorithm>
#include <asio/any_io_executor.hpp>
#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/use_awaitable.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "base/error.h"
#include "script/files.h"

namespace dwso {

ScriptOptions scriptOptions(const ConfigDir& config_dir, const Scripts& scripts) {
    // A limit of years, as a file edited by hand can have, stays within what the unit and the clocks hold.
    constexpr uint64_t kLongest = 365ULL * 24 * 60 * 60;
    const auto seconds = static_cast<std::chrono::seconds::rep>(std::min(scripts.timeout_secs, kLongest));
    return {.directory = scriptsDirectory(config_dir, scripts), .time_limit = std::chrono::seconds(seconds)};
}

ScriptHooks::ScriptHooks(asio::any_io_executor engine, ScriptOptions options)
    // The thread needs twice the stack that the machine gives to the JavaScript of a script.
    : engine_(std::move(engine)), log_(options.log), worker_(2 * options.limits.stack_bytes) {
    options.interrupted = [this] { return interrupted_.load(); };
    worker_.post([this, settings = std::move(options)]() mutable {
        if (interrupted_) return;
        auto scripts = ScriptEngine::create(std::move(settings));
        if (!scripts) {
            failure_ = std::move(scripts.error().message);
            report(LogLevel::Error, std::format("Cannot run scripts: {}", failure_));
            return;
        }
        scripts_ = std::move(*scripts);
        // What fails is in the log.
        static_cast<void>(scripts_->load());
    });
}

ScriptHooks::~ScriptHooks() {
    interrupt();
    // The machine is used and freed on one thread.
    worker_.post([this] { scripts_.reset(); });
}

Hooks::Answer<BeforeRequestEvent> ScriptHooks::beforeRequest(BeforeRequestEvent event, ScriptSwitches switches) {
    return ask(std::move(event), std::move(switches));
}

Hooks::Answer<HeadersReceivedEvent> ScriptHooks::headersReceived(HeadersReceivedEvent event, ScriptSwitches switches) {
    return ask(std::move(event), std::move(switches));
}

Hooks::Answer<AuthRequiredEvent> ScriptHooks::authRequired(AuthRequiredEvent event, ScriptSwitches switches) {
    return ask(std::move(event), std::move(switches));
}

asio::awaitable<HookAnswer<CompletedEvent>> ScriptHooks::completed(CompletedEvent event, ScriptSwitches switches) {
    thread_.check();
    // A job of the worker thread cannot be cancelled.
    return worker_.run([this, asked = std::move(event), enabled = std::move(switches)]() mutable {
        return handle(std::move(asked), enabled);
    });
}

void ScriptHooks::error(ErrorEvent event, ScriptSwitches switches) {
    thread_.check();
    worker_.post([this, asked = std::move(event), enabled = std::move(switches)]() mutable {
        handle(std::move(asked), enabled);
    });
}

void ScriptHooks::progress(ProgressEvent event, ScriptSwitches switches, std::shared_ptr<std::atomic<bool>> queued) {
    thread_.check();
    if (queued->exchange(true)) return;
    worker_.post(
            [this, asked = std::move(event), enabled = std::move(switches), waiting = std::move(queued)]() mutable {
                waiting->store(false);
                handle(std::move(asked), enabled);
            });
}

asio::awaitable<std::expected<void, Error>> ScriptHooks::reload() {
    thread_.check();
    return worker_.run([this]() -> std::expected<void, Error> {
        if (interrupted_) return std::unexpected(Error{"the scripts were interrupted"});
        if (!scripts_) return std::unexpected(Error{failure_});
        auto loaded = scripts_->load();
        if (loaded) report(LogLevel::Info, "Scripts reloaded successfully");
        return loaded;
    });
}

asio::awaitable<void> ScriptHooks::drain(std::chrono::milliseconds limit) {
    thread_.check();
    const auto timer = std::make_shared<asio::steady_timer>(engine_, limit);
    // Behind everything that is queued.
    worker_.post([this, timer]() mutable { asio::post(engine_, [done = std::move(timer)] { done->cancel(); }); });
    co_await timer->async_wait(asio::as_tuple(asio::use_awaitable));
}

void ScriptHooks::interrupt() {
    thread_.check();
    interrupted_ = true;
}

template <class E>
Hooks::Answer<E> ScriptHooks::ask(E event, ScriptSwitches switches) {
    thread_.check();
    // What the coroutine and the job share. The timer never expires; the answer and a cancellation end the wait.
    struct Pending {
        asio::steady_timer wake;
        std::optional<HookAnswer<E>> answer = std::nullopt;
    };
    const auto pending = std::make_shared<Pending>(asio::steady_timer(engine_, asio::steady_timer::time_point::max()));
    worker_.post([this, pending, asked = std::move(event), enabled = std::move(switches)]() mutable {
        HookAnswer<E> answer = handle(std::move(asked), enabled);
        // The job gives up its reference, so that the timer is destroyed on the engine thread.
        asio::post(engine_, [waiting = std::move(pending), result = std::move(answer)]() mutable {
            waiting->answer = std::move(result);
            waiting->wake.cancel();
        });
    });
    co_await pending->wake.async_wait(asio::as_tuple(asio::use_awaitable));
    // Nothing of this object is used here: it can be gone by now.
    co_return std::move(pending->answer);
}

template <class E>
HookAnswer<E> ScriptHooks::handle(E event, const ScriptSwitches& switches) {
    if (!scripts_ || interrupted_) return {.event = std::move(event)};
    E changed = event;
    const HandlerReport done = scripts_->run(changed, switches);
    if (interrupted_) return {.event = std::move(event)};
    return {.event = std::move(changed), .handlers = done.ran};
}

void ScriptHooks::report(LogLevel level, std::string message) const {
    if (log_) log_(level, std::move(message));
}

}  // namespace dwso
