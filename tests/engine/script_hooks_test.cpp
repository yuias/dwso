#include "engine/script_hooks.h"

#include <algorithm>
#include <asio/awaitable.hpp>
#include <asio/bind_cancellation_slot.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/co_spawn.hpp>
#include <asio/io_context.hpp>
#include <asio/this_coro.hpp>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "script/events.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

using namespace std::chrono_literals;

// A test that hangs otherwise is ended by this, which no passing test comes near.
constexpr auto kDeadline = 20s;

template <class T>
asio::awaitable<T> withoutThrowing(asio::awaitable<T> operation) {
    // As the coroutine of a download, which is resumed after a cancellation.
    co_await asio::this_coro::throw_if_cancelled(false);
    co_return co_await std::move(operation);
}

// The test thread is the engine thread. The clock of the scripts stands still, so no script runs out of time.
struct Host {
    Host() = default;
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;
    // A script thread that is held could not be joined.
    ~Host() { release(); }

    void write(const char* name, std::string_view source) const {
        std::ofstream(temp.path() / name, std::ios::binary) << source;
    }

    void start(const std::function<void(ScriptOptions&)>& configure = {}) {
        ScriptOptions options{.directory = temp.path()};
        options.now = [this] {
            // The first two questions of a call come before its handler runs.
            if (counting && ++questions == 4) looping.release();
            return std::chrono::steady_clock::time_point();
        };
        options.log = [this](LogLevel, std::string message) {
            const bool holds = message.contains("hold");
            {
                const std::scoped_lock lock(mutex);
                lines.push_back(std::move(message));
            }
            // The script thread stays here until release().
            if (holds) {
                held.release();
                gate.wait();
            }
        };
        if (configure) configure(options);
        hooks = std::make_unique<ScriptHooks>(context.get_executor(), std::move(options));
    }

    void release() {
        if (!std::exchange(released, true)) gate.count_down();
    }

    size_t logged(const std::string& message) {
        const std::scoped_lock lock(mutex);
        return static_cast<size_t>(std::ranges::count(lines, message));
    }

    template <class T>
    std::shared_ptr<std::optional<T>> spawn(asio::awaitable<T> operation, asio::cancellation_signal* cancel = nullptr) {
        auto result = std::make_shared<std::optional<T>>();
        auto ended = [result](const std::exception_ptr& error, T value) {
            if (error) std::rethrow_exception(error);
            result->emplace(std::move(value));
        };
        if (cancel) {
            asio::co_spawn(context, withoutThrowing(std::move(operation)),
                           asio::bind_cancellation_slot(cancel->slot(), std::move(ended)));
        } else {
            asio::co_spawn(context, std::move(operation), std::move(ended));
        }
        return result;
    }

    void until(const std::function<bool()>& condition) {
        const auto deadline = std::chrono::steady_clock::now() + kDeadline;
        while (!condition()) {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            if (context.stopped()) context.restart();
            context.run_one_for(50ms);
        }
    }

    // Runs what is ready, and waits for nothing.
    void poll() {
        if (context.stopped()) context.restart();
        context.poll();
    }

    template <class T>
    T complete(asio::awaitable<T> operation) {
        const auto result = spawn(std::move(operation));
        until([&] { return result->has_value(); });
        return std::move(**result);
    }

    // Waits until everything that is queued on the script thread has run.
    void drain() {
        bool done = false;
        asio::co_spawn(context, hooks->drain(1h), [&done](const std::exception_ptr&) { done = true; });
        until([&] { return done; });
    }

    HookAnswer<BeforeRequestEvent> ask(std::string url) {
        auto answer = complete(hooks->beforeRequest({.url = std::move(url)}, {}));
        REQUIRE(answer);
        return std::move(*answer);
    }

    testing::TempDir temp;
    std::mutex mutex;
    std::vector<std::string> lines;
    std::latch gate{1};
    bool released = false;
    std::counting_semaphore<> held{0};
    std::atomic<bool> counting = false;  // the questions for the time
    int questions = 0;                   // of the script thread
    std::binary_semaphore looping{0};
    asio::io_context context;
    std::unique_ptr<ScriptHooks> hooks;
};

constexpr std::string_view kLoop =
        "dwso.on('beforeRequest', e => { e.headers['X'] = '1'; if (e.url === 'loop') for (;;) {} });"
        "dwso.on('completed', e => { e.newFilename = 'new'; });";

TEST_CASE("Two calls at once each get their own answer, on the engine thread") {
    Host host;
    host.write("a.js", "dwso.on('beforeRequest', e => { e.headers['X-Url'] = e.url; });");
    host.start();
    std::thread::id first_on;
    std::thread::id second_on;
    const auto on_thread = [&](std::string url, std::thread::id& on) -> asio::awaitable<std::string> {
        const auto answer = co_await host.hooks->beforeRequest({.url = std::move(url)}, {});
        on = std::this_thread::get_id();
        co_return answer->event.headers.at("X-Url");
    };

    const auto first = host.spawn(on_thread("first", first_on));
    const auto second = host.spawn(on_thread("second", second_on));
    host.until([&] { return first->has_value() && second->has_value(); });

    CHECK(**first == "first");
    CHECK(**second == "second");
    CHECK(first_on == std::this_thread::get_id());
    CHECK(second_on == std::this_thread::get_id());
}

TEST_CASE("A call that is cancelled while its handler loops returns nothing, and interrupt() then ends the loop") {
    Host host;
    host.write("a.js", kLoop);
    host.start();
    host.drain();
    host.counting = true;
    asio::cancellation_signal cancel;
    const auto call = host.spawn(host.hooks->beforeRequest({.url = "loop"}, {}), &cancel);
    host.poll();
    REQUIRE(host.looping.try_acquire_for(kDeadline));

    cancel.emit(asio::cancellation_type::terminal);
    host.until([&] { return call->has_value(); });
    CHECK_FALSE(**call);

    host.hooks->interrupt();
    const auto answer = host.ask("u");
    CHECK(answer.handlers == 0);
    CHECK(answer.event.headers.empty());
    const auto completed = host.complete(host.hooks->completed({.url = "u"}, {}));
    CHECK(completed.handlers == 0);
    CHECK_FALSE(completed.event.new_filename);
}

TEST_CASE("completed is waited for also after a cancellation") {
    Host host;
    host.write("a.js", "dwso.on('completed', e => { e.newFilename = 'new'; dwso.log('hold'); });");
    host.start();
    asio::cancellation_signal cancel;
    const auto call = host.spawn(host.hooks->completed({.url = "u"}, {}), &cancel);
    host.poll();
    REQUIRE(host.held.try_acquire_for(kDeadline));

    cancel.emit(asio::cancellation_type::terminal);
    host.poll();
    CHECK_FALSE(call->has_value());

    host.release();
    host.until([&] { return call->has_value(); });
    CHECK((*call)->event.new_filename == "new");
    CHECK((*call)->handlers == 1);
}

TEST_CASE("A call before a reload uses the old file, one after it the new one, and the reload names what failed") {
    Host host;
    host.write("a.js", "dwso.on('beforeRequest', e => { e.url += '1'; });");
    host.start();
    host.drain();
    host.write("a.js", "dwso.on('beforeRequest', e => { e.url += '2'; });");
    host.write("b.js", "dwso.on('nothing', () => {});");

    const auto before = host.spawn(host.hooks->beforeRequest({.url = "u"}, {}));
    const auto reload = host.spawn(host.hooks->reload());
    const auto after = host.spawn(host.hooks->beforeRequest({.url = "u"}, {}));
    host.until([&] { return before->has_value() && reload->has_value() && after->has_value(); });

    CHECK((**before)->event.url == "u1");
    CHECK((**after)->event.url == "u2");
    REQUIRE_FALSE(**reload);
    CHECK((*reload)->error().message == "1 script(s) failed to load: b.js: Invalid event name: nothing");
}

TEST_CASE("A reload that succeeds is logged") {
    Host host;
    host.start();

    CHECK(host.complete(host.hooks->reload()));

    CHECK(host.logged("Scripts reloaded successfully") == 1);
}

TEST_CASE("While the script thread is busy, at most one progress event of a download waits") {
    Host host;
    host.write("a.js", "dwso.on('progress', e => { dwso.log('hold ' + e.downloaded); });");
    host.start();
    const auto queued = std::make_shared<std::atomic<bool>>();
    host.hooks->progress({.url = "u", .downloaded = 1}, {}, queued);
    REQUIRE(host.held.try_acquire_for(kDeadline));

    host.hooks->progress({.url = "u", .downloaded = 2}, {}, queued);
    host.hooks->progress({.url = "u", .downloaded = 3}, {}, queued);
    host.release();
    host.drain();

    CHECK(host.logged("[Script] a.js: hold 1") == 1);
    CHECK(host.logged("[Script] a.js: hold 2") == 1);
    CHECK(host.logged("[Script] a.js: hold 3") == 0);
}

TEST_CASE("drain() ends when an error event that was queued before has run") {
    Host host;
    host.write("a.js", "dwso.on('error', e => { dwso.log(e.error); });");
    host.start();

    host.hooks->error({.url = "u", .error = "boom"}, {});
    host.drain();

    CHECK(host.logged("[Script] a.js: boom") == 1);
}

TEST_CASE("drain() ends at its limit while the script thread is busy") {
    Host host;
    host.write("a.js", "dwso.on('error', e => { dwso.log(e.error); });");
    host.start();
    host.hooks->error({.url = "u", .error = "hold"}, {});
    REQUIRE(host.held.try_acquire_for(kDeadline));
    host.hooks->error({.url = "u", .error = "later"}, {});

    bool done = false;
    asio::co_spawn(host.context, host.hooks->drain(1ms), [&done](const std::exception_ptr&) { done = true; });
    host.until([&] { return done; });

    CHECK(host.logged("[Script] a.js: later") == 0);
}

TEST_CASE("The hooks are destroyed while a script loops, and the call that waits is answered unchanged") {
    Host host;
    host.write("a.js", kLoop);
    host.start();
    host.drain();
    host.counting = true;
    const auto call = host.spawn(host.hooks->beforeRequest({.url = "loop"}, {}));
    host.poll();
    REQUIRE(host.looping.try_acquire_for(kDeadline));

    host.hooks.reset();
    host.until([&] { return call->has_value(); });

    REQUIRE(**call);
    CHECK((**call)->handlers == 0);
    CHECK((**call)->event.headers.empty());
}

TEST_CASE("Without a JavaScript machine every call is answered unchanged, and reload gives the reason") {
    Host host;
    host.write("a.js", kLoop);
    host.start([](ScriptOptions& options) { options.limits.memory_bytes = 1; });

    CHECK(host.ask("u").handlers == 0);
    const auto reload = host.complete(host.hooks->reload());

    REQUIRE_FALSE(reload);
    CHECK(reload.error().message == "cannot make a JavaScript machine");
    CHECK(host.logged("Cannot run scripts: cannot make a JavaScript machine") == 1);
}

}  // namespace
}  // namespace dwso
