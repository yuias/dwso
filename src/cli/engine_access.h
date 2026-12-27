#ifndef DWSO_CLI_ENGINE_ACCESS_H_
#define DWSO_CLI_ENGINE_ACCESS_H_

#include <asio/awaitable.hpp>
#include <exception>
#include <future>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "engine/engine.h"
#include "log/app_log.h"

// What the daemon and the commands that run in their own process do with an engine from their own thread.

namespace dwso {

// Runs `operation`, a coroutine that takes the Downloads, on the engine thread, and waits for its result. An exception
// of it is thrown here.
template <class Operation>
auto callEngine(Engine& engine, Operation operation) {
    using Result = typename std::invoke_result_t<Operation&, Downloads&>::value_type;
    const auto promise = std::make_shared<std::promise<Result>>();
    std::future<Result> result = promise->get_future();
    const bool accepted = engine.run(
            [promise, operation = std::move(operation)](Downloads& downloads) mutable -> asio::awaitable<void> {
                try {
                    if constexpr (std::is_void_v<Result>) {
                        co_await operation(downloads);
                        promise->set_value();
                    } else {
                        promise->set_value(co_await operation(downloads));
                    }
                } catch (...) {
                    promise->set_exception(std::current_exception());
                }
            });
    if (!accepted) throw std::logic_error("the engine has been shut down");
    return result.get();
}

// The level of the log for a line of the engine.
LogSeverity severityOf(LogLevel level);

// Makes the engine write its messages and each completed download into the log.
void writeToLog(EngineOptions& options, AppLog& log);

// The lines of a process that has loaded the files.
void logLoaded(Engine& engine, AppLog& log);

}  // namespace dwso

#endif  // DWSO_CLI_ENGINE_ACCESS_H_
