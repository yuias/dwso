#include "platform/windows/pipe_client.h"

#include <windows.h>

#include <wil/resource.h>

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "base/utf.h"
#include "model/message_json.h"
#include "model/messages.h"
#include "support/pipe_server.h"

namespace dwso {
namespace {

using std::chrono::milliseconds;
using testing::PipeServer;
using testing::testPipeName;
using Connection = PipeServer::Connection;

constexpr size_t kLimit = 16 * 1024 * 1024;
// For the calls that do not test the time limit, which a loaded machine must not reach.
constexpr milliseconds kLong(30'000);
constexpr milliseconds kShort(200);

const std::string kPong = R"({"type":"pong","protocol":1,"pid":7,"version":"v"})";
const Response kPongResponse = response::Pong{.pid = 7, .version = "v"};

// A server that reads the request and then runs `reply`.
template <class Reply>
auto after(Reply reply) {
    return [reply](Connection& connection) {
        if (connection.readLine()) reply(connection);
    };
}

auto replying(std::string line) {
    return after([line = std::move(line)](Connection& connection) {
        connection.write(line + "\n");
        connection.waitForClose();
    });
}

void checkFailure(const std::expected<Response, PipeError>& result, std::string_view message,
                  PipeErrorKind kind = PipeErrorKind::Other) {
    REQUIRE_FALSE(result);
    CHECK(result.error().message == message);
    CHECK(result.error().kind == kind);
}

// Takes the only instance of a server, so that the next client finds the pipe busy.
wil::unique_hfile occupy(std::string_view name) {
    const std::u16string wide = toUtf16(name);
    wil::unique_hfile client(CreateFileW(std::wstring(wide.begin(), wide.end()).c_str(), GENERIC_READ | GENERIC_WRITE,
                                         0, nullptr, OPEN_EXISTING, 0, nullptr));
    REQUIRE(client);
    return client;
}

TEST_CASE("A request is sent as one line and the reply is read") {
    const std::string name = testPipeName();
    const PipeServer server(name, replying(kPong));
    for (const auto timeout : {std::optional<milliseconds>(kLong), std::optional<milliseconds>(),
                               std::optional<milliseconds>(milliseconds::max())}) {
        const auto reply = sendRequest(name, request::Ping{}, timeout);
        REQUIRE(reply);
        CHECK(*reply == kPongResponse);
    }
    CHECK(server.lines() == std::vector<std::string>(3, R"({"type":"ping"})"));
}

TEST_CASE("A reply may come in several parts, and what follows its line does not count") {
    const std::string name = testPipeName();
    const PipeServer server(name, after([](Connection& connection) {
                                for (size_t start = 0; start < kPong.size(); start += 7) {
                                    connection.write(std::string_view(kPong).substr(start, 7));
                                    connection.flush();  // returns when the client has read the part
                                }
                                connection.write("\nrest");
                                connection.waitForClose();
                            }));
    const auto reply = sendRequest(name, request::Ping{}, kLong);
    REQUIRE(reply);
    CHECK(*reply == kPongResponse);
}

TEST_CASE("A pipe may have a name outside ASCII") {
    const std::string name = testPipeName() + "-日本語-😀";
    const PipeServer server(name, replying(kPong));
    CHECK(sendRequest(name, request::Ping{}, kLong));
}

TEST_CASE("A name that no server has is not found, and an invalid one is refused") {
    const auto missing = sendRequest(testPipeName(), request::Ping{}, kLong);
    REQUIRE_FALSE(missing);
    CHECK(missing.error().kind == PipeErrorKind::NotFound);
    CHECK(missing.error().message.starts_with("failed to open control pipe: "));
    CHECK(missing.error().message.ends_with("(os error 2)"));

    checkFailure(sendRequest("dwso", request::Ping{}, kLong),
                 R"(invalid pipe name: must start with \\.\pipe\ (case-insensitive), got "dwso")");
}

TEST_CASE("A pipe whose instances stay busy is given up after 2 seconds") {
    const std::string name = testPipeName();
    const PipeServer server(name, [](Connection& connection) { connection.waitForClose(); });
    const auto occupier = occupy(name);

    const auto start = std::chrono::steady_clock::now();
    checkFailure(sendRequest(name, request::Ping{}, kShort), "control pipe busy");
    CHECK(std::chrono::steady_clock::now() - start >= std::chrono::seconds(2));
}

TEST_CASE("A pipe that becomes free during the wait is used") {
    const std::string name = testPipeName();
    const PipeServer server(name, [](Connection& connection) { connection.waitForClose(); });
    const auto occupier = occupy(name);

    // The new instance cannot exist before this time, so a client that does not wait fails. A client that the machine
    // delays for longer than this finds it at once.
    constexpr milliseconds kUntilFree(200);
    const auto start = std::chrono::steady_clock::now();
    std::optional<PipeServer> second;
    std::thread later([&] {
        std::this_thread::sleep_until(start + kUntilFree);
        second.emplace(name, replying(kPong));
    });
    const auto reply = sendRequest(name, request::Ping{}, kLong);
    later.join();
    CHECK(reply);
    CHECK(std::chrono::steady_clock::now() - start >= kUntilFree);
}

TEST_CASE("A server that stays silent makes the request time out") {
    const std::string name = testPipeName();
    const PipeServer server(name, [](Connection& connection) { connection.waitForClose(); });
    const auto start = std::chrono::steady_clock::now();
    checkFailure(sendRequest(name, request::Ping{}, kShort), "control pipe request timed out");
    CHECK(std::chrono::steady_clock::now() - start >= kShort);
}

TEST_CASE("The time limit covers the request that the server does not read") {
    const std::string name = testPipeName();
    wil::unique_event done(wil::EventOptions::ManualReset);
    const PipeServer server(name, [&](Connection&) { done.wait(); });
    // Larger than the buffer of the pipe, so the write stays pending.
    const auto reply = exchangeLine(name, std::string(1'000'000, 'a'), kShort);
    done.SetEvent();
    REQUIRE_FALSE(reply);
    CHECK(reply.error().message == "control pipe request timed out");
}

TEST_CASE("A reply that comes after the time limit is not taken") {
    const std::string name = testPipeName();
    wil::unique_event written(wil::EventOptions::ManualReset);
    bool taken = true;
    const PipeServer server(name, after([&](Connection& connection) {
                                connection.waitForClose();
                                taken = connection.write(kPong + "\n");
                                written.SetEvent();
                            }));
    checkFailure(sendRequest(name, request::Ping{}, kShort), "control pipe request timed out");
    REQUIRE(written.wait(30'000));
    CHECK_FALSE(taken);
}

TEST_CASE("A time limit that runs out as the reply arrives ends the request cleanly") {
    const std::string name = testPipeName();
    const PipeServer server(name, replying(kPong));
    for (int i = 0; i < 40; ++i) {
        const auto reply = sendRequest(name, request::Ping{}, milliseconds(i % 2));
        if (reply) {
            CHECK(*reply == kPongResponse);
        } else {
            CHECK(reply.error().message == "control pipe request timed out");
        }
    }
}

TEST_CASE("A server that closes without a reply or within one is reported") {
    const std::string silent = testPipeName();
    const PipeServer closing(silent, after([](Connection&) {}));
    checkFailure(sendRequest(silent, request::Ping{}, kLong), "control pipe closed before responding");

    const std::string partial = testPipeName();
    const PipeServer half(partial, after([](Connection& connection) { connection.write(kPong.substr(0, 10)); }));
    checkFailure(sendRequest(partial, request::Ping{}, kLong), "control pipe closed mid-response");
}

TEST_CASE("A reply of 16 MiB with its line feed is read, and one byte more is refused") {
    const std::string empty = R"({"type":"value","value":""})";
    const std::string value(kLimit - empty.size() - 1, 'a');
    const std::string name = testPipeName();
    const PipeServer server(name, replying(R"({"type":"value","value":")" + value + R"("})"));
    const auto reply = sendRequest(name, request::Ping{}, kLong);
    REQUIRE(reply);
    CHECK(*reply == Response(response::Value{.value = value}));

    const std::string longer = testPipeName();
    const PipeServer too_long(longer, replying(std::string(kLimit, 'a')));
    checkFailure(sendRequest(longer, request::Ping{}, kLong), "host response exceeds 16 MiB");
}

TEST_CASE("A probe finds no dwso for a name that no server has") {
    CHECK(probeDaemon(testPipeName()).kind == DaemonProbe::Kind::NotRunning);
}

TEST_CASE("A probe gives the pid of a server that answers") {
    const std::string name = testPipeName();
    const PipeServer server(name, replying(kPong));

    const DaemonProbe probe = probeDaemon(name);

    CHECK(probe.kind == DaemonProbe::Kind::Running);
    CHECK(probe.pid == 7);
    CHECK(server.lines() == std::vector<std::string>{R"({"type":"ping"})"});
}

TEST_CASE("A probe of a holder that stays silent gives up after 2 seconds") {
    const std::string name = testPipeName();
    const PipeServer server(name, [](Connection& connection) { connection.waitForClose(); });
    const auto start = std::chrono::steady_clock::now();

    const DaemonProbe probe = probeDaemon(name);

    CHECK(probe.kind == DaemonProbe::Kind::Unreachable);
    CHECK(probe.detail == "control pipe request timed out");
    CHECK(std::chrono::steady_clock::now() - start >= std::chrono::seconds(2));
}

TEST_CASE("A probe cannot reach a dwso of another protocol version or one that answers something else") {
    const std::string other = testPipeName();
    const PipeServer newer(other, replying(R"({"type":"pong","protocol":2,"pid":7,"version":"v"})"));
    const DaemonProbe mismatch = probeDaemon(other);
    CHECK(mismatch.kind == DaemonProbe::Kind::Unreachable);
    CHECK(mismatch.detail == "protocol mismatch: host speaks 2, client speaks 1");

    const std::string odd = testPipeName();
    const PipeServer server(odd, replying(R"({"type":"ok","message":"v"})"));
    const DaemonProbe unexpected = probeDaemon(odd);
    CHECK(unexpected.kind == DaemonProbe::Kind::Unreachable);
    CHECK(unexpected.detail == "unexpected reply to ping: ok");

    const DaemonProbe invalid = probeDaemon("dwso");
    CHECK(invalid.kind == DaemonProbe::Kind::Unreachable);
    CHECK(invalid.detail.starts_with("invalid pipe name: "));
}

TEST_CASE("A reply that is not a response is an error") {
    const std::string name = testPipeName();
    const PipeServer server(name, replying(R"({"type":"none"})"));
    checkFailure(sendRequest(name, request::Ping{}, kLong), "parse response: unknown variant `none`");
}

}  // namespace
}  // namespace dwso
