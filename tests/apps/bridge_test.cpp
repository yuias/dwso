#include <windows.h>

#include <wil/resource.h>

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "model/message_json.h"
#include "model/messages.h"
#include "model/pipe_name.h"
#include "support/bridge_process.h"
#include "support/pipe_server.h"
#include "support/temp_dir.h"

// dwso-bridge, run as the browser runs it. A server of the test plays dwso.

namespace dwso {
namespace {

namespace fs = std::filesystem;
using testing::Environment;
using testing::frame;
using testing::PipeServer;
using Answers = std::vector<std::string>;

constexpr size_t kMaxRequestBytes = 4 * 1024 * 1024;

const std::string kNotRunning = R"({"type":"error","message":"dwso is not running"})";

std::string error(std::string_view message) {
    return R"({"type":"error","message":")" + std::string(message) + R"("})";
}

std::string ping() { return R"({"type":"ping"})"; }

std::string addUrl(std::string_view url) { return R"({"type":"add_url","url":")" + std::string(url) + R"("})"; }

// The config directory of one test, and the pipe that a bridge derives from it, which no other dwso has.
struct Setup {
    testing::TempDir work{testing::bridgeWorkRoot()};
    fs::path config = work.file(u8"config-設定");

    Setup() { fs::create_directory(config); }

    std::string pipe() const {
        const auto dir = resolveConfigDir({.override_dir = config});
        REQUIRE(dir);
        const auto name = pipeName(*dir, std::nullopt);
        REQUIRE(name);
        return *name;
    }

    testing::BridgeRun run(std::string_view input, const Environment& variables = {}) const {
        return testing::runBridge(fs::path(u8"" DWSO_BRIDGE), work, config, input, variables);
    }

    // The answers to the requests, each in its frame, of a bridge that ends well.
    Answers answers(const std::vector<std::string>& requests, const Environment& variables = {}) const {
        std::string input;
        for (const std::string& request : requests) input += frame(request);
        const auto result = run(input, variables);
        INFO(result.errors);
        CHECK(result.code == 0u);
        REQUIRE(result.answers);
        REQUIRE(result.answers->size() == requests.size());
        return *result.answers;
    }
};

// Answers each connection with the next of `replies`; an empty one closes without a reply.
class FakeDwso {
public:
    FakeDwso(const std::string& pipe, std::vector<std::string> replies)
        : replies_(std::move(replies)), server_(pipe, [this](PipeServer::Connection& connection) {
              if (!connection.readLine() || next_ == replies_.size()) return;
              const std::string& reply = replies_[next_++];
              if (reply.empty()) return;
              connection.write(reply + "\n");
              connection.waitForClose();
          }) {}

    std::vector<std::string> requests() const { return server_.lines(); }

private:
    std::vector<std::string> replies_;
    size_t next_ = 0;  // used by the thread of the server only
    PipeServer server_;
};

std::string ok(std::string message) { return encodeResponse(response::Ok{.message = std::move(message)}); }

TEST_CASE("A bridge is not started without a config directory of the test") {
    const Setup setup;
    const testing::TempDir elsewhere;  // not in the build directory
    // A program that does not exist: a start that the check let through would fail in another way.
    const fs::path none = setup.work.path() / "none.exe";
    const auto refused = [&](const testing::TempDir& work, const fs::path& config, const Environment& variables) {
        CHECK_THROWS_AS(testing::startBridge(none, work, config, variables), std::invalid_argument);
    };

    refused(setup.work, fs::path(), {});
    refused(setup.work, setup.work.file(u8"missing"), {});
    refused(setup.work, setup.work.path(), {});
    refused(setup.work, setup.config / ".." / "..", {});
    refused(setup.work, "config", {});
    refused(setup.work, elsewhere.path(), {});
    refused(elsewhere, elsewhere.path() / ".", {});
    refused(setup.work, setup.config, {{L"DWSO_PIPE", LR"(\\.\pipe\dwso-0123456789abcdef)"}});
    refused(setup.work, setup.config, {{L"DWSO_OTHER", L"1"}});

    Environment environment = testing::bridgeEnvironment(setup.work, setup.config);
    environment.erase(L"DWSO_CONFIG_DIR");
    CHECK_THROWS_AS(testing::checkBridgeEnvironment(environment, setup.work.path()), std::invalid_argument);
}

TEST_CASE("The variables of dwso of the test process do not reach a bridge") {
    const Setup setup;
    REQUIRE(SetEnvironmentVariableW(L"DWSO_CONFIG_DIR", L"somewhere else"));
    REQUIRE(SetEnvironmentVariableW(L"dwso_pipe", LR"(\\.\pipe\dwso-0123456789abcdef)"));
    REQUIRE(SetEnvironmentVariableW(L"DWSO_OTHER", L"1"));
    const Environment environment = testing::bridgeEnvironment(setup.work, setup.config);
    CHECK(environment.at(L"DWSO_CONFIG_DIR") == setup.config.native());
    CHECK_FALSE(environment.contains(L"DWSO_PIPE"));
    CHECK_FALSE(environment.contains(L"DWSO_OTHER"));
}

TEST_CASE("The bridge ends without a word when the input ends before a frame") {
    const Setup setup;
    const auto result = setup.run("");
    CHECK(result.code == 0u);
    CHECK(result.answers == Answers{});
}

TEST_CASE("The bridge reports input that ends inside a frame, and ends") {
    const Setup setup;
    const std::string cut_off = error("bridge: read error: failed to fill whole buffer");
    for (const std::string& input : {std::string("\x05"), std::string("\x05\0\0", 3), std::string("\x0A\0\0\0{}", 6),
                                     std::string("\x01\0\0\0", 4)}) {
        const auto result = setup.run(input);
        CHECK(result.code == 1u);
        CHECK(result.answers == Answers{cut_off});
    }
    // A whole frame before it is answered.
    const auto result = setup.run(frame(ping()) + "\x05");
    CHECK(result.code == 1u);
    CHECK(result.answers == Answers{kNotRunning, cut_off});
}

TEST_CASE("The bridge takes a frame of 4 MiB and refuses a larger one") {
    const Setup setup;
    const std::string start = R"({"type":"ping","padding":")";
    const std::string largest = start + std::string(kMaxRequestBytes - start.size() - 2, 'a') + R"("})";
    REQUIRE(largest.size() == kMaxRequestBytes);
    CHECK(setup.answers({largest, ping()}) == Answers{kNotRunning, kNotRunning});

    for (const uint32_t length : {uint32_t{kMaxRequestBytes + 1}, UINT32_MAX}) {
        std::string head;
        for (int shift = 0; shift < 32; shift += 8) head += static_cast<char>(length >> shift & 0xFF);
        const auto result = setup.run(head);
        CHECK(result.code == 1u);
        CHECK(result.answers ==
              Answers{error("bridge: read error: inbound message too large: " + std::to_string(length) + " bytes")});
    }
}

TEST_CASE("The bridge answers a request that it cannot parse and goes on") {
    const Setup setup;
    const std::string deep = R"({"type":"ping","x":)" + std::string(1'000'000, '[') + std::string(1'000'000, ']') + "}";
    const std::vector<std::string> requests{"",
                                            "not json",
                                            "[]",
                                            "5",
                                            "null",
                                            R"("ping")",
                                            R"(["ping",null,null])",
                                            "{",
                                            R"({"type":5})",
                                            R"({"type":null})",
                                            R"({"type":"add_url","url":1})",
                                            R"({"type":"ping","pipe":true})",
                                            R"({"type":"ping"} x)",
                                            R"({"type":"ping","x":tru})",
                                            "{\"type\":\"ping\",\"x\":\"\xFF\"}",
                                            "\xEF\xBB\xBF{\"type\":\"ping\"}",
                                            deep,
                                            std::string(1'000'000, '[')};
    std::vector<std::string> all = requests;
    all.push_back(ping());
    const Answers answers = setup.answers(all);
    for (size_t i = 0; i < requests.size(); ++i) {
        INFO("request " << i << ": " << requests[i].substr(0, 100));
        CHECK(answers[i].starts_with(R"({"type":"error","message":"invalid request: )"));
    }
    CHECK(answers.back() == kNotRunning);
}

TEST_CASE("The bridge refuses a type that it does not know and a URL that is missing") {
    const Setup setup;
    const Answers answers = setup.answers({"{}", R"({"type":"shutdown"})", R"({"type":"a\"b\\c\u001f\n日"})",
                                           R"({"url":"https://example.invalid/"})", R"({"type":"add_url"})",
                                           R"({"type":"add_url","url":null})"});
    CHECK(answers ==
          Answers{error("invalid request: unknown variant ``"), error("invalid request: unknown variant `shutdown`"),
                  error(R"(invalid request: unknown variant `a\"b\\c\u001f\n日`)"),
                  error("invalid request: unknown variant ``"), error("invalid request: missing field `url`"),
                  error("invalid request: missing field `url`")});
}

TEST_CASE("The bridge says that dwso is not running") {
    const Setup setup;
    CHECK(setup.answers({ping(), addUrl("https://example.invalid/a")}) == Answers{kNotRunning, kNotRunning});
}

TEST_CASE("The bridge reports an unusable DWSO_PIPE with each request") {
    const Setup setup;
    const std::string unusable = error(R"(DWSO_PIPE: must start with \\\\.\\pipe\\ (case-insensitive), got \"dwso\")");
    CHECK(setup.answers({ping(), addUrl("https://example.invalid/a")}, {{L"DWSO_PIPE", L"dwso"}}) ==
          Answers{unusable, unusable});
}

TEST_CASE("The bridge sends to the pipe that DWSO_PIPE names") {
    const Setup setup;
    const std::string name = testing::testPipeName();
    const FakeDwso dwso(name, {ok("there")});
    CHECK(setup.answers({ping()}, {{L"DWSO_PIPE", std::wstring(name.begin(), name.end())}}) ==
          Answers{R"({"type":"ok","message":"there"})"});
}

TEST_CASE("The bridge translates the replies of dwso") {
    const Setup setup;
    const std::string url = "https://example.invalid/日本語[1-3]";
    const response::Added added{.added = {{.url = "https://example.invalid/日本語1", .folder_id = "default"}},
                                .skipped = {{.url = "u", .reason = "duplicate"}}};
    const response::Added skipped{.skipped = {{.url = "u", .reason = "duplicate"}, {.url = "v", .reason = "other"}}};
    const std::string pong = encodeResponse(response::Pong{.pid = 7, .version = "v"});
    const FakeDwso dwso(
            setup.pipe(),
            {pong, pong, encodeResponse(added), encodeResponse(skipped), encodeResponse(response::Added{}), ok("done"),
             ok(""), encodeResponse(response::Error{.code = ErrorCode::Internal, .message = "boom \x01\x1f\x7f"}),
             encodeResponse(response::Tasks{}), encodeResponse(response::Value{.value = "v"}), encodeResponse(added),
             "", "junk", pong});

    const Answers answers =
            setup.answers({ping(), addUrl(url), addUrl(url), addUrl(url), addUrl(url), addUrl(url), ping(), ping(),
                           addUrl(url), ping(), ping(), ping(), ping(),
                           R"({"url":"https://example.invalid/ignored","type":"ping","unknown":[{}]})"});
    CHECK(answers ==
          Answers{R"({"type":"pong"})", R"({"type":"pong"})", R"({"type":"ok","message":"URL queued: )" + url + R"("})",
                  error("URL not queued: duplicate"), error("URL not queued"), R"({"type":"ok","message":"done"})",
                  R"({"type":"ok"})", error("boom \\u0001\\u001f\x7f"), error("unexpected reply from dwso: tasks"),
                  error("unexpected reply from dwso: value"), error("unexpected reply from dwso: added"),
                  error("control pipe closed before responding"), answers[12], R"({"type":"pong"})"});
    CHECK(answers[12].starts_with(R"({"type":"error","message":"parse response: )"));

    // `add` with only the URL set.
    const std::string sent_add = encodeRequest(request::Add{.url = url});
    const std::string sent_ping = encodeRequest(request::Ping{});
    CHECK(dwso.requests() == std::vector<std::string>{sent_ping, sent_add, sent_add, sent_add, sent_add, sent_add,
                                                      sent_ping, sent_ping, sent_add, sent_ping, sent_ping, sent_ping,
                                                      sent_ping, sent_ping});
}

TEST_CASE("Frames pass the bridge byte for byte") {
    const Setup setup;
    // The lengths of these hold the bytes 0D 0A, 0A, 0D and 1A, and the texts hold CR and LF.
    std::vector<std::string> requests;
    for (const size_t size : {size_t{0x0A0D}, size_t{0x1A}, size_t{0x1A0D}}) {
        const std::string start = "{\r\n\"type\":\"ping\"";
        requests.push_back(start + std::string(size - start.size() - 1, size == 0x1A ? '\n' : ' ') + "}");
    }
    // The answers have these lengths, which hold 0A, 0D and 1A.
    const std::string fixed = error("invalid request: unknown variant ``");
    std::vector<std::string> types;
    for (const size_t size : {size_t{0x10A}, size_t{0x10D}, size_t{0x11A}}) {
        types.emplace_back(size - fixed.size(), 'x');
        requests.push_back(R"({"type":")" + types.back() + R"("})");
    }
    const Answers answers = setup.answers(requests);
    for (size_t i = 0; i < 3; ++i) {
        CHECK(answers[i] == kNotRunning);
        CHECK(answers[i + 3] == error("invalid request: unknown variant `" + types[i] + "`"));
    }
}

TEST_CASE("The pipe of a request is used only when the variable allows it") {
    const Setup setup;
    const std::string other = testing::testPipeName();
    std::string escaped = other;
    for (size_t pos = 0; (pos = escaped.find('\\', pos)) != std::string::npos; pos += 2) escaped.insert(pos, 1, '\\');
    const std::string request = R"({"type":"ping","pipe":")" + escaped + R"("})";
    const std::string invalid = R"({"type":"ping","pipe":"\\\\.\\pipe\\a\\b"})";

    const FakeDwso by_default(setup.pipe(), {ok("default"), ok("default")});
    const FakeDwso chosen(other, {ok("chosen"), ok("chosen")});

    const auto ignored = setup.run(frame(request) + frame(invalid));
    CHECK(ignored.code == 0u);
    CHECK(ignored.answers == Answers{R"({"type":"ok","message":"default"})", R"({"type":"ok","message":"default"})"});
    CHECK(ignored.errors.contains(
            "dwso-bridge: ignoring 'pipe' override (allowed only with DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE set)"));
    CHECK(chosen.requests().empty());

    // Any value allows it, also an empty one.
    for (const wchar_t* value : {L"1", L""}) {
        const Answers answers = setup.answers({request, invalid}, {{L"DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE", value}});
        CHECK(answers ==
              Answers{R"({"type":"ok","message":"chosen"})",
                      error(R"(invalid pipe override: pipe name must not contain \\ after the prefix, got \"\\\\\\\\.\\\\pipe\\\\a\\\\b\")")});
    }
}

}  // namespace
}  // namespace dwso
