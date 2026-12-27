#ifndef DWSO_TESTS_SESSION_CONTROLLER_FIXTURE_H_
#define DWSO_TESTS_SESSION_CONTROLLER_FIXTURE_H_

#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/time.h"
#include "contract/event.h"
#include "engine/engine.h"
#include "engine/fake_attempts.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/queue_file.h"
#include "session/controller.h"
#include "support/temp_dir.h"

// A controller on an engine of its own, whose attempts end when a test says so.

namespace dwso::testing {

// Waits for what another thread does.
inline void until(const std::function<bool()>& condition) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!condition()) {
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// Holds a coroutine of the engine thread until it is opened. Used on that thread.
class Gate {
public:
    asio::awaitable<void> wait() {
        asio::steady_timer timer(co_await asio::this_coro::executor, asio::steady_timer::time_point::max());
        timer_ = &timer;
        co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
        timer_ = nullptr;
    }
    bool waiting() const { return timer_ != nullptr; }
    void open() {
        if (timer_) timer_->cancel();
    }

private:
    asio::steady_timer* timer_ = nullptr;
};

// The folders are `a`, the default one, and `b`. The test thread is the window thread.
struct ControllerFixture {
    ControllerFixture() : directory(resolveConfigDir({.override_dir = temp.path()}).value()) {
        config = defaultConfig(pathText(temp.path() / "downloads"));
        config.folders["a"] = {.name = "default", .save_path = pathText(temp.path() / "downloads")};
        config.folders["b"] = {.name = "other", .save_path = pathText(temp.path() / "other")};
        options.sink = [this](UiEvent event) {
            const std::scoped_lock lock(mutex);
            events.push_back(std::move(event));
        };
        options.select_folder = [this](std::string folder) {
            const std::scoped_lock lock(mutex);
            selected_folders.push_back(std::move(folder));
        };
        // Asked once for each snapshot that is built.
        options.now = [this] {
            ++builds;
            return now();
        };
        options.log = [this](LogLevel /*level*/, std::string message) {
            const std::scoped_lock lock(mutex);
            messages.push_back(std::move(message));
        };
    }

    // What `function` gives on the engine thread. It runs after what has been sent so far has begun.
    template <class F>
    auto onEngine(F function) {
        using T = std::invoke_result_t<F&, Downloads&>;
        const auto result = std::make_shared<std::promise<T>>();
        std::future<T> future = result->get_future();
        REQUIRE(engine->run([result, function = std::move(function)](Downloads& downloads) -> asio::awaitable<void> {
            result->set_value(function(downloads));
            co_return;
        }));
        REQUIRE(future.wait_for(std::chrono::seconds(20)) == std::future_status::ready);
        return future.get();
    }

    ~ControllerFixture() {
        controller.reset();
        // The calls hold timers of the engine, which have to go before it.
        if (engine) {
            onEngine([this](Downloads&) {
                attempts->calls.clear();
                return 0;
            });
        }
    }

    // Writes the files, starts the engine and connects the controller.
    void start(const std::vector<DownloadTask>& tasks = {}) {
        ConfigFile config_file(directory.configFile(), pathText(temp.path()));
        config_file.load();
        REQUIRE(config_file.replace(config));
        QueueFile queue_file(directory.queueFile());
        REQUIRE(queue_file.load());
        REQUIRE(queue_file.save(tasks));
        engine = Engine::start({.config_dir = directory,
                                .default_directory = pathText(temp.path()),
                                .stop_limit = std::chrono::milliseconds(100),
                                .attempts = attempts,
                                .hooks = hooks});
        controller = std::make_unique<Controller>(*engine, options);
    }

    std::vector<std::shared_ptr<const Snapshot>> snapshots() {
        const std::scoped_lock lock(mutex);
        std::vector<std::shared_ptr<const Snapshot>> found;
        for (const UiEvent& event : events) {
            if (const auto* changed = std::get_if<ui_event::SnapshotChanged>(&event)) {
                found.push_back(changed->snapshot);
            }
        }
        return found;
    }

    // Waits for a last snapshot that satisfies `condition`.
    std::shared_ptr<const Snapshot> awaitSnapshot(const std::function<bool(const Snapshot&)>& condition = {}) {
        std::shared_ptr<const Snapshot> last;
        until([&] {
            const auto all = snapshots();
            if (all.empty() || (condition && !condition(*all.back()))) return false;
            last = all.back();
            return true;
        });
        return last;
    }

    std::vector<std::string> selected() {
        const std::scoped_lock lock(mutex);
        return selected_folders;
    }

    std::vector<std::string> logged() {
        const std::scoped_lock lock(mutex);
        return messages;
    }

    size_t eventCount() {
        const std::scoped_lock lock(mutex);
        return events.size();
    }

    TempDir temp;
    ConfigDir directory;
    Config config;
    std::shared_ptr<FakeAttempts> attempts = std::make_shared<FakeAttempts>();
    std::shared_ptr<Hooks> hooks{};  // no scripts run without one
    ControllerOptions options{.config_dir = directory};

    std::mutex mutex;
    std::vector<UiEvent> events;
    std::vector<std::string> selected_folders;
    std::vector<std::string> messages;
    std::atomic<size_t> builds = 0;

    // In this order: the controller stops before the engine ends.
    std::unique_ptr<Engine> engine;
    std::unique_ptr<Controller> controller;
};

}  // namespace dwso::testing

#endif  // DWSO_TESTS_SESSION_CONTROLLER_FIXTURE_H_
