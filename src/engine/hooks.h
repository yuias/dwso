#ifndef DWSO_ENGINE_HOOKS_H_
#define DWSO_ENGINE_HOOKS_H_

#include <asio/awaitable.hpp>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>

#include "base/error.h"
#include "model/settings.h"
#include "script/events.h"

// What the downloads ask of the scripts. Used on the engine thread.

namespace dwso {

// The event with the changes of the handlers.
template <class E>
struct HookAnswer {
    E event{};
    size_t handlers = 0;  // that ran to their end
};

class Hooks {
public:
    // Nothing: the waiting was cancelled. The handlers may still run then, and their result is dropped. A cancellation
    // reaches only a wait that has begun, so the caller asks for a stop before each call.
    template <class E>
    using Answer = asio::awaitable<std::optional<HookAnswer<E>>>;

    virtual ~Hooks() = default;
    virtual Answer<BeforeRequestEvent> beforeRequest(BeforeRequestEvent event, ScriptSwitches switches) = 0;
    virtual Answer<HeadersReceivedEvent> headersReceived(HeadersReceivedEvent event, ScriptSwitches switches) = 0;
    virtual Answer<AuthRequiredEvent> authRequired(AuthRequiredEvent event, ScriptSwitches switches) = 0;
    // Is waited for also after a cancellation, because the file is complete.
    virtual asio::awaitable<HookAnswer<CompletedEvent>> completed(CompletedEvent event, ScriptSwitches switches) = 0;
    // Queued; nobody waits.
    virtual void error(ErrorEvent event, ScriptSwitches switches) = 0;
    // As error(). `queued` is true while an event of its download waits to run, and nothing is queued then, so that
    // handlers that are slower than the events come do not delay the other hooks more and more.
    virtual void progress(ProgressEvent event, ScriptSwitches switches, std::shared_ptr<std::atomic<bool>> queued) = 0;
    // Reads the scripts anew. The error names those that failed to load.
    virtual asio::awaitable<std::expected<void, Error>> reload() = 0;
    // Waits until what is queued has run, at most `limit`.
    virtual asio::awaitable<void> drain(std::chrono::milliseconds limit) = 0;
    // The running script ends, and no other one runs any more; all calls are answered with the event unchanged.
    virtual void interrupt() = 0;
};

}  // namespace dwso

#endif  // DWSO_ENGINE_HOOKS_H_
