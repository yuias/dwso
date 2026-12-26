#include <quickjs.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

namespace {

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::Equals;

using RuntimePtr = std::unique_ptr<JSRuntime, decltype(&JS_FreeRuntime)>;
using ContextPtr = std::unique_ptr<JSContext, decltype(&JS_FreeContext)>;

// Runs a script and returns its result as JSON, or "error: " and the exception that stopped it.
std::string run(JSContext* context, const std::string& source) {
    const auto text = [context](JSValue value) {
        const char* chars = JS_ToCString(context, value);
        const std::string result = chars != nullptr ? chars : "";
        JS_FreeCString(context, chars);
        JS_FreeValue(context, value);
        return result;
    };
    const JSValue result = JS_Eval(context, source.c_str(), source.size(), "test", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(result)) return "error: " + text(JS_GetException(context));
    const std::string json = text(JS_JSONStringify(context, result, JS_UNDEFINED, JS_UNDEFINED));
    JS_FreeValue(context, result);
    return json;
}

// QuickJS calls this from time to time while a script runs. A result other than 0 stops the script.
int pastDeadline(JSContext* /*context*/, void* deadline) {
    return std::chrono::steady_clock::now() > *static_cast<std::chrono::steady_clock::time_point*>(deadline) ? 1 : 0;
}

}  // namespace

TEST_CASE("QuickJS returns the result of a script") {
    const RuntimePtr runtime(JS_NewRuntime(), &JS_FreeRuntime);
    const ContextPtr context(JS_NewContext(runtime.get()), &JS_FreeContext);

    CHECK(run(context.get(), "({total: [1, 2, 3].reduce((a, b) => a + b), name: 'ファイル'})") ==
          R"({"total":6,"name":"ファイル"})");
}

TEST_CASE("QuickJS stops an endless loop and works afterwards") {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    const RuntimePtr runtime(JS_NewRuntime(), &JS_FreeRuntime);
    JS_SetInterruptHandler(runtime.get(), &pastDeadline, &deadline);
    const ContextPtr context(JS_NewContext(runtime.get()), &JS_FreeContext);

    // The script cannot catch the interruption.
    CHECK_THAT(run(context.get(), "try { while (true) {} } catch (e) { while (true) {} }"),
               ContainsSubstring("interrupted"));

    deadline = std::chrono::steady_clock::time_point::max();
    CHECK(run(context.get(), "1 + 1") == "2");
}

TEST_CASE("QuickJS stops a script at the memory limit and works afterwards") {
    constexpr std::size_t kMemoryLimit = 32 * 1024 * 1024;
    const RuntimePtr runtime(JS_NewRuntime(), &JS_FreeRuntime);
    JS_SetMemoryLimit(runtime.get(), kMemoryLimit);
    const ContextPtr context(JS_NewContext(runtime.get()), &JS_FreeContext);

    // QuickJS throws null instead of its "out of memory" error when the limit leaves no room to create that error.
    CHECK_THAT(run(context.get(), "(() => { const kept = []; while (true) kept.push(new Array(1000).fill(1)); })()"),
               ContainsSubstring("out of memory") || Equals("error: null"));

    CHECK(run(context.get(), "new Array(1000).fill(1).length") == "1000");
}
