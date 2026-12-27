#include "script/engine.h"

#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "script/files.h"

namespace dwso {

std::expected<std::unique_ptr<ScriptEngine>, Error> ScriptEngine::create(ScriptOptions options) {
    auto vm = ScriptVm::create(options.limits);
    if (!vm) return std::unexpected(std::move(vm.error()));
    return std::unique_ptr<ScriptEngine>(new ScriptEngine(std::move(options), std::move(*vm)));
}

std::expected<void, Error> ScriptEngine::renew() {
    auto vm = ScriptVm::create(options_.limits);
    // The old machine and its handlers are used on.
    if (!vm) return std::unexpected(std::move(vm.error()));
    handlers_.clear();
    vm_ = std::move(*vm);
    return {};
}

std::expected<void, Error> ScriptEngine::load() {
    const auto failed = [this](Error error) {
        report(LogLevel::Error, std::format("Failed to load scripts: {}", error.message));
        return std::unexpected(std::move(error));
    };
    if (auto renewed = renew(); !renewed) return failed(std::move(renewed.error()));
    auto names = scriptFiles(options_.directory);
    if (!names) return failed(std::move(names.error()));

    size_t count = 0;
    std::string failures;
    for (const std::filesystem::path& name : *names) {
        if (interrupted()) break;
        const auto loaded = loadFile(name);
        if (loaded) continue;
        if (count++ > 0) failures += "; ";
        failures += std::format("{}: {}", pathText(name), loaded.error().message);
    }
    if (count == 0) return {};
    return std::unexpected(Error{std::format("{} script(s) failed to load: {}", count, failures)});
}

std::expected<void, Error> ScriptEngine::loadOnly(std::string_view file_name) {
    if (auto renewed = renew(); !renewed) return renewed;
    return loadFile(pathFromText(file_name));
}

std::expected<void, Error> ScriptEngine::loadFile(const std::filesystem::path& name) {
    const std::string file = pathText(name);
    const auto failed = [this, &file](std::string reason) {
        report(LogLevel::Error, std::format("Failed to load script {}: {}", file, reason));
        return std::unexpected(Error{std::move(reason)});
    };

    const auto source = readScript(options_.directory / name);
    if (!source) return failed(source.error().message);
    const auto registered = vm_->load(file, *source, startCheck());
    writeLog(file);
    if (!registered) return failed(reasonOf(registered.error()));
    // The promise callbacks of the file run now. Else they would run after the next call, under its name and limit.
    const auto jobs = vm_->runJobs(startCheck());
    writeLog(file);
    if (!jobs) return failed(reasonOf(jobs.error()));

    // The handlers of the file are taken over together, after all of them have been checked.
    std::vector<Handler> accepted;
    std::vector<std::string> warnings;
    for (const ScriptVm::Handler& each : *registered) {
        const std::optional<ScriptEvent> event = scriptEventOf(each.event);
        if (!event) return failed(std::format("Invalid event name: {}", each.event));
        std::optional<UrlFilter> filter;
        if (each.filter) {
            auto compiled = UrlFilter::create(*each.filter);
            // Not registered without its filter, or a handler that supplies a credential would send it to every host.
            if (!compiled) {
                return failed(
                        std::format("Invalid URL filter pattern: {}: {}", *each.filter, compiled.error().message));
            }
            filter = std::move(*compiled);
        }
        if (each.filter_ignored) {
            warnings.push_back(
                    std::format("{}: the filter of a handler for {} is not a string and is ignored; it runs for every "
                                "URL",
                                file, each.event));
        }
        accepted.push_back({.event = *event, .filter = std::move(filter), .callback = each.callback, .file = file});
    }
    for (std::string& warning : warnings) report(LogLevel::Warn, std::move(warning));
    handlers_.insert(handlers_.end(), std::make_move_iterator(accepted.begin()),
                     std::make_move_iterator(accepted.end()));
    report(LogLevel::Info, std::format("Loaded script: {}", file));
    return {};
}

HandlerReport ScriptEngine::run(BeforeRequestEvent& event, const ScriptSwitches& switches) {
    return dispatch(ScriptEvent::BeforeRequest, event, switches);
}

HandlerReport ScriptEngine::run(HeadersReceivedEvent& event, const ScriptSwitches& switches) {
    return dispatch(ScriptEvent::HeadersReceived, event, switches);
}

HandlerReport ScriptEngine::run(AuthRequiredEvent& event, const ScriptSwitches& switches) {
    return dispatch(ScriptEvent::AuthRequired, event, switches);
}

HandlerReport ScriptEngine::run(CompletedEvent& event, const ScriptSwitches& switches) {
    return dispatch(ScriptEvent::Completed, event, switches);
}

HandlerReport ScriptEngine::run(ErrorEvent& event, const ScriptSwitches& switches) {
    return dispatch(ScriptEvent::Error, event, switches);
}

HandlerReport ScriptEngine::run(ProgressEvent& event, const ScriptSwitches& switches) {
    return dispatch(ScriptEvent::Progress, event, switches);
}

template <class E>
HandlerReport ScriptEngine::dispatch(ScriptEvent kind, E& event, const ScriptSwitches& switches) {
    HandlerReport done;
    for (const Handler& handler : handlers_) {
        if (handler.event != kind) continue;
        if (interrupted()) break;
        if (const auto found = switches.find(handler.file); found != switches.end() && !found->second) continue;
        // With the URL as the handlers before have left it.
        if (handler.filter && !handler.filter->matches(event.url)) continue;

        const auto fail = [&](const std::string& reason) {
            report(LogLevel::Error, std::format("Script execution error in {}: {}", handler.file, reason));
            done.errors.push_back(std::format("{}: {}", handler.file, reason));
        };
        const auto result = vm_->call(handler.callback, encodeEvent(event), startCheck());
        bool taken = result.has_value();
        if (!result) {
            fail(reasonOf(result.error()));
        } else if constexpr (requires { applyChanges(std::string_view(), event); }) {
            if (const auto applied = applyChanges(result->event_json, event); !applied) {
                fail(applied.error().message);
                taken = false;
            }
        }
        if (taken) {
            ++done.ran;
            done.stopped = result->returned_false;
        }
        // Also after a handler that has failed, so that no callback of it is left for the next one.
        if (const auto jobs = vm_->runJobs(startCheck()); !jobs) fail(reasonOf(jobs.error()));
        writeLog(handler.file);
        if (done.stopped) break;
    }
    return done;
}

InterruptCheck ScriptEngine::startCheck() const {
    const bool limited = options_.time_limit.count() > 0;
    const auto start = limited ? options_.now() : std::chrono::steady_clock::time_point{};
    return [this, limited, start]() -> std::optional<VmError::Kind> {
        if (interrupted()) return VmError::Kind::Interrupted;
        // In milliseconds, because a long limit does not fit the unit of the clock.
        if (limited &&
            std::chrono::duration_cast<std::chrono::milliseconds>(options_.now() - start) >= options_.time_limit) {
            return VmError::Kind::TimeLimit;
        }
        return std::nullopt;
    };
}

bool ScriptEngine::interrupted() const { return options_.interrupted && options_.interrupted(); }

std::string ScriptEngine::reasonOf(const VmError& error) const {
    if (error.kind != VmError::Kind::TimeLimit) return error.message;
    return std::format("ran longer than {} s", std::chrono::duration<double>(options_.time_limit).count());
}

void ScriptEngine::writeLog(std::string_view file) {
    for (const std::string& line : vm_->takeLog()) {
        report(LogLevel::Info, std::format("[Script] {}: {}", file, line));
    }
}

void ScriptEngine::report(LogLevel level, std::string message) const {
    if (options_.log) options_.log(level, std::move(message));
}

}  // namespace dwso
