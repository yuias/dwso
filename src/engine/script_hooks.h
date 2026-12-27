#ifndef DWSO_ENGINE_SCRIPT_HOOKS_H_
#define DWSO_ENGINE_SCRIPT_HOOKS_H_

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <atomic>
#include <chrono>
#include <expected>
#include <functional>
#include <memory>
#include <string>

#include "base/error.h"
#include "base/paths.h"
#include "base/thread_check.h"
#include "engine/hooks.h"
#include "engine/worker_thread.h"
#include "model/config.h"
#include "model/settings.h"
#include "model/task.h"
#include "script/engine.h"
#include "script/events.h"

namespace dwso {

// The directory and the time limit of the configuration; the rest is the default.
ScriptOptions scriptOptions(const ConfigDir& config_dir, const Scripts& scripts);

// The hooks on a thread of their own, which runs one script after the other. The constructor, the destructor and the
// methods are used on the engine thread only.
//
// The two threads share the queue of jobs, the flag of interrupt() and the `queued` flags of progress(). A job owns its
// event and switches, and its result goes back as a handler on the engine executor. `now` and `log` of the options are
// called on the script thread.
//
// The object has to be destroyed before the execution context. A coroutine that still waits then is resumed, with an
// unchanged event, the next time the context runs.
class ScriptHooks final : public Hooks {
public:
    // Loading the scripts is the first job, so no event can pass it and nobody waits for it. `interrupted` of the
    // options is replaced by the flag of interrupt().
    ScriptHooks(asio::any_io_executor engine, ScriptOptions options);
    // Interrupts and joins the thread.
    ~ScriptHooks() override;
    ScriptHooks(const ScriptHooks&) = delete;
    ScriptHooks& operator=(const ScriptHooks&) = delete;

    Answer<BeforeRequestEvent> beforeRequest(BeforeRequestEvent event, ScriptSwitches switches) override;
    Answer<HeadersReceivedEvent> headersReceived(HeadersReceivedEvent event, ScriptSwitches switches) override;
    Answer<AuthRequiredEvent> authRequired(AuthRequiredEvent event, ScriptSwitches switches) override;
    asio::awaitable<HookAnswer<CompletedEvent>> completed(CompletedEvent event, ScriptSwitches switches) override;
    void error(ErrorEvent event, ScriptSwitches switches) override;
    void progress(ProgressEvent event, ScriptSwitches switches, std::shared_ptr<std::atomic<bool>> queued) override;
    asio::awaitable<std::expected<void, Error>> reload() override;
    asio::awaitable<void> drain(std::chrono::milliseconds limit) override;
    void interrupt() override;

private:
    template <class E>
    Answer<E> ask(E event, ScriptSwitches switches);
    // On the script thread.
    template <class E>
    HookAnswer<E> handle(E event, const ScriptSwitches& switches);
    void report(LogLevel level, std::string message) const;

    const asio::any_io_executor engine_;
    const std::function<void(LogLevel, std::string)> log_;
    std::atomic<bool> interrupted_{false};
    // Of the script thread. Without a machine, `failure_` says why.
    std::unique_ptr<ScriptEngine> scripts_;
    std::string failure_{};
    ThreadCheck thread_;
    WorkerThread worker_;  // the last member: destroyed first, and its jobs use the others
};

}  // namespace dwso

#endif  // DWSO_ENGINE_SCRIPT_HOOKS_H_
