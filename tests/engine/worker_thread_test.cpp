#include "engine/worker_thread.h"

#include <asio/bind_cancellation_slot.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/io_context.hpp>
#include <asio/post.hpp>
#include <asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <latch>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace dwso {
namespace {

using namespace std::chrono_literals;

// The test thread is the engine thread.
void run(asio::io_context& context) {
    context.run_for(10s);
    REQUIRE(context.stopped());
    context.restart();
}

TEST_CASE("A job runs on another thread and the coroutine resumes on the engine thread with its result") {
    asio::io_context context;
    WorkerThread worker;
    const std::thread::id engine = std::this_thread::get_id();
    std::optional<std::thread::id> ran_on;
    std::optional<std::thread::id> resumed_on;
    std::unique_ptr<int> result;
    bool done = false;

    asio::co_spawn(
            context,
            [&]() -> asio::awaitable<void> {
                // The job and its result can be of types that only move.
                result = co_await worker.run([&ran_on, value = std::make_unique<int>(7)]() mutable {
                    ran_on = std::this_thread::get_id();
                    return std::move(value);
                });
                resumed_on = std::this_thread::get_id();
                co_await worker.run([] {});
                done = std::this_thread::get_id() == engine;
            },
            asio::detached);
    // The job keeps the context from running out of work.
    run(context);

    REQUIRE(result);
    CHECK(*result == 7);
    CHECK(ran_on != engine);
    CHECK(resumed_on == engine);
    CHECK(done);
}

TEST_CASE("Jobs run one after the other in the order in which they were queued") {
    asio::io_context context;
    WorkerThread worker;
    std::vector<int> order;  // written on the worker, read after the last coroutine has resumed
    std::vector<int> resumed;

    for (int i = 0; i < 100; ++i) {
        asio::co_spawn(
                context,
                [&, i]() -> asio::awaitable<void> {
                    co_await worker.run([&order, i] { order.push_back(i); });
                    resumed.push_back(i);
                },
                asio::detached);
    }
    run(context);

    REQUIRE(order.size() == 100);
    for (int i = 0; i < 100; ++i) CHECK(order[static_cast<size_t>(i)] == i);
    CHECK(resumed == order);
}

TEST_CASE("Destruction finishes the queued jobs, and their coroutines resume afterwards") {
    asio::io_context context;
    std::optional<WorkerThread> worker{std::in_place};
    std::latch entered(1);
    std::latch release(1);
    int ran = 0;
    int resumed = 0;

    worker->post([&] {
        entered.count_down();
        release.wait();
    });
    for (int i = 0; i < 20; ++i) {
        asio::co_spawn(
                context,
                [&]() -> asio::awaitable<void> {
                    co_await worker->run([&] { ++ran; });
                    ++resumed;
                },
                asio::detached);
    }
    context.poll();
    entered.wait();
    CHECK(ran == 0);

    std::thread releaser([&] {
        std::this_thread::sleep_for(20ms);  // so that the destructor is likely to find the jobs queued
        release.count_down();
    });
    worker.reset();
    releaser.join();

    CHECK(ran == 20);
    CHECK(resumed == 0);
    run(context);
    CHECK(resumed == 20);
}

TEST_CASE("A waiting coroutine is destroyed with a context that does not run again") {
    const auto captured = std::make_shared<int>(0);
    bool resumed = false;
    {
        asio::io_context context;
        WorkerThread worker;
        asio::co_spawn(
                context,
                [&worker, &resumed, held = captured]() -> asio::awaitable<void> {
                    co_await worker.run([] {});
                    resumed = true;
                },
                asio::detached);
        context.poll_one();
        CHECK(captured.use_count() == 2);
    }
    CHECK(captured.use_count() == 1);
    CHECK_FALSE(resumed);
}

TEST_CASE("A cancellation does not end a job") {
    asio::io_context context;
    WorkerThread worker;
    asio::cancellation_signal cancel;
    std::latch release(1);
    std::optional<int> result;
    bool cancelled = false;

    asio::co_spawn(
            context,
            [&]() -> asio::awaitable<void> {
                co_await asio::this_coro::throw_if_cancelled(false);
                result = co_await worker.run([&] {
                    release.wait();
                    return 1;
                });
                cancelled = (co_await asio::this_coro::cancellation_state).cancelled() != asio::cancellation_type::none;
                // Also a job that is begun after the cancellation runs.
                result = co_await worker.run([] { return 2; });
            },
            asio::bind_cancellation_slot(cancel.slot(), asio::detached));
    asio::post(context, [&] {
        cancel.emit(asio::cancellation_type::terminal);
        release.count_down();
    });
    run(context);

    CHECK(cancelled);
    CHECK(result == 2);
}

}  // namespace
}  // namespace dwso
