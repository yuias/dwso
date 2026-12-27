#include "script/vm.h"

#include <quickjs.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/thread_check.h"
#include "base/utf.h"

namespace dwso {
namespace {

// What a script can make the program keep outside the memory of QuickJS, which is what its limit counts.
constexpr size_t kMaxLogLines = 1000;
constexpr size_t kMaxLogBytes = 1024 * 1024;
constexpr size_t kMaxHandlers = 1000;                    // of one file
constexpr size_t kMaxRegistrationBytes = 1024 * 1024;    // of the names and filters of one file
constexpr size_t kMaxMessageBytes = 4096;                // of an error
constexpr size_t kReserveMemoryBytes = 4 * 1024 * 1024;  // for the error that ends a script whose memory is full
constexpr size_t kReserveStackBytes = 256 * 1024;        // to call a function when the script is at its stack limit
constexpr int kStepsPerQuestion = 10'000;                // JS_INTERRUPT_COUNTER_INIT of QuickJS

// `register` and `write` are the functions of this file.
constexpr std::string_view kSetup = R"js((function (register, write) {
    globalThis.dwso = {
        on(eventName, callback, filter) {
            if (typeof callback !== 'function') throw new Error('Callback must be a function');
            if (filter instanceof String) filter = filter.valueOf();
            register(typeof eventName === 'string' ? eventName : String(JSON.stringify(eventName)), callback, filter);
            return true;
        },
        log(message) { write(String(message)); },
        config: { get(key) { return undefined; } },
    };
    const line = (prefix) => (...args) => write(prefix + args.map(String).join(' '));
    globalThis.console = {
        log: line(''),
        info: line(''),
        warn: line('[WARN] '),
        error: line('[ERROR] '),
        debug: line('[DEBUG] '),
    };
}))js";

// The longest start of the text with at most `bytes` bytes that does not cut a character.
std::string_view startOf(std::string_view text, size_t bytes) {
    if (text.size() <= bytes) return text;
    while (bytes > 0 && (static_cast<unsigned char>(text[bytes]) & 0xC0) == 0x80) --bytes;
    return text.substr(0, bytes);
}

// The string of a value, as String() makes it. Nothing when that throws; the exception is then pending.
std::optional<std::string> textOf(JSContext* context, JSValueConst value) {
    size_t length = 0;
    const char* chars = JS_ToCStringLen(context, &length, value);
    if (!chars) return std::nullopt;
    const auto release = [context](const char* owned) { JS_FreeCString(context, owned); };
    const std::unique_ptr<const char, decltype(release)> owned(chars, release);
    std::string text(chars, length);
    // A string of JavaScript can hold half of a surrogate pair.
    if (!isUtf8(text)) text = toUtf8(toUtf16(text));
    return text;
}

}  // namespace

struct ScriptVm::State {
    struct Registration {
        JSValue callback;
        Handler handler;
    };

    explicit State(VmLimits vm_limits) : limits(vm_limits) {}

    ~State() {
        if (context) {
            for (const JSValue callback : callbacks) JS_FreeValue(context, callback);
            discardRegistrations();
            forgetReturned();
            JS_FreeValue(context, noop);
            JS_FreeContext(context);
        }
        if (runtime) JS_FreeRuntime(runtime);
    }

    State(const State&) = delete;
    State& operator=(const State&) = delete;

    bool setUp() {
        runtime = JS_NewRuntime();
        if (!runtime) return false;
        JS_SetMemoryLimit(runtime, limits.memory_bytes);
        JS_SetMaxStackSize(runtime, limits.stack_bytes);
        context = JS_NewContext(runtime);
        if (!context) return false;
        JS_SetContextOpaque(context, this);
        JS_SetInterruptHandler(runtime, &State::interrupt, this);

        noop = JS_NewCFunction(context, &State::doNothing, "", 0);
        const JSValue setup = JS_Eval(context, kSetup.data(), kSetup.size(), "<dwso>", JS_EVAL_TYPE_GLOBAL);
        JSValue functions[] = {JS_NewCFunction(context, &State::registerHandler, "register", 3),
                               JS_NewCFunction(context, &State::write, "write", 1)};
        JSValue done = JS_EXCEPTION;
        if (!JS_IsException(noop) && !JS_IsException(setup) && !JS_IsException(functions[0]) &&
            !JS_IsException(functions[1])) {
            done = JS_Call(context, setup, JS_UNDEFINED, 2, functions);
        }
        const bool ok = !JS_IsException(done);
        JS_FreeValue(context, done);
        JS_FreeValue(context, functions[0]);
        JS_FreeValue(context, functions[1]);
        JS_FreeValue(context, setup);
        if (!ok) JS_FreeValue(context, JS_GetException(context));
        return ok;
    }

    // The functions that QuickJS calls. No C++ exception may leave them, because QuickJS is C.

    static JSValue doNothing(JSContext* /*context*/, JSValueConst /*this_value*/, int /*count*/,
                             JSValueConst* /*arguments*/) {
        return JS_UNDEFINED;
    }

    static JSValue registerHandler(JSContext* context, JSValueConst /*this_value*/, int /*count*/,
                                   JSValueConst* arguments) noexcept {
        State& state = *static_cast<State*>(JS_GetContextOpaque(context));
        // Later, from a handler or a promise, `dwso.on` has no effect.
        if (!state.loading) return JS_UNDEFINED;
        try {
            Handler handler;
            auto name = textOf(context, arguments[0]);
            if (!name) return JS_EXCEPTION;
            handler.event = std::move(*name);
            if (JS_IsString(arguments[2])) {
                auto filter = textOf(context, arguments[2]);
                if (!filter) return JS_EXCEPTION;
                if (!filter->empty()) handler.filter = std::move(*filter);
            } else {
                handler.filter_ignored = !JS_IsUndefined(arguments[2]) && !JS_IsNull(arguments[2]);
            }
            state.registration_bytes += handler.event.size() + (handler.filter ? handler.filter->size() : 0);
            if (state.registrations.size() >= kMaxHandlers || state.registration_bytes > kMaxRegistrationBytes) {
                return JS_ThrowRangeError(context, "too many handlers");
            }
            // The reference is taken only when nothing can throw any more.
            state.registrations.push_back({JS_UNDEFINED, std::move(handler)});
            state.registrations.back().callback = JS_DupValue(context, arguments[1]);
            return JS_UNDEFINED;
        } catch (...) {
            return JS_ThrowOutOfMemory(context);
        }
    }

    static JSValue write(JSContext* context, JSValueConst /*this_value*/, int /*count*/,
                         JSValueConst* arguments) noexcept {
        State& state = *static_cast<State*>(JS_GetContextOpaque(context));
        if (state.log.size() >= kMaxLogLines || state.log_bytes >= kMaxLogBytes) return JS_UNDEFINED;
        try {
            auto line = textOf(context, arguments[0]);
            if (!line) return JS_EXCEPTION;
            const size_t kept = startOf(*line, kMaxLogBytes - state.log_bytes).size();
            // A line that is cut fills the log, so that no later one comes after it.
            state.log_bytes = kept < line->size() ? kMaxLogBytes : state.log_bytes + kept;
            line->resize(kept);
            state.log.push_back(std::move(*line));
            return JS_UNDEFINED;
        } catch (...) {
            return JS_ThrowOutOfMemory(context);
        }
    }

    static int interrupt(JSContext* /*context*/, void* opaque) noexcept {
        State& state = *static_cast<State*>(opaque);
        if (state.burning) {
            state.asked_while_burning = true;
            return 0;
        }
        if (!state.check) return 0;
        if (!state.stopped) {
            state.stopped = state.ask();
            if (!state.stopped) return 0;
            // The error that ends the script cannot be caught. Without memory to make it, `null` is thrown instead,
            // which can, and an async function then ends the program.
            JS_SetMemoryLimit(state.runtime, state.limits.memory_bytes + kReserveMemoryBytes);
        }
        if (!state.draining) state.useUpSteps();
        return 1;
    }

    std::optional<VmError::Kind> ask() const noexcept {
        try {
            return (*check)();
        } catch (...) {
            return VmError::Kind::Interrupted;
        }
    }

    // QuickJS asks again only after 10,000 steps. A promise turns even the error that ends a script into a rejection
    // and goes on, and a loop around it would then run for ever, when the questions always fall into the promise. So
    // all but the last of the steps are used up here: the next step of the script is asked about again.
    void useUpSteps() noexcept {
        burning = true;
        JS_SetMaxStackSize(runtime, limits.stack_bytes + kReserveStackBytes);
        const auto step = [this] {
            const JSValue result = JS_Call(context, noop, JS_UNDEFINED, 0, nullptr);
            if (JS_IsException(result)) JS_FreeValue(context, JS_GetException(context));
        };
        // To the next question, from where the count starts anew.
        asked_while_burning = false;
        for (int i = 0; i < kStepsPerQuestion && !asked_while_burning; ++i) step();
        for (int i = 1; i < kStepsPerQuestion; ++i) step();
        JS_SetMaxStackSize(runtime, limits.stack_bytes);
        burning = false;
    }

    // Before a script runs. An error when the check says so already.
    std::expected<void, VmError> begin(const InterruptCheck& interrupt_check) {
        thread.check();
        JS_UpdateStackTop(runtime);
        forgetReturned();
        check = &interrupt_check;
        stopped = ask();
        if (!stopped) return {};
        const VmError error = stoppedError();
        end();
        return std::unexpected(error);
    }

    // After a script has run.
    void end() {
        if (stopped) {
            drain();
            forgetReturned();
            JS_SetMemoryLimit(runtime, limits.memory_bytes);
        }
        check = nullptr;
        stopped.reset();
    }

    // Removes the jobs of a script that was ended, so that they do not run with the next one. With a stack of one byte
    // no function of a script can begin, so this ends however many jobs there are.
    void drain() {
        draining = true;
        JS_SetMaxStackSize(runtime, 1);
        JSContext* of_job = nullptr;
        for (int result = JS_ExecutePendingJob(runtime, &of_job); result != 0;
             result = JS_ExecutePendingJob(runtime, &of_job)) {
            if (result < 0) JS_FreeValue(of_job, JS_GetException(of_job));
        }
        JS_SetMaxStackSize(runtime, limits.stack_bytes);
        draining = false;
    }

    VmError stoppedError() const {
        if (*stopped == VmError::Kind::Interrupted) return {VmError::Kind::Interrupted, "the script was interrupted"};
        return {*stopped, "the script ran past its time limit"};
    }

    VmError memoryError() const {
        return {VmError::Kind::MemoryLimit,
                std::format("exceeded the memory limit of {} MiB", limits.memory_bytes / (1024 * 1024))};
    }

    // What the pending exception stands for. Describing it can run the script, so this is called before end().
    VmError failure() {
        const JSValue exception = JS_GetException(context);
        // QuickJS throws null when there is no memory for its error.
        const bool is_null = JS_IsNull(exception);
        const bool uncatchable = JS_IsUncatchableError(exception);
        const std::string message = stopped || is_null ? std::string() : describe(exception);
        JS_FreeValue(context, exception);
        if (stopped) return stoppedError();
        if (is_null || (uncatchable && (message.empty() || message.contains("out of memory")))) {
            JS_RunGC(runtime);
            return memoryError();
        }
        return {VmError::Kind::Exception, message};
    }

    // The text of an exception, with the file and the line that it came from.
    std::string describe(JSValueConst exception) {
        const auto read = [this](JSValueConst value) -> std::string {
            auto text = textOf(context, value);
            if (text) return std::move(*text);
            JS_FreeValue(context, JS_GetException(context));
            return {};
        };
        std::string message = read(exception);
        if (JS_IsError(exception)) {
            const JSValue stack = JS_GetPropertyStr(context, exception, "stack");
            if (JS_IsException(stack)) {
                JS_FreeValue(context, JS_GetException(context));
            } else if (JS_IsString(stack)) {
                const std::string frames = read(stack);
                const std::string_view first = trimWhiteSpace(std::string_view(frames).substr(0, frames.find('\n')));
                if (!first.empty()) message += std::format(" {}", first);
            }
            JS_FreeValue(context, stack);
        }
        message.resize(startOf(message, kMaxMessageBytes).size());
        return message;
    }

    void discardRegistrations() {
        for (const Registration& registration : registrations) JS_FreeValue(context, registration.callback);
        registrations.clear();
        registration_bytes = 0;
    }

    void forgetReturned() {
        JS_FreeValue(context, returned);
        returned = JS_UNDEFINED;
    }

    const VmLimits limits;
    JSRuntime* runtime = nullptr;
    JSContext* context = nullptr;
    JSValue noop = JS_UNDEFINED;
    JSValue returned = JS_UNDEFINED;  // the promise that the last call returned
    std::vector<JSValue> callbacks;

    // Of the script that runs. No script runs without a check.
    const InterruptCheck* check = nullptr;
    std::optional<VmError::Kind> stopped;
    bool burning = false;
    bool asked_while_burning = false;
    bool draining = false;

    bool loading = false;
    std::vector<Registration> registrations;
    size_t registration_bytes = 0;
    std::vector<std::string> log;
    size_t log_bytes = 0;

    ThreadCheck thread;
};

ScriptVm::ScriptVm(std::unique_ptr<State> state) : state_(std::move(state)) {}

ScriptVm::~ScriptVm() { state_->thread.check(); }

std::expected<std::unique_ptr<ScriptVm>, Error> ScriptVm::create(VmLimits limits) {
    auto state = std::make_unique<State>(limits);
    if (!state->setUp()) return std::unexpected(Error{"cannot make a JavaScript machine"});
    return std::unique_ptr<ScriptVm>(new ScriptVm(std::move(state)));
}

std::expected<std::vector<ScriptVm::Handler>, VmError> ScriptVm::load(const std::string& file_name,
                                                                      const std::string& source,
                                                                      const InterruptCheck& check) {
    State& state = *state_;
    if (const auto begun = state.begin(check); !begun) return std::unexpected(begun.error());

    // A byte order mark is not a part of the script.
    const size_t start = source.starts_with("\xEF\xBB\xBF") ? 3 : 0;
    state.loading = true;
    const JSValue result = JS_Eval(state.context, source.c_str() + start, source.size() - start, file_name.c_str(),
                                   JS_EVAL_TYPE_GLOBAL);
    state.loading = false;
    std::optional<VmError> error;
    if (JS_IsException(result)) error = state.failure();
    JS_FreeValue(state.context, result);
    // Also when the script seems to have run to its end: a promise has turned the error into a rejection.
    if (state.stopped) error = state.stoppedError();
    state.end();
    if (error) {
        state.discardRegistrations();
        return std::unexpected(std::move(*error));
    }

    std::vector<Handler> handlers;
    for (State::Registration& registration : state.registrations) {
        registration.handler.callback = static_cast<int>(state.callbacks.size());
        state.callbacks.push_back(registration.callback);
        handlers.push_back(std::move(registration.handler));
    }
    state.registrations.clear();  // the callbacks are now those of `callbacks`
    state.registration_bytes = 0;
    return handlers;
}

std::expected<ScriptVm::Result, VmError> ScriptVm::call(int callback, const std::string& event_json,
                                                        const InterruptCheck& check) {
    State& state = *state_;
    state.thread.check();
    if (callback < 0 || std::cmp_greater_equal(callback, state.callbacks.size())) {
        return std::unexpected(VmError{VmError::Kind::Exception, "there is no such handler"});
    }
    if (const auto begun = state.begin(check); !begun) return std::unexpected(begun.error());

    JSContext* const context = state.context;
    Result result;
    std::optional<VmError> error;
    JSValue event = JS_ParseJSON(context, event_json.c_str(), event_json.size(), "<event>");
    JSValue returned = JS_UNDEFINED;
    if (JS_IsException(event)) {
        error = state.failure();
    } else {
        returned = JS_Call(context, state.callbacks[static_cast<size_t>(callback)], JS_UNDEFINED, 1, &event);
        if (JS_IsException(returned)) {
            error = state.failure();
        } else if (!state.stopped) {
            result.returned_false = JS_IsBool(returned) && JS_ToBool(context, returned) == 0;
            // Reading the object runs the script too, in a getter or a toJSON.
            const JSValue json = JS_JSONStringify(context, event, JS_UNDEFINED, JS_UNDEFINED);
            if (JS_IsException(json)) {
                error = state.failure();
            } else if (JS_IsString(json)) {
                auto text = textOf(context, json);
                if (text) {
                    result.event_json = std::move(*text);
                } else {
                    error = state.failure();
                }
            }
            JS_FreeValue(context, json);
        }
    }
    JS_FreeValue(context, event);
    if (state.stopped) error = state.stoppedError();
    if (!error && JS_IsPromise(returned)) state.returned = JS_DupValue(context, returned);
    JS_FreeValue(context, returned);
    state.end();
    if (error) return std::unexpected(std::move(*error));
    return result;
}

std::expected<void, VmError> ScriptVm::runJobs(const InterruptCheck& check) {
    State& state = *state_;
    state.thread.check();
    if (!JS_IsJobPending(state.runtime) && JS_IsUndefined(state.returned)) return {};
    // begin() forgets the promise of the last call.
    const JSValue returned = std::exchange(state.returned, JS_UNDEFINED);
    JSContext* const context = state.context;
    if (const auto begun = state.begin(check); !begun) {
        JS_FreeValue(context, returned);
        return std::unexpected(begun.error());
    }

    std::optional<VmError> error;
    JSContext* of_job = nullptr;
    while (!state.stopped) {
        const int result = JS_ExecutePendingJob(state.runtime, &of_job);
        if (result == 0) break;
        if (result > 0) continue;
        if (error) {
            JS_FreeValue(context, JS_GetException(context));
        } else {
            error = state.failure();
        }
    }
    if (!error && !state.stopped && JS_IsPromise(returned) &&
        JS_PromiseState(context, returned) == JS_PROMISE_REJECTED) {
        JS_Throw(context, JS_PromiseResult(context, returned));
        error = state.failure();
    }
    JS_FreeValue(context, returned);
    if (state.stopped) error = state.stoppedError();
    state.end();
    if (error) return std::unexpected(std::move(*error));
    return {};
}

std::vector<std::string> ScriptVm::takeLog() {
    state_->thread.check();
    state_->log_bytes = 0;
    return std::exchange(state_->log, {});
}

}  // namespace dwso
