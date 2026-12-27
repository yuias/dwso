// The server of the control pipe, with handlers that stand for a host, on an execution context of its own thread.

#include "platform/windows/pipe_server.h"

#include <windows.h>

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/co_spawn.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/use_awaitable.hpp>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <future>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "base/utf.h"
#include "base/uuid.h"
#include "model/message_json.h"
#include "model/messages.h"
#include "platform/windows/pipe_client.h"
#include "support/pipe_server.h"

namespace dwso {
namespace {

using namespace std::chrono_literals;

// For what a test waits for, which a loaded machine must not reach.
constexpr std::chrono::seconds kLong(20);
constexpr size_t kBigReply = 1024 * 1024;

const std::string kPing = R"({"type":"ping"})";
const std::string kPong = R"({"type":"pong","protocol":1,"pid":7,"version":"v"})";
const std::string kWait = R"({"type":"wait","id":"00000000-0000-0000-0000-000000000000"})";
const std::string kWaited = R"({"type":"waited","outcome":"completed","task":null})";
const std::string kShutdown = R"({"type":"shutdown"})";

void until(const std::function<bool()>& condition) {
    const auto deadline = std::chrono::steady_clock::now() + kLong;
    while (!condition()) {
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(1ms);
    }
}

// A served pipe. The handlers answer `ping` and `shutdown` at once, `wait` and `config_set` when the test releases
// them, `status` never, `get` with a reply of 1 MiB and `config_get` with the key as the value.
class Served {
public:
    Served() {
        auto claimed = claimPipe(name);
        REQUIRE(claimed);
        thread_ = std::thread([this] { context_->run(); });
        onServer([&] {
            server.emplace(context_->get_executor(), std::move(*claimed),
                           PipeHandlers{.answer = [this](Request request) { return answer(std::move(request)); },
                                        .answered = [this](const Request& request) { answered(request); },
                                        .log =
                                                [this](LogSeverity severity, std::string message) {
                                                    const std::scoped_lock lock(mutex_);
                                                    log_.emplace_back(severity, std::move(message));
                                                }});
        });
    }

    ~Served() { close(); }

    Served(const Served&) = delete;
    Served& operator=(const Served&) = delete;

    // Runs the function on the thread of the server.
    void onServer(const std::function<void()>& function) {
        std::promise<void> done;
        asio::post(*context_, [&] {
            function();
            done.set_value();
        });
        REQUIRE(done.get_future().wait_for(kLong) == std::future_status::ready);
    }

    asio::any_io_executor executor() { return context_->get_executor(); }

    // Destroys the server and then the context, with the coroutines that have not ended.
    void close() {
        if (!context_) return;
        onServer([this] { server.reset(); });
        context_->stop();
        thread_.join();
        work_.reset();  // the destructor of the context waits for all work
        gate_.reset();
        never_.reset();
        context_.reset();
    }

    // Lets the pending `wait`s and `config_set`s be answered, and those that come.
    void release() {
        onServer([this] {
            released_ = true;
            gate_->cancel();
        });
    }

    std::future<wil::unique_hfile> stop(std::chrono::milliseconds limit) {
        auto result = std::make_shared<std::promise<wil::unique_hfile>>();
        std::future<wil::unique_hfile> future = result->get_future();
        onServer([&] {
            asio::co_spawn(*context_, server->stop(limit),
                           [result](const std::exception_ptr& error, wil::unique_hfile held) {
                               if (error) std::rethrow_exception(error);
                               result->set_value(std::move(held));
                           });
        });
        return future;
    }

    bool logged(LogSeverity severity, std::string_view part) {
        const std::scoped_lock lock(mutex_);
        return std::ranges::any_of(
                log_, [&](const auto& line) { return line.first == severity && line.second.contains(part); });
    }

    bool logContains(std::string_view part) {
        const std::scoped_lock lock(mutex_);
        return std::ranges::any_of(log_, [&](const auto& line) { return line.second.contains(part); });
    }

    size_t count(std::string_view part) {
        const std::scoped_lock lock(mutex_);
        return static_cast<size_t>(
                std::ranges::count_if(log_, [&](const auto& line) { return line.second.contains(part); }));
    }

    const std::string name = testing::testPipeName();
    std::optional<PipeServer> server;  // used on the thread of the server
    std::atomic<int> asked = 0;        // requests given to `answer`
    std::atomic<int> replied = 0;      // calls of `answered`
    std::atomic<int> waiting = 0;      // `wait`s that have begun
    std::atomic<int> cancelled = 0;    // `wait`s that ended without their release
    std::atomic<int> carried_out = 0;  // `config_set`s that were released
    std::function<void(const Request&)> on_answered;

private:
    asio::awaitable<Response> answer(Request request) {
        ++asked;
        if (std::holds_alternative<request::Ping>(request)) co_return response::Pong{.pid = 7, .version = "v"};
        if (std::holds_alternative<request::Shutdown>(request)) co_return response::Ok{.message = "bye"};
        if (std::holds_alternative<request::Get>(request)) {
            co_return response::Value{.value = std::string(kBigReply, 'a')};
        }
        if (const auto* get = std::get_if<request::ConfigGet>(&request)) co_return response::Value{.value = get->key};
        if (std::holds_alternative<request::Status>(request)) {
            co_await never_->async_wait(asio::use_awaitable);
        }
        if (std::holds_alternative<request::Wait>(request)) {
            struct Guard {
                Served& served;
                ~Guard() {
                    if (!served.released_) ++served.cancelled;
                }
            };
            const Guard guard{*this};
            ++waiting;
            // A cancellation ends the coroutine at the next wait, as that of a host.
            while (!released_) co_await gate_->async_wait(asio::as_tuple(asio::use_awaitable));
            co_return response::Waited{};
        }
        if (std::holds_alternative<request::ConfigSet>(request)) {
            while (!released_) co_await gate_->async_wait(asio::as_tuple(asio::use_awaitable));
            ++carried_out;
            co_return response::Ok{.message = "set"};
        }
        co_return response::Error{.code = ErrorCode::Unsupported, .message = "not handled by the test"};
    }

    void answered(const Request& request) {
        if (on_answered) on_answered(request);
        ++replied;
    }

    std::mutex mutex_;
    std::vector<std::pair<LogSeverity, std::string>> log_;
    std::atomic<bool> released_ = false;
    std::unique_ptr<asio::io_context> context_ = std::make_unique<asio::io_context>(1);
    std::unique_ptr<asio::steady_timer> gate_ =
            std::make_unique<asio::steady_timer>(*context_, asio::steady_timer::time_point::max());
    std::unique_ptr<asio::steady_timer> never_ =
            std::make_unique<asio::steady_timer>(*context_, asio::steady_timer::time_point::max());
    asio::executor_work_guard<asio::io_context::executor_type> work_ = asio::make_work_guard(*context_);
    std::thread thread_;
};

// A client that writes bytes and reads lines, so that it can send what sendRequest cannot.
class Client {
public:
    explicit Client(const std::string& name) {
        const std::u16string wide = toUtf16(name);
        const std::wstring pipe_name(wide.begin(), wide.end());
        until([&] {
            pipe_.reset(CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OVERLAPPED, nullptr));
            if (pipe_) return true;
            REQUIRE(GetLastError() == ERROR_PIPE_BUSY);
            return false;
        });
        REQUIRE(event_.try_create(wil::EventOptions::ManualReset, nullptr));
    }

    // False when the server no longer takes the data.
    bool write(std::string_view data) {
        while (!data.empty()) {
            DWORD count = 0;
            const bool written = transfer(
                    [&](OVERLAPPED* overlapped) {
                        return WriteFile(pipe_.get(), data.data(), static_cast<DWORD>(data.size()), nullptr,
                                         overlapped);
                    },
                    count);
            if (!written) return false;
            data.remove_prefix(count);
        }
        return true;
    }

    bool send(const std::string& line) { return write(line + "\n"); }

    // The next line without its line feed. Nothing when the server has closed.
    std::optional<std::string> readLine() {
        size_t end = read_.find('\n');
        while (end == std::string::npos) {
            std::array<char, 16384> bytes{};
            DWORD count = 0;
            const bool read = transfer(
                    [&](OVERLAPPED* overlapped) {
                        return ReadFile(pipe_.get(), bytes.data(), static_cast<DWORD>(bytes.size()), nullptr,
                                        overlapped);
                    },
                    count);
            if (!read) return std::nullopt;
            read_.append(bytes.data(), count);
            end = read_.find('\n');
        }
        std::string line = read_.substr(0, end);
        read_.erase(0, end + 1);
        return line;
    }

    std::string ask(const std::string& line) {
        REQUIRE(send(line));
        return readLine().value_or("closed");
    }

    void close() { pipe_.reset(); }

private:
    // False when the pipe is closed. A server that does not answer fails the test.
    template <class Start>
    bool transfer(Start start, DWORD& count) {
        OVERLAPPED overlapped{};
        overlapped.hEvent = event_.get();
        if (!start(&overlapped) && GetLastError() != ERROR_IO_PENDING) return false;
        const auto limit = static_cast<DWORD>(std::chrono::milliseconds(kLong).count());
        if (GetOverlappedResultEx(pipe_.get(), &overlapped, &count, limit, FALSE)) return true;
        const DWORD error = GetLastError();
        if (error == WAIT_TIMEOUT) {
            CancelIoEx(pipe_.get(), &overlapped);
            GetOverlappedResult(pipe_.get(), &overlapped, &count, TRUE);
            FAIL("the server did not answer in time");
        }
        return false;
    }

    wil::unique_hfile pipe_;
    wil::unique_event_nothrow event_;
    std::string read_;
};

wil::unique_hfile takeName(const std::string& name) {
    const std::u16string wide = toUtf16(name);
    wil::unique_hfile instance(CreateNamedPipeW(std::wstring(wide.begin(), wide.end()).c_str(), PIPE_ACCESS_DUPLEX,
                                                PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, nullptr));
    REQUIRE(instance);
    return instance;
}

// The probe of a holder that does not answer, without the wait for it.
DaemonProbe noAnswer(std::string_view /*name*/) { return {.kind = DaemonProbe::Kind::Unreachable}; }

TEST_CASE("Each line is a request that is answered with one line, and then answered is called") {
    Served served;
    Client client(served.name);

    CHECK(client.ask(kPing) == kPong);
    CHECK(client.ask(kShutdown) == R"({"type":"ok","message":"bye"})");
    until([&] { return served.replied == 2; });
    CHECK(client.ask(kPing) == kPong);
}

TEST_CASE("A request that the client of dwso sends is answered") {
    Served served;

    const auto pong = sendRequest(served.name, request::Ping{}, kLong);
    const auto unsupported = sendRequest(served.name, request::PauseAll{}, kLong);

    REQUIRE(pong);
    CHECK(*pong == Response(response::Pong{.pid = 7, .version = "v"}));
    REQUIRE(unsupported);
    CHECK(*unsupported ==
          Response(response::Error{.code = ErrorCode::Unsupported, .message = "not handled by the test"}));
}

TEST_CASE("The reply is written before answered is called") {
    Served served;
    std::latch read{1};
    served.on_answered = [&](const Request&) { read.wait(); };
    Client client(served.name);

    CHECK(client.ask(kShutdown) == R"({"type":"ok","message":"bye"})");
    CHECK(served.replied == 0);

    read.count_down();
    until([&] { return served.replied == 1; });
}

TEST_CASE("A blank line is ignored") {
    Served served;
    Client client(served.name);

    CHECK(client.ask("\n  \r\n\t\n" + kPing) == kPong);
    CHECK(client.ask(kPing) == kPong);
    CHECK(served.asked == 2);
}

TEST_CASE("A line that is no request is refused without its text, and the connection stays usable") {
    Served served;
    Client client(served.name);

    // The second has no URL, the third a list that may not be null.
    for (const std::string& line : {std::string("not json secret"),
                                    std::string(R"({"type":"add","headers":[{"name":"Cookie","value":"secret"}]})"),
                                    std::string(R"({"type":"list","statuses":null})")}) {
        const std::string reply = client.ask(line);
        CHECK(reply.starts_with(R"({"type":"error","code":"invalid_input","message":"invalid request: )"));
        CHECK_FALSE(reply.contains("secret"));
    }
    CHECK(client.ask(kPing) == kPong);
    CHECK_FALSE(served.logContains("secret"));
    CHECK(served.asked == 1);
    until([&] { return served.replied == 1; });
}

TEST_CASE("A line of 65536 bytes is served") {
    Served served;
    Client client(served.name);

    CHECK(client.ask(kPing + std::string(65536 - kPing.size(), ' ')) == kPong);
}

TEST_CASE("More than 65536 bytes without a line feed close the connection without a reply") {
    Served served;
    Client client(served.name);

    // The write can fail, because the server may close while it goes on.
    client.send(kPing + std::string(65537 - kPing.size(), ' '));

    CHECK_FALSE(client.readLine());
    CHECK(served.logged(LogSeverity::Warn, "exceeds 65536 bytes"));
    CHECK(served.asked == 0);
    Client next(served.name);
    CHECK(next.ask(kPing) == kPong);
}

TEST_CASE("Ill-formed UTF-8 in a request becomes U+FFFD") {
    Served served;
    Client client(served.name);

    CHECK(client.ask("{\"type\":\"config_get\",\"key\":\"a\xff\"}") ==
          "{\"type\":\"value\",\"value\":\"a\xef\xbf\xbd\"}");
}

TEST_CASE("A client that closes between its requests ends its connection") {
    Served served;
    Client client(served.name);
    CHECK(client.ask(kPing) == kPong);

    client.close();

    until([&] { return served.count("client disconnected") == 1; });
    CHECK_FALSE(served.logged(LogSeverity::Warn, ""));
}

TEST_CASE("A line without a line feed at the end of the input is ignored") {
    Served served;
    Client client(served.name);
    REQUIRE(client.write(kPing));

    client.close();

    until([&] { return served.count("client disconnected") == 1; });
    CHECK(served.asked == 0);
}

TEST_CASE("A client that closes during a wait cancels it, and nothing is answered") {
    Served served;
    Client client(served.name);
    REQUIRE(client.send(kWait));
    until([&] { return served.waiting == 1; });

    client.close();

    until([&] { return served.cancelled == 1; });
    until([&] { return served.count("client disconnected") == 1; });
    CHECK(served.replied == 0);
}

TEST_CASE("A request of a client that closes meanwhile is carried out, and answered is called") {
    Served served;
    Client client(served.name);
    REQUIRE(client.send(R"({"type":"config_set","key":"k","value":"v"})"));
    until([&] { return served.asked == 1; });

    client.close();
    served.release();

    until([&] { return served.replied == 1; });
    CHECK(served.carried_out == 1);
    CHECK(served.logged(LogSeverity::Warn, "failed to write control response"));
}

TEST_CASE("A request that is sent behind a wait is answered after it") {
    // With the wait in one write, or while the server watches for the end of the input.
    const bool together = GENERATE(true, false);
    Served served;
    Client client(served.name);
    if (together) {
        REQUIRE(client.write(kWait + "\n" + kPing + "\n"));
        until([&] { return served.waiting == 1; });
    } else {
        REQUIRE(client.send(kWait));
        until([&] { return served.waiting == 1; });
        REQUIRE(client.send(kPing));
    }

    served.release();

    CHECK(client.readLine() == kWaited);
    CHECK(client.readLine() == kPong);
    CHECK(served.cancelled == 0);
}

TEST_CASE("Two clients at once, one of them in a wait, are both served") {
    Served served;
    Client waiting(served.name);
    REQUIRE(waiting.send(kWait));
    until([&] { return served.waiting == 1; });

    Client other(served.name);
    CHECK(other.ask(kPing) == kPong);

    served.release();
    CHECK(waiting.readLine() == kWaited);
}

TEST_CASE("A silent client and one that does not read a reply of 1 MiB hold up no other") {
    Served served;
    const Client silent(served.name);
    Client full(served.name);
    REQUIRE(full.send(R"({"type":"get","id":"00000000-0000-0000-0000-000000000000"})"));
    until([&] { return served.asked == 1; });

    Client third(served.name);
    CHECK(third.ask(kPing) == kPong);

    CHECK(served.replied <= 1);  // that of the third; the big reply is still being written
    const auto reply = full.readLine();
    REQUIRE(reply);
    CHECK(reply->size() > kBigReply);
}

TEST_CASE("The reply to a shutdown arrives although the server stops at once") {
    Served served;
    std::optional<std::future<wil::unique_hfile>> stopped;
    auto held = std::make_shared<std::promise<void>>();
    std::future<void> done = held->get_future();
    served.on_answered = [&](const Request&) {
        // On the thread of the server.
        asio::co_spawn(served.executor(), served.server->stop(3s),
                       [held](const std::exception_ptr& error, const wil::unique_hfile& /*name*/) {
                           if (error) std::rethrow_exception(error);
                           held->set_value();
                       });
    };
    Client client(served.name);
    REQUIRE(client.send(kShutdown));
    REQUIRE(done.wait_for(kLong) == std::future_status::ready);
    served.close();

    CHECK(client.readLine() == R"({"type":"ok","message":"bye"})");
    CHECK_FALSE(client.readLine());
}

TEST_CASE("A stop ends the connections that wait at once, and the others may finish their reply") {
    Served served;
    Client idle(served.name);
    CHECK(idle.ask(kPing) == kPong);
    Client watched(served.name);
    REQUIRE(watched.send(kWait));
    Client queued(served.name);
    REQUIRE(queued.write(kWait + "\n" + kPing + "\n"));
    Client working(served.name);
    REQUIRE(working.send(R"({"type":"config_set","key":"k","value":"v"})"));
    until([&] { return served.waiting == 2 && served.asked == 4; });

    // A limit that the test does not reach.
    std::future<wil::unique_hfile> stopped = served.stop(1h);

    CHECK_FALSE(idle.readLine());
    CHECK_FALSE(watched.readLine());
    CHECK_FALSE(queued.readLine());
    until([&] { return served.cancelled == 2; });
    CHECK(stopped.wait_for(0s) != std::future_status::ready);

    served.release();

    CHECK(working.readLine() == R"({"type":"ok","message":"set"})");
    CHECK_FALSE(working.readLine());
    REQUIRE(stopped.wait_for(kLong) == std::future_status::ready);
    CHECK(served.replied == 2);
}

TEST_CASE("A stop closes at its limit a connection whose answer never comes") {
    Served served;
    Client unanswered(served.name);
    REQUIRE(unanswered.send(R"({"type":"status"})"));
    until([&] { return served.asked == 1; });

    std::future<wil::unique_hfile> stopped = served.stop(50ms);

    REQUIRE(stopped.wait_for(kLong) == std::future_status::ready);
    CHECK_FALSE(unanswered.readLine());
}

TEST_CASE("After a stop the name stays taken until the returned handle is closed") {
    Served served;
    std::future<wil::unique_hfile> stopped = served.stop(1s);
    REQUIRE(stopped.wait_for(kLong) == std::future_status::ready);
    wil::unique_hfile name = stopped.get();
    REQUIRE(name);
    served.close();

    const auto claimed = claimPipe(served.name, noAnswer);
    REQUIRE_FALSE(claimed);
    CHECK(claimed.error().kind == ClaimError::Kind::AlreadyRunning);
    CHECK_FALSE(claimed.error().pid);
    // The name is there, and nothing answers.
    const auto reply = sendRequest(served.name, request::Ping{}, 100ms);
    REQUIRE_FALSE(reply);
    CHECK(reply.error().kind == PipeErrorKind::Other);

    name.reset();
    CHECK(claimPipe(served.name));
}

TEST_CASE("A second claim is refused with the pid of the process that serves") {
    Served served;

    const auto claimed = claimPipe(served.name);

    REQUIRE_FALSE(claimed);
    CHECK(claimed.error().kind == ClaimError::Kind::AlreadyRunning);
    CHECK(claimed.error().pid == 7);
}

TEST_CASE("A claim of a name whose holder does not answer is refused without a pid") {
    const std::string name = testing::testPipeName();
    const auto holder = takeName(name);
    int probes = 0;

    const auto claimed = claimPipe(name, [&](std::string_view asked) {
        CHECK(asked == name);
        ++probes;
        return noAnswer(asked);
    });

    REQUIRE_FALSE(claimed);
    CHECK(claimed.error().kind == ClaimError::Kind::AlreadyRunning);
    CHECK_FALSE(claimed.error().pid);
    CHECK(probes == 1);  // the second try asks nobody
}

TEST_CASE("A claim of an invalid name is refused") {
    const auto claimed = claimPipe("not-a-pipe-name");

    REQUIRE_FALSE(claimed);
    CHECK(claimed.error().kind == ClaimError::Kind::InvalidName);
    CHECK(claimed.error().message.starts_with(R"(must start with \\.\pipe\)"));
}

}  // namespace
}  // namespace dwso
