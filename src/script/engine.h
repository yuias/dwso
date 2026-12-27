#ifndef DWSO_SCRIPT_ENGINE_H_
#define DWSO_SCRIPT_ENGINE_H_

#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/error.h"
#include "base/time.h"
#include "model/settings.h"
#include "model/task.h"
#include "script/events.h"
#include "script/filter.h"
#include "script/vm.h"

// Loads the scripts and runs their handlers for an event.

namespace dwso {

struct ScriptOptions {
    std::filesystem::path directory{};
    // For the load of each file and for each call of a handler, and each time again for the promise callbacks after it.
    // 0: no limit.
    std::chrono::milliseconds time_limit{30000};
    VmLimits limits{};
    MonotonicClock now = steadyNow;       // for the time limit
    std::function<bool()> interrupted{};  // true: the running script ends, and no other one runs
    std::function<void(LogLevel, std::string)> log{};
};

// What came of the handlers of one event.
struct HandlerReport {
    size_t ran = 0;  // handlers whose changes were taken over
    bool stopped = false;
    std::vector<std::string> errors{};  // `<file>: <reason>` of each handler that failed
};

// Used on one thread, whose stack is twice `limits.stack_bytes` of the options.
class ScriptEngine {
public:
    // Without scripts until load() is called.
    static std::expected<std::unique_ptr<ScriptEngine>, Error> create(ScriptOptions options);

    // Loads all scripts of the directory into a new machine, so that nothing of the earlier ones is left. A file that
    // fails registers nothing, and the others load; the error names those that failed. The switches do not count here.
    std::expected<void, Error> load();
    // Like load(), with this file of the directory alone.
    std::expected<void, Error> loadOnly(std::string_view file_name);

    // Runs the handlers for the event, in the order of the files and within a file in the order of registration. Those
    // of the events that can be changed leave their changes in `event`.
    HandlerReport run(BeforeRequestEvent& event, const ScriptSwitches& switches);
    HandlerReport run(HeadersReceivedEvent& event, const ScriptSwitches& switches);
    HandlerReport run(AuthRequiredEvent& event, const ScriptSwitches& switches);
    HandlerReport run(CompletedEvent& event, const ScriptSwitches& switches);
    HandlerReport run(ErrorEvent& event, const ScriptSwitches& switches);
    HandlerReport run(ProgressEvent& event, const ScriptSwitches& switches);

private:
    struct Handler {
        ScriptEvent event{};
        std::optional<UrlFilter> filter = std::nullopt;
        int callback = 0;
        std::string file{};
    };

    ScriptEngine(ScriptOptions options, std::unique_ptr<ScriptVm> vm)
        : options_(std::move(options)), vm_(std::move(vm)) {}

    std::expected<void, Error> renew();
    std::expected<void, Error> loadFile(const std::filesystem::path& name);
    template <class E>
    HandlerReport dispatch(ScriptEvent kind, E& event, const ScriptSwitches& switches);
    // The check of one load or call, whose time begins now.
    InterruptCheck startCheck() const;
    bool interrupted() const;
    std::string reasonOf(const VmError& error) const;
    void writeLog(std::string_view file);
    void report(LogLevel level, std::string message) const;

    ScriptOptions options_;
    std::unique_ptr<ScriptVm> vm_;
    std::vector<Handler> handlers_{};
};

}  // namespace dwso

#endif  // DWSO_SCRIPT_ENGINE_H_
