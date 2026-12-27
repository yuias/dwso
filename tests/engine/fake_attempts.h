#ifndef DWSO_TESTS_ENGINE_FAKE_ATTEMPTS_H_
#define DWSO_TESTS_ENGINE_FAKE_ATTEMPTS_H_

#include <algorithm>
#include <asio/any_io_executor.hpp>
#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/co_spawn.hpp>
#include <asio/io_context.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <exception>
#include <expected>
#include <filesystem>
#include <functional>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/fake_hooks.h"
#include "engine/store.h"
#include "model/config.h"
#include "model/task.h"
#include "support/temp_dir.h"

// Downloads without any transfer: an attempt ends when the test says so.

namespace dwso::testing {

class FakeAttempts : public Attempts {
public:
    struct Call {
        Uuid id;
        TaskAccess* access;
        asio::steady_timer wake;  // never expires; cancelled when there is something to see
        std::optional<AttemptResult> result = std::nullopt;
        bool raise = false;
        bool over = false;
    };

    asio::awaitable<AttemptResult> run(Uuid id, TaskAccess& access) override {
        const auto call = std::make_shared<Call>(Call{
                .id = id,
                .access = &access,
                .wake = asio::steady_timer(co_await asio::this_coro::executor, asio::steady_timer::time_point::max())});
        calls.push_back(call);
        while (!call->result && !call->raise && (stubborn || !access.stopping(id))) {
            co_await call->wake.async_wait(asio::as_tuple(asio::use_awaitable));
        }
        call->over = true;
        if (call->raise) throw std::runtime_error("the attempt fails with an exception");
        co_return call->result.value_or(AttemptResult{});
    }

    // The attempt of this task that has not returned, or null.
    Call* running(Uuid id) const {
        for (const auto& call : calls) {
            if (call->id == id && !call->over) return call.get();
        }
        return nullptr;
    }

    size_t count(Uuid id) const {
        return static_cast<size_t>(std::ranges::count_if(calls, [&](const auto& call) { return call->id == id; }));
    }

    std::vector<std::shared_ptr<Call>> calls;
    bool stubborn = false;  // attempts do not end for a stop
};

inline DownloadTask makeTask(std::string url = "http://host.test/file.bin", std::string folder = "a",
                             DownloadStatus status = DownloadStatus::Pending) {
    static int number = 0;  // tasks made later are later in the line
    return {.id = Uuid::random(),
            .url = std::move(url),
            .filename = "file.bin",
            .folder_id = std::move(folder),
            .status = status,
            .created_at = Timestamp{std::chrono::seconds(1'700'000'000 + ++number)}};
}

// `a` is the folder of name `default`, `b` that of name `other`, which has a directory of its own.
inline Config testConfig(const std::filesystem::path& downloads) {
    Config config = defaultConfig(pathText(downloads));
    config.folders["a"] = {.name = "default", .save_path = pathText(downloads)};
    config.folders["b"] = {.name = "other", .save_path = pathText(downloads / "other")};
    return config;
}

struct FixtureOptions {
    uint32_t attempts = 1;
    uint32_t total = 3;
    std::chrono::milliseconds second{3'600'000};  // so long that a delay does not pass
    std::chrono::milliseconds claim_wait{10'000};
    bool auto_start = false;
    std::vector<DownloadTask> tasks{};
    std::function<void(Config&)> configure{};
    bool scripts = false;       // the downloads ask `hooks`
    bool folders_known = true;  // false: the configuration stands in for a file that did not load
};

// An event, and what was true when it was sent.
struct Seen {
    DownloadEvent event;
    std::optional<DownloadTask> record;    // of the queue
    std::optional<DownloadTask> finished;  // of History
    RunState state = RunState::Idle;
};

// The test thread is the engine thread.
struct Fixture {
    explicit Fixture(FixtureOptions options = {}) : directory(resolveConfigDir({.override_dir = temp.path()}).value()) {
        context = std::make_unique<asio::io_context>();
        store = std::make_unique<Store>(directory, pathText(temp.path()),
                                        [this](std::span<const DownloadTask> tasks) { written(tasks); });
        complete(store->load());

        Config wanted = testConfig(temp.path() / "downloads");
        wanted.download.max_concurrent = options.total;
        if (options.configure) options.configure(wanted);
        auto saved = complete(store->updateConfig([wanted](Config& config) -> std::expected<void, ConfigError> {
            config = wanted;
            return {};
        }));
        REQUIRE(saved);

        DownloadsSettings settings{.attempts = options.attempts,
                                   .claim_wait = options.claim_wait,
                                   .second = options.second,
                                   .auto_start = options.auto_start,
                                   .folders_known = options.folders_known,
                                   .now = [this] { return clock; },
                                   .log = [this](LogLevel, std::string message) { messages.push_back(message); },
                                   .hooks = options.scripts ? &hooks : nullptr};
        downloads = std::make_unique<Downloads>(context->get_executor(), std::move(settings), std::move(*saved),
                                                std::move(options.tasks), *store, attempts);
        subscription = downloads->subscribe([this](const DownloadEvent& event) {
            Seen seen{.event = event,
                      .record = copy(downloads->task(event.id)),
                      .finished = copy(downloads->historyTask(event.id)),
                      .state = downloads->runState(event.id)};
            events.push_back(std::move(seen));
            if (on_event) on_event(events.back().event);
        });
    }

    ~Fixture() {
        // A write that is held back would keep the store from ending.
        openGate();
    }

    static std::optional<DownloadTask> copy(const DownloadTask* task) {
        return task ? std::optional(*task) : std::nullopt;
    }

    // Runs the engine until the condition holds.
    void until(const std::function<bool()>& condition) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!condition()) {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            if (context->stopped()) context->restart();
            context->run_one_for(std::chrono::milliseconds(50));
        }
    }

    // Runs what is ready, and waits for nothing.
    void poll() {
        if (context->stopped()) context->restart();
        context->poll();
    }

    // Until the store has done every write that was asked of it.
    void flush() {
        // Twice, because a write that waits for a running one is handed to the store only when the engine has seen the
        // result of that one.
        for (int round = 0; round < 2; ++round) {
            poll();
            const auto refused = complete(store->updateConfig(
                    [](Config&) -> std::expected<void, ConfigError> { return std::unexpected(ConfigError{}); }));
            REQUIRE_FALSE(refused.has_value());
            poll();
        }
    }

    // Starts an operation; the result is there when it has ended.
    template <class T>
    std::shared_ptr<std::optional<T>> spawn(asio::awaitable<T> operation) {
        auto result = std::make_shared<std::optional<T>>();
        asio::co_spawn(*context, std::move(operation), [result](const std::exception_ptr& error, T value) {
            if (error) std::rethrow_exception(error);
            result->emplace(std::move(value));
        });
        return result;
    }

    template <class T>
    T complete(asio::awaitable<T> operation) {
        const auto result = spawn(std::move(operation));
        until([&] { return result->has_value(); });
        return std::move(**result);
    }

    void complete(asio::awaitable<void> operation) {
        const auto done = std::make_shared<bool>(false);
        asio::co_spawn(*context, std::move(operation), [done](const std::exception_ptr& error) {
            if (error) std::rethrow_exception(error);
            *done = true;
        });
        until([&] { return *done; });
    }

    // A new task through `add`.
    Uuid add(std::string url = "http://host.test/file.bin", std::string folder = "a") {
        const auto added = complete(downloads->add({.urls = {std::move(url)}, .folder_id = std::move(folder)}));
        REQUIRE(added);
        return added->added.at(0).id;
    }

    StartOutcome start(Uuid id) {
        const auto started = complete(downloads->start(id));
        REQUIRE(started);
        return *started;
    }

    void pause(Uuid id) { REQUIRE(complete(downloads->pause(id))); }

    std::optional<DownloadTask> remove(Uuid id) {
        auto removed = complete(downloads->remove({id}));
        REQUIRE(removed.at(0));
        return std::move(*removed.at(0));
    }

    // Waits for the attempt of the task, and ends it.
    void finish(Uuid id, AttemptResult result) {
        // One that has its result already has only not returned yet.
        until([&] { return attempts.running(id) != nullptr && !attempts.running(id)->result; });
        end(id, std::move(result));
    }

    // Ends the running attempt of the task, without running the engine.
    void end(Uuid id, AttemptResult result) {
        FakeAttempts::Call* call = attempts.running(id);
        REQUIRE(call);
        call->result = std::move(result);
        call->wake.cancel();
    }

    // Runs the command and gives the running attempt of the task its result in one step, so that the run finds both.
    template <class T>
    T endWith(Uuid id, AttemptResult result, asio::awaitable<T> command) {
        const auto done = std::make_shared<std::optional<T>>();
        asio::post(*context, [this, id, done, outcome = std::move(result), operation = std::move(command)]() mutable {
            // On the thread of the context, this runs the command up to its first wait.
            asio::co_spawn(*context, std::move(operation), [done](const std::exception_ptr& error, T value) {
                if (error) std::rethrow_exception(error);
                done->emplace(std::move(value));
            });
            end(id, std::move(outcome));
        });
        until([&] { return done->has_value(); });
        return std::move(**done);
    }

    void succeed(Uuid id) {
        finish(id, {.complete = true});
        until([&] { return downloads->historyTask(id) != nullptr && downloads->runState(id) == RunState::Idle; });
    }

    DownloadTask task(Uuid id) const {
        const DownloadTask* found = downloads->task(id);
        REQUIRE(found);
        return *found;
    }

    bool waits(Uuid id) const { return downloads->runState(id) == RunState::Active && attempts.running(id) == nullptr; }

    size_t countEvents(DownloadEvent::Kind kind, Uuid id) const {
        return static_cast<size_t>(std::ranges::count_if(
                events, [&](const Seen& seen) { return seen.event.kind == kind && seen.event.id == id; }));
    }

    const Seen& lastEvent(DownloadEvent::Kind kind, Uuid id) const {
        for (auto it = events.rbegin(); it != events.rend(); ++it) {
            if (it->event.kind == kind && it->event.id == id) return *it;
        }
        FAIL("there was no such event");
        return events.front();
    }

    // What was written last to queue.json.
    std::vector<DownloadTask> lastWrite() {
        const std::scoped_lock lock(writes_mutex);
        return writes.empty() ? std::vector<DownloadTask>{} : writes.back();
    }

    std::optional<DownloadTask> saved(Uuid id) {
        for (DownloadTask& each : lastWrite()) {
            if (each.id == id) return std::move(each);
        }
        return std::nullopt;
    }

    size_t writeCount() {
        const std::scoped_lock lock(writes_mutex);
        return writes.size();
    }

    // Holds back the next write of the queue that does not have this task, until openGate().
    void closeGate(Uuid id) {
        const std::scoped_lock lock(writes_mutex);
        gated = id;
    }

    void openGate() {
        if (!gate_opened) {
            gate_opened = true;
            gate.count_down();
        }
    }

    // On the Store thread.
    void written(std::span<const DownloadTask> tasks) {
        bool hold = false;
        {
            const std::scoped_lock lock(writes_mutex);
            writes.emplace_back(tasks.begin(), tasks.end());
            if (gated && !std::ranges::contains(tasks, *gated, &DownloadTask::id)) {
                if (on_gated) on_gated();
                gated.reset();
                hold = true;
            }
        }
        if (hold) gate.wait();
    }

    TempDir temp;
    ConfigDir directory;
    std::chrono::steady_clock::time_point clock = std::chrono::steady_clock::time_point{std::chrono::hours(1)};
    std::vector<std::string> messages;
    std::vector<Seen> events;
    std::function<void(const DownloadEvent&)> on_event;

    std::mutex writes_mutex;
    std::vector<std::vector<DownloadTask>> writes;
    std::optional<Uuid> gated;
    std::function<void()> on_gated;
    std::latch gate{1};
    bool gate_opened = false;

    // In this order: the downloads go first, then the store, which has to end before the context.
    std::unique_ptr<asio::io_context> context;
    std::unique_ptr<Store> store;
    FakeAttempts attempts;
    FakeHooks hooks;
    std::unique_ptr<Downloads> downloads;
    Subscription subscription;
};

}  // namespace dwso::testing

#endif  // DWSO_TESTS_ENGINE_FAKE_ATTEMPTS_H_
