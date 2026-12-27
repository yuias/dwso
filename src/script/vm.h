#ifndef DWSO_SCRIPT_VM_H_
#define DWSO_SCRIPT_VM_H_

#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/error.h"

// The JavaScript machine that runs the scripts, with the globals `dwso` and `console`. A script has no
// other way out of it than these two.

namespace dwso {

struct VmLimits {
    size_t memory_bytes = 256 * 1024 * 1024;  // of all scripts together
    // Of the JavaScript of a script. The thread that uses the machine needs twice as much, for what runs between two
    // checks of this limit and for the functions that a script calls.
    size_t stack_bytes = 4 * 1024 * 1024;
};

struct VmError {
    enum class Kind { Exception, TimeLimit, MemoryLimit, Interrupted };

    Kind kind = Kind::Exception;
    std::string message{};
};

// TimeLimit or Interrupted: the script ends now. Asked before a script runs and then from time to time while it does,
// until it has answered so once.
using InterruptCheck = std::function<std::optional<VmError::Kind>()>;

// Used on one thread. After every error it works for the next call: what a script has put into globals stays, so a
// script that keeps the memory full makes later calls fail too, until a new machine is made.
class ScriptVm {
public:
    // A handler that a script has registered with `dwso.on`.
    struct Handler {
        int callback = 0;     // for call()
        std::string event{};  // as the script names it, which may be no event
        std::optional<std::string> filter = std::nullopt;
        bool filter_ignored = false;  // a filter was given that is no string, so there is none
    };

    struct Result {
        bool returned_false = false;
        std::string event_json{};  // the object as the handler has left it
    };

    static std::expected<std::unique_ptr<ScriptVm>, Error> create(VmLimits limits);
    ~ScriptVm();

    ScriptVm(const ScriptVm&) = delete;
    ScriptVm& operator=(const ScriptVm&) = delete;

    // Runs the file, which an error names, and returns its handlers in the order of their registration. After an error
    // none of them exists.
    std::expected<std::vector<Handler>, VmError> load(const std::string& file_name, const std::string& source,
                                                      const InterruptCheck& check);

    // Calls a handler with the object that `event_json` describes. An async handler returns at its first `await`; its
    // later changes are not in `event_json`.
    std::expected<Result, VmError> call(int callback, const std::string& event_json, const InterruptCheck& check);

    // Runs the callbacks of promises that wait. An error also when the promise that the last call returned has been
    // rejected.
    std::expected<void, VmError> runJobs(const InterruptCheck& check);

    // What the scripts have logged since the last call of this: at most 1,000 lines and 1 MiB.
    std::vector<std::string> takeLog();

private:
    struct State;

    explicit ScriptVm(std::unique_ptr<State> state);

    std::unique_ptr<State> state_;
};

}  // namespace dwso

#endif  // DWSO_SCRIPT_VM_H_
