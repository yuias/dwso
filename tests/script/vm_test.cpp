#include "script/vm.h"

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/thread.h"

namespace dwso {
namespace {

using Lines = std::vector<std::string>;

// A machine needs a larger stack than a program has by default, so each case runs on a thread of its own.
void onScriptThread(const std::function<void()>& body) {
    std::exception_ptr failure;
    Thread thread(8 * 1024 * 1024, [&] {
        try {
            body();
        } catch (...) {
            failure = std::current_exception();  // of an assertion that did not hold
        }
    });
    thread.join();
    if (failure) std::rethrow_exception(failure);
}

const InterruptCheck kNever = [] { return std::optional<VmError::Kind>(); };

// Says stop at the question with this number, and counts them.
InterruptCheck stopAt(int question, int& asked, VmError::Kind kind = VmError::Kind::TimeLimit) {
    return [question, &asked, kind]() -> std::optional<VmError::Kind> {
        if (++asked < question) return std::nullopt;
        return kind;
    };
}

std::unique_ptr<ScriptVm> makeVm(VmLimits limits = {}) {
    auto vm = ScriptVm::create(limits);
    REQUIRE(vm);
    return std::move(*vm);
}

std::vector<ScriptVm::Handler> load(ScriptVm& vm, const std::string& source) {
    auto handlers = vm.load("a.js", source, kNever);
    INFO((handlers ? std::string() : handlers.error().message));
    REQUIRE(handlers);
    return std::move(*handlers);
}

// The callback of a handler with this function.
int handler(ScriptVm& vm, const std::string& function) {
    const auto handlers = load(vm, "dwso.on('beforeRequest', " + function + ");");
    REQUIRE(handlers.size() == 1);
    return handlers[0].callback;
}

ScriptVm::Result call(ScriptVm& vm, int callback, const std::string& event = R"({"url":"u"})") {
    auto result = vm.call(callback, event, kNever);
    INFO((result ? std::string() : result.error().message));
    REQUIRE(result);
    return std::move(*result);
}

VmError loadError(ScriptVm& vm, const std::string& source, const InterruptCheck& check = kNever) {
    const auto handlers = vm.load("a.js", source, check);
    REQUIRE_FALSE(handlers);
    return handlers.error();
}

void checkWorks(ScriptVm& vm) {
    const int callback = handler(vm, "e => { e.url += '!'; }");
    CHECK(call(vm, callback).event_json == R"({"url":"u!"})");
}

TEST_CASE("dwso.log and the console write lines, three of them with a level in front") {
    onScriptThread([] {
        const auto vm = makeVm();
        load(*vm, R"(dwso.log('plain'); dwso.log(42); console.log('a', 1, 'b'); console.info('info');
                     console.warn('careful'); console.error('bad'); console.debug('detail');)");
        CHECK(vm->takeLog() ==
              Lines{"plain", "42", "a 1 b", "info", "[WARN] careful", "[ERROR] bad", "[DEBUG] detail"});
        CHECK(vm->takeLog().empty());
    });
}

TEST_CASE("Of the lines of one load, the first 1000 are kept") {
    onScriptThread([] {
        const auto vm = makeVm();
        load(*vm, "for (let i = 0; i < 1001; i++) dwso.log(i);");
        const Lines lines = vm->takeLog();
        REQUIRE(lines.size() == 1000);
        CHECK(lines.back() == "999");
    });
}

TEST_CASE("The lines of one load are cut at 1 MiB, and none follows") {
    onScriptThread([] {
        const auto vm = makeVm();
        load(*vm, "const half = 'x'.repeat(600000); dwso.log(half); dwso.log(half); dwso.log('more');");
        const Lines lines = vm->takeLog();
        REQUIRE(lines.size() == 2);
        CHECK(lines[1].size() == 1024 * 1024 - 600000);
    });
}

TEST_CASE("dwso.on returns true and keeps events and filters in the order of the calls") {
    onScriptThread([] {
        const auto vm = makeVm();
        const auto handlers = load(*vm, R"(
            console.log(dwso.on('completed', () => {}, 'twimg.com'));
            dwso.on('no such event', () => {});
            dwso.on('complete', () => {}, '');
            dwso.on('error', () => {}, /twimg/);)");
        CHECK(vm->takeLog() == Lines{"true"});
        REQUIRE(handlers.size() == 4);
        CHECK(handlers[0].event == "completed");
        CHECK(handlers[0].filter == "twimg.com");
        CHECK(handlers[1].event == "no such event");
        CHECK(handlers[1].filter == std::nullopt);
        CHECK_FALSE(handlers[1].filter_ignored);
        CHECK(handlers[2].filter == std::nullopt);
        CHECK_FALSE(handlers[2].filter_ignored);
        CHECK(handlers[3].filter == std::nullopt);
        CHECK(handlers[3].filter_ignored);
    });
}

TEST_CASE("A file that registers more than 1000 handlers fails") {
    onScriptThread([] {
        const auto vm = makeVm();
        const VmError error = loadError(*vm, "for (let i = 0; i < 1001; i++) dwso.on('completed', () => {});");
        CHECK(error.message.starts_with("RangeError: too many handlers"));
        checkWorks(*vm);
    });
}

TEST_CASE("A callback that is no function is an error") {
    onScriptThread([] {
        const auto vm = makeVm();
        const VmError error = loadError(*vm, "dwso.on('completed', 'name');");
        CHECK(error.kind == VmError::Kind::Exception);
        CHECK(error.message.starts_with("Error: Callback must be a function"));
    });
}

TEST_CASE("dwso.config.get gives undefined") {
    onScriptThread([] {
        const auto vm = makeVm();
        const int callback = handler(*vm, "e => { e.url = String(dwso.config.get('x')); }");
        CHECK(call(*vm, callback).event_json == R"({"url":"undefined"})");
    });
}

TEST_CASE("A call gives the object as the handler left it, and whether it returned false") {
    onScriptThread([] {
        const auto vm = makeVm();
        const auto handlers = load(*vm, R"(
            dwso.on('beforeRequest', e => { e.headers['X-A'] = e.url; return false; });
            dwso.on('beforeRequest', e => e);)");
        const auto stopped = call(*vm, handlers[0].callback, R"({"url":"日本","headers":{}})");
        CHECK(stopped.returned_false);
        CHECK(stopped.event_json == R"({"url":"日本","headers":{"X-A":"日本"}})");
        CHECK_FALSE(call(*vm, handlers[1].callback).returned_false);
    });
}

TEST_CASE("An exception of a file names the file and the line") {
    onScriptThread([] {
        const auto vm = makeVm();
        const VmError error = loadError(*vm, "\n\nthrow new Error('boom');");
        CHECK(error.kind == VmError::Kind::Exception);
        CHECK(error.message.starts_with("Error: boom"));
        CHECK(error.message.contains("a.js:3:"));
        checkWorks(*vm);
    });
}

TEST_CASE("A syntax error names the file and the line") {
    onScriptThread([] {
        const auto vm = makeVm();
        const VmError error = loadError(*vm, "\nlet x = ;");
        CHECK(error.kind == VmError::Kind::Exception);
        CHECK(error.message.starts_with("SyntaxError: "));
        CHECK(error.message.contains("a.js:2:"));
        checkWorks(*vm);
    });
}

TEST_CASE("A file that begins with a byte order mark runs") {
    onScriptThread([] {
        const auto vm = makeVm();
        load(*vm,
             "\xEF\xBB\xBF"
             "dwso.log('ran');");
        CHECK(vm->takeLog() == Lines{"ran"});
    });
}

TEST_CASE("A script cannot catch the end of its time") {
    onScriptThread([] {
        const auto vm = makeVm();
        int asked = 0;
        const VmError error = loadError(*vm, "try { for (;;) {} } finally { for (;;) {} }", stopAt(3, asked));
        CHECK(error.kind == VmError::Kind::TimeLimit);
        CHECK(asked == 3);
        checkWorks(*vm);
    });
}

TEST_CASE("A script does not begin when the check says stop before it") {
    onScriptThread([] {
        const auto vm = makeVm();
        int asked = 0;
        const VmError error = loadError(*vm, "dwso.log('ran');", stopAt(1, asked, VmError::Kind::Interrupted));
        CHECK(error.kind == VmError::Kind::Interrupted);
        CHECK(vm->takeLog().empty());
        checkWorks(*vm);
    });
}

TEST_CASE("A loop in a regular expression ends at the time limit") {
    onScriptThread([] {
        const auto vm = makeVm();
        int asked = 0;
        const VmError error = loadError(*vm, "/^(a+)+b/.test('a'.repeat(64));", stopAt(3, asked));
        CHECK(error.kind == VmError::Kind::TimeLimit);
        checkWorks(*vm);
    });
}

TEST_CASE("A loop in a toJSON of the object ends at the time limit") {
    onScriptThread([] {
        const auto vm = makeVm();
        const int callback = handler(*vm, "e => { e.toJSON = () => { for (;;) {} }; }");
        int asked = 0;
        const auto result = vm->call(callback, R"({"url":"u"})", stopAt(3, asked));
        REQUIRE_FALSE(result);
        CHECK(result.error().kind == VmError::Kind::TimeLimit);
        checkWorks(*vm);
    });
}

TEST_CASE("A loop in a promise callback ends at the time limit") {
    onScriptThread([] {
        const auto vm = makeVm();
        const int callback = handler(*vm, "e => { Promise.resolve().then(() => { for (;;) {} }); }");
        call(*vm, callback);
        int asked = 0;
        const auto run = vm->runJobs(stopAt(3, asked));
        REQUIRE_FALSE(run);
        CHECK(run.error().kind == VmError::Kind::TimeLimit);
        checkWorks(*vm);
    });
}

TEST_CASE("A loop around a promise executor that does not end is ended") {
    onScriptThread([] {
        const auto vm = makeVm();
        int asked = 0;
        const VmError error = loadError(*vm, "for (;;) new Promise(() => { for (;;) {} });", stopAt(3, asked));
        CHECK(error.kind == VmError::Kind::TimeLimit);
        checkWorks(*vm);
    });
}

TEST_CASE("A loop around a then that does not end is ended") {
    onScriptThread([] {
        const auto vm = makeVm();
        int asked = 0;
        const VmError error = loadError(*vm, "const t = { get then() { for (;;) {} } }; for (;;) Promise.resolve(t);",
                                        stopAt(3, asked));
        CHECK(error.kind == VmError::Kind::TimeLimit);
        checkWorks(*vm);
    });
}

TEST_CASE("The promise callbacks of an ended script do not run later") {
    onScriptThread([] {
        const auto vm = makeVm();
        int asked = 0;
        loadError(*vm,
                  "Promise.resolve().then(() => console.log('late'));"
                  "(async () => { await null; console.log('late'); })();"
                  "for (;;) {}",
                  stopAt(3, asked));
        CHECK(vm->runJobs(kNever));
        CHECK(vm->takeLog().empty());
    });
}

TEST_CASE("An array that grows without end exceeds the memory limit") {
    onScriptThread([] {
        const auto vm = makeVm({.memory_bytes = 32 * 1024 * 1024});
        const VmError error = loadError(*vm, "(() => { const kept = []; for (;;) kept.push(new Array(1000)); })();");
        CHECK(error.kind == VmError::Kind::MemoryLimit);
        CHECK(error.message == "exceeded the memory limit of 32 MiB");
        checkWorks(*vm);
    });
}

TEST_CASE("A script that keeps the memory full and loops in an async function ends with an error") {
    onScriptThread([] {
        const auto vm = makeVm({.memory_bytes = 32 * 1024 * 1024});
        const int callback = handler(*vm, "async e => { for (;;) {} }");
        loadError(*vm, "globalThis.kept = []; for (;;) kept.push(new Array(1000));");
        int asked = 0;
        const auto result = vm->call(callback, R"({"url":"u"})", stopAt(3, asked));
        CHECK_FALSE(result);
    });
}

TEST_CASE("A function that calls itself without end is an exception") {
    onScriptThread([] {
        const auto vm = makeVm();
        const VmError error = loadError(*vm, "function f() { f(); } f();");
        CHECK(error.kind == VmError::Kind::Exception);
        CHECK(error.message.contains("Maximum call stack size exceeded"));
        checkWorks(*vm);
    });
}

TEST_CASE("A script can catch the error of too deep a recursion") {
    onScriptThread([] {
        const auto vm = makeVm();
        load(*vm, "function f() { f(); } try { f(); } catch (e) { dwso.log(e.name); }");
        CHECK(vm->takeLog() == Lines{"RangeError"});
    });
}

TEST_CASE("Async functions that call themselves without end do not end the program") {
    onScriptThread([] {
        const auto vm = makeVm();
        load(*vm, "async function f() { f(); } f();");
        CHECK(vm->runJobs(kNever));
        checkWorks(*vm);
    });
}

TEST_CASE("A file that fails leaves no handler") {
    onScriptThread([] {
        const auto vm = makeVm();
        loadError(*vm, "dwso.on('completed', () => {}); throw new Error('after it');");
        const int callback = handler(*vm, "() => {}");
        CHECK(callback == 0);
        CHECK_FALSE(vm->call(callback + 1, "{}", kNever));
    });
}

TEST_CASE("Of an async handler, the changes before the first await count, and its rejection is reported") {
    onScriptThread([] {
        const auto vm = makeVm();
        const int callback = handler(*vm, R"(async e => {
            e.url = 'before';
            await null;
            e.url = 'after';
            dwso.log('went on');
            throw new Error('late');
        })");
        CHECK(call(*vm, callback).event_json == R"({"url":"before"})");
        CHECK(vm->takeLog().empty());
        const auto run = vm->runJobs(kNever);
        REQUIRE_FALSE(run);
        CHECK(run.error().kind == VmError::Kind::Exception);
        CHECK(run.error().message.starts_with("Error: late"));
        CHECK(vm->takeLog() == Lines{"went on"});
        CHECK(vm->runJobs(kNever));
    });
}

TEST_CASE("dwso.on in a handler registers nothing") {
    onScriptThread([] {
        const auto vm = makeVm();
        const int callback = handler(*vm, "() => { dwso.log(dwso.on('completed', () => {})); }");
        call(*vm, callback);
        CHECK(vm->takeLog() == Lines{"true"});
        CHECK_FALSE(vm->call(callback + 1, "{}", kNever));
        CHECK(load(*vm, "").empty());
    });
}

TEST_CASE("A script has no network, no timers, no other files and no modules") {
    onScriptThread([] {
        const auto vm = makeVm();
        load(*vm, R"(dwso.log([typeof fetch, typeof require, typeof setTimeout, typeof URL, typeof Deno].join());
                     import('x').then(() => dwso.log('imported'), () => dwso.log('refused'));)");
        CHECK(vm->runJobs(kNever));
        CHECK(vm->takeLog() == Lines{"undefined,undefined,undefined,undefined,undefined", "refused"});
    });
}

}  // namespace
}  // namespace dwso
