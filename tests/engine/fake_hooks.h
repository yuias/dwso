#ifndef DWSO_TESTS_ENGINE_FAKE_HOOKS_H_
#define DWSO_TESTS_ENGINE_FAKE_HOOKS_H_

#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/error.h"
#include "engine/hooks.h"
#include "model/settings.h"
#include "script/events.h"

// Scripts that do nothing but keep what is asked of them. A call that waits is answered when the test says so.

namespace dwso::testing {

class FakeHooks : public Hooks {
public:
    template <class E>
    struct Call {
        E event;
        ScriptSwitches switches;
        asio::steady_timer wake;  // never expires; cancelled when there is an answer
        std::optional<HookAnswer<E>> answer = std::nullopt;
        bool over = false;  // nobody waits any more

        // As scripts of which `handlers` ran and left this event.
        void reply(E changed, size_t handlers = 1) {
            answer = {.event = std::move(changed), .handlers = handlers};
            wake.cancel();
        }
    };
    template <class E>
    using Calls = std::vector<std::shared_ptr<Call<E>>>;

    // What was queued, with nobody waiting.
    template <class E>
    struct Queued {
        E event;
        ScriptSwitches switches;
    };

    Answer<BeforeRequestEvent> beforeRequest(BeforeRequestEvent event, ScriptSwitches switches) override {
        return ask(before_requests, std::move(event), std::move(switches));
    }

    Answer<HeadersReceivedEvent> headersReceived(HeadersReceivedEvent event, ScriptSwitches switches) override {
        return ask(responses, std::move(event), std::move(switches));
    }

    Answer<AuthRequiredEvent> authRequired(AuthRequiredEvent event, ScriptSwitches switches) override {
        return ask(logins, std::move(event), std::move(switches));
    }

    asio::awaitable<HookAnswer<CompletedEvent>> completed(CompletedEvent event, ScriptSwitches switches) override {
        const auto call = co_await record(completions, std::move(event), std::move(switches));
        // A cancellation does not end this wait.
        while (!call->answer) co_await call->wake.async_wait(asio::as_tuple(asio::use_awaitable));
        call->over = true;
        co_return *call->answer;
    }

    void error(ErrorEvent event, ScriptSwitches switches) override {
        errors.push_back({std::move(event), std::move(switches)});
        if (on_error) on_error();
    }

    void progress(ProgressEvent event, ScriptSwitches switches,
                  std::shared_ptr<std::atomic<bool>> /*queued*/) override {
        progresses.push_back({std::move(event), std::move(switches)});
    }

    asio::awaitable<std::expected<void, Error>> reload() override { co_return std::expected<void, Error>{}; }
    asio::awaitable<void> drain(std::chrono::milliseconds /*limit*/) override { co_return; }
    void interrupt() override { ++interrupts; }

    Calls<BeforeRequestEvent> before_requests;
    Calls<HeadersReceivedEvent> responses;
    Calls<AuthRequiredEvent> logins;
    Calls<CompletedEvent> completions;
    std::vector<Queued<ErrorEvent>> errors;
    std::vector<Queued<ProgressEvent>> progresses;
    std::function<void()> on_error;
    int interrupts = 0;

private:
    template <class E>
    static asio::awaitable<std::shared_ptr<Call<E>>> record(Calls<E>& calls, E event, ScriptSwitches switches) {
        const auto call = std::make_shared<Call<E>>(Call<E>{
                .event = std::move(event),
                .switches = std::move(switches),
                .wake = asio::steady_timer(co_await asio::this_coro::executor, asio::steady_timer::time_point::max())});
        calls.push_back(call);
        co_return call;
    }

    template <class E>
    static Answer<E> ask(Calls<E>& calls, E event, ScriptSwitches switches) {
        const auto call = co_await record(calls, std::move(event), std::move(switches));
        co_await call->wake.async_wait(asio::as_tuple(asio::use_awaitable));
        call->over = true;
        co_return call->answer;  // nothing when the wait was cancelled
    }
};

}  // namespace dwso::testing

#endif  // DWSO_TESTS_ENGINE_FAKE_HOOKS_H_
