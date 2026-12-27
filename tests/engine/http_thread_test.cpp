#include "engine/http_thread.h"

#include <curl/curl.h>
#include <windows.h>

#include <algorithm>
#include <asio/bind_cancellation_slot.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/post.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "base/file.h"
#include "engine/part_plan.h"
#include "model/messages.h"
#include "support/temp_dir.h"
#include "support/test_server.h"

namespace {

using dwso::BodyAction;
using dwso::Header;
using dwso::HttpEnd;
using dwso::HttpEvents;
using dwso::HttpRequest;
using dwso::HttpResult;
using dwso::HttpThread;
using dwso::testing::readFile;
using dwso::testing::Resource;
using dwso::testing::SeenRequest;
using dwso::testing::TempDir;
using dwso::testing::TestServer;
using namespace std::chrono_literals;

void writeFile(const std::filesystem::path& path, std::string_view bytes) {
    std::ofstream(path, std::ios::binary) << bytes;
}

HttpRequest get(std::string url, std::filesystem::path file, uint64_t offset = 0) {
    return {.url = std::move(url), .headers = {{"Accept", "*/*"}}, .file = std::move(file), .offset = offset};
}

HttpRequest head(std::string url) { return {.head = true, .url = std::move(url), .headers = {{"Accept", "*/*"}}}; }

std::optional<std::string> headerOf(const HttpResult& result, std::string_view name) {
    const auto found = std::ranges::find(result.headers, name, &Header::name);
    if (found == result.headers.end()) return std::nullopt;
    return found->value;
}

// An answer with a compressed body, after which the connection is closed.
std::string compressed(std::string_view encoding) {
    const std::string_view body = TestServer::encodedBody(encoding);
    return std::format("HTTP/1.1 200 OK\r\nContent-Encoding: {}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                       encoding, body.size(), body);
}

size_t appendBody(char* data, size_t size, size_t count, void* body) {
    static_cast<std::string*>(body)->append(data, size * count);
    return size * count;
}

// A coroutine that was cancelled gets the result like any other, as the coroutines of the engine do.
asio::awaitable<void> sendInto(HttpThread& http, HttpRequest request, HttpEvents events,
                               std::optional<HttpResult>& result) {
    co_await asio::this_coro::throw_if_cancelled(false);
    const std::thread::id engine_thread = std::this_thread::get_id();
    result = co_await http.send(std::move(request), std::move(events));
    CHECK(std::this_thread::get_id() == engine_thread);
}

// For what another thread does. The limit turns a wait that never ends into a failure.
void waitUntil(const std::function<bool()>& condition) {
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (!condition()) {
        REQUIRE(std::chrono::steady_clock::now() < deadline);
        std::this_thread::yield();
    }
}

// The time of an HttpThread, which stands still until the test moves it.
class TestClock {
public:
    dwso::MonotonicClock clock() {
        return [this] {
            ++looks_;
            return start_ + std::chrono::milliseconds(passed_.load());
        };
    }

    void advance(std::chrono::milliseconds time) { passed_ += time.count(); }

    // Returns when the HTTP thread, with an exchange running, has made a whole round after the call, in which it sees
    // what has arrived and what time it is. It looks at the clock at least 3 times in each.
    void awaitRound() const {
        const int mark = looks_;
        waitUntil([&] { return looks_ >= mark + 6; });
    }

private:
    const std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
    std::atomic<std::chrono::milliseconds::rep> passed_ = 0;
    std::atomic<int> looks_ = 0;
};

// The test thread is the engine thread.
struct Engine {
    Engine() = default;
    explicit Engine(dwso::MonotonicClock now) : http{std::in_place, context.get_executor(), std::move(now)} {}

    void start(HttpRequest request, std::optional<HttpResult>& result, HttpEvents events = {},
               asio::cancellation_signal* cancel = nullptr) {
        auto exchange = sendInto(*http, std::move(request), std::move(events), result);
        if (cancel) {
            asio::co_spawn(context, std::move(exchange), asio::bind_cancellation_slot(cancel->slot(), asio::detached));
        } else {
            asio::co_spawn(context, std::move(exchange), asio::detached);
        }
    }

    // Returns when nothing is left to do. The limit turns an exchange that never ends into a failure.
    void run() {
        context.run_for(10s);
        REQUIRE(context.stopped());
        context.restart();
    }

    HttpResult send(HttpRequest request, HttpEvents events = {}) {
        std::optional<HttpResult> result;
        start(std::move(request), result, std::move(events));
        run();
        REQUIRE(result.has_value());
        return *result;
    }

    asio::io_context context;
    std::optional<HttpThread> http{std::in_place, context.get_executor()};
};

TEST_CASE("A whole file arrives with the right content and replaces what was there") {
    TestServer server;
    server.serve("/data", {.size = 300000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"ファイル.bin");
    writeFile(file, "what was there before");

    const HttpResult result = engine.send(get(server.url("/data"), file));

    CHECK(result.end == HttpEnd::Answered);
    CHECK(result.status == 200);
    CHECK(result.body == BodyAction::Rewrite);
    CHECK(result.file_size == 300000);
    CHECK(headerOf(result, "Content-Length") == "300000");
    CHECK(result.error.empty());
    CHECK(readFile(file) == TestServer::content(0, 300000));
}

TEST_CASE("An empty body empties the file") {
    TestServer server;
    server.serve("/data", {.size = 0});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"empty");
    writeFile(file, "what was there before");

    const HttpResult result = engine.send(get(server.url("/data"), file));

    CHECK(result.end == HttpEnd::Answered);
    CHECK(result.body == BodyAction::Rewrite);
    CHECK(result.file_size == 0);
    CHECK(readFile(file).empty());
}

TEST_CASE("A part is continued with the rest of the file") {
    TestServer server;
    server.serve("/data", {.size = 300000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    writeFile(file, TestServer::content(0, 100000));

    const HttpResult result = engine.send(get(server.url("/data"), file, 100000));

    CHECK(result.end == HttpEnd::Answered);
    CHECK(result.status == 206);
    CHECK(result.body == BodyAction::Append);
    CHECK(result.file_size == 300000);
    CHECK(readFile(file) == TestServer::content(0, 300000));
    REQUIRE(server.requests().size() == 1);
    CHECK(server.requests()[0].header("Range") == "bytes=100000-");
}

TEST_CASE("A HEAD writes nothing") {
    TestServer server;
    server.serve("/data", {.size = 5000, .headers = {{"ETag", "\"v1\""}}});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"kept");
    writeFile(file, "what was there before");
    HttpRequest request = head(server.url("/data"));
    request.file = file;

    const HttpResult result = engine.send(std::move(request));

    CHECK(result.end == HttpEnd::Answered);
    CHECK(result.status == 200);
    CHECK(result.body == BodyAction::Refuse);
    CHECK(result.file_size == 0);
    CHECK(headerOf(result, "Content-Length") == "5000");
    CHECK(headerOf(result, "ETag") == "\"v1\"");
    CHECK(readFile(file) == "what was there before");
    REQUIRE(server.requests().size() == 1);
    CHECK(server.requests()[0].method == "HEAD");
}

TEST_CASE("A redirect is returned and not followed") {
    TestServer server;
    server.serve("/from", {.location = "/to"});
    server.serve("/to", {.size = 10});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"kept");
    writeFile(file, "what was there before");
    const bool is_head = GENERATE(false, true);

    const HttpResult result = engine.send(is_head ? head(server.url("/from")) : get(server.url("/from"), file));

    CHECK(result.end == HttpEnd::Answered);
    CHECK(result.status == 302);
    CHECK(headerOf(result, "Location") == "/to");
    CHECK(result.body == BodyAction::Refuse);
    CHECK(server.requests().size() == 1);
    CHECK(readFile(file) == "what was there before");
}

TEST_CASE("A refused body leaves the file as it was") {
    TestServer server;
    server.serve("/shifted", {.size = 5000, .range = Resource::Range::Shifted});
    server.serve("/unnamed", {.size = 5000, .range = Resource::Range::NoContentRange});
    server.serve("/short", {.size = 500});
    server.serve("/failing", {.size = 5000, .get_statuses = {500}});
    // A body that must not be read: the server never sends the whole of it.
    server.serveRaw("/large", "HTTP/1.1 404 Not Found\r\nContent-Length: 1000000\r\n\r\nstart", true);
    server.serveRaw("/unasked",
                    "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-1/2\r\nContent-Length: 2\r\n\r\nab", true);
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    const std::string part = TestServer::content(0, 1000);
    writeFile(file, part);
    const auto [path, offset, status] = GENERATE(table<std::string, uint64_t, long>({{"/shifted", 1000, 206},
                                                                                     {"/unnamed", 1000, 206},
                                                                                     {"/short", 1000, 416},
                                                                                     {"/failing", 1000, 500},
                                                                                     {"/missing", 1000, 404},
                                                                                     {"/missing", 0, 404},
                                                                                     {"/large", 0, 404},
                                                                                     {"/unasked", 0, 206}}));
    bool accepted = false;

    const HttpResult result =
            engine.send(get(server.url(path), file, offset),
                        {.on_body = [&](long, const std::vector<Header>&, BodyAction) { accepted = true; }});

    CHECK(result.end == HttpEnd::Answered);
    CHECK(result.status == status);
    CHECK(result.body == BodyAction::Refuse);
    CHECK(result.file_size == 1000);
    CHECK(result.error.empty());
    CHECK_FALSE(accepted);
    CHECK(readFile(file) == part);
}

TEST_CASE("A 200 to a request with a range rewrites the file") {
    TestServer server;
    server.serve("/data", {.size = 5000, .range = Resource::Range::Ignore});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    writeFile(file, std::string(7000, 'x'));

    const HttpResult result = engine.send(get(server.url("/data"), file, 7000));

    CHECK(result.end == HttpEnd::Answered);
    CHECK(result.status == 200);
    CHECK(result.body == BodyAction::Rewrite);
    CHECK(result.file_size == 5000);
    CHECK(readFile(file) == TestServer::content(0, 5000));
}

TEST_CASE("A file without the size to resume from is not changed") {
    TestServer server;
    server.serve("/data", {.size = 5000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    writeFile(file, TestServer::content(0, 999));

    const HttpResult result = engine.send(get(server.url("/data"), file, 1000));

    CHECK(result.end == HttpEnd::Failed);
    CHECK(result.status == 0);
    CHECK(result.file_size == 999);
    CHECK(result.error.starts_with("cannot resume: "));
    CHECK(server.requests().empty());
}

TEST_CASE("A refused connection is a failure") {
    asio::io_context context;
    // Bound but not listening: the port refuses connections and no other program can take it.
    asio::ip::tcp::socket socket(context, asio::ip::tcp::v4());
    socket.bind({asio::ip::address_v4::loopback(), 0});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"refused");
    writeFile(file, "kept");

    const HttpResult result =
            engine.send(get(std::format("http://127.0.0.1:{}/", socket.local_endpoint().port()), file));

    CHECK(result.end == HttpEnd::Failed);
    CHECK(result.status == 0);
    CHECK_FALSE(result.error.empty());
    CHECK(readFile(file) == "kept");
}

TEST_CASE("A file that cannot be opened ends the exchange with a message that names it") {
    TestServer server;
    server.serve("/data", {.size = GENERATE(uint64_t{5000}, uint64_t{0})});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"no-such-directory") / u8"ファイル.bin";

    const HttpResult result = engine.send(get(server.url("/data"), file));

    CHECK(result.end == HttpEnd::Failed);
    CHECK(result.file_size == 0);
    CHECK(result.error.contains(dwso::pathText(u8"ファイル.bin")));
}

TEST_CASE("A compressed body is saved as the server sends it") {
    TestServer server;
    server.serveRaw("/gzip", compressed("gzip"));
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"compressed");
    writeFile(file, "");

    const HttpResult result = engine.send(get(server.url("/gzip"), file));

    CHECK(result.end == HttpEnd::Answered);
    CHECK(readFile(file) == TestServer::encodedBody("gzip"));
}

// HttpThread does not ask for this, so libcurl is used directly.
TEST_CASE("libcurl decodes a compressed body when asked to") {
    TestServer server;
    const std::string encoding = GENERATE("gzip", "br");
    server.serveRaw("/" + encoding, compressed(encoding));
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> easy(curl_easy_init(), &curl_easy_cleanup);
    REQUIRE(easy != nullptr);
    std::string body;
    REQUIRE(curl_easy_setopt(easy.get(), CURLOPT_URL, server.url("/" + encoding).c_str()) == CURLE_OK);
    REQUIRE(curl_easy_setopt(easy.get(), CURLOPT_PROXY, "") == CURLE_OK);
    // An empty string asks for every encoding that this libcurl can decode.
    REQUIRE(curl_easy_setopt(easy.get(), CURLOPT_ACCEPT_ENCODING, "") == CURLE_OK);
    curl_easy_setopt(easy.get(), CURLOPT_WRITEFUNCTION, &appendBody);
    curl_easy_setopt(easy.get(), CURLOPT_WRITEDATA, &body);

    REQUIRE(curl_easy_perform(easy.get()) == CURLE_OK);

    CHECK(body == TestServer::decodedText());
}

TEST_CASE("The accepted body is told before the progress and the result") {
    TestServer server;
    server.serve("/data", {.size = 10000, .stall_at = 5000, .resumable = true});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    writeFile(file, TestServer::content(0, 1000));
    std::vector<std::string> events;
    std::optional<HttpResult> result;

    engine.start(get(server.url("/data"), file, 1000), result,
                 {.on_body =
                          [&](long status, const std::vector<Header>& headers, BodyAction action) {
                              CHECK(status == 206);
                              CHECK(action == BodyAction::Append);
                              CHECK(std::ranges::contains(headers, Header{"Content-Range", "bytes 1000-9999/10000"}));
                              CHECK_FALSE(result.has_value());
                              events.emplace_back("body");
                          },
                  .on_progress =
                          [&](uint64_t) {
                              CHECK_FALSE(result.has_value());
                              events.emplace_back("progress");
                              server.resume();
                          }});
    engine.run();

    REQUIRE(result.has_value());
    REQUIRE(events.size() >= 2);
    CHECK(events.front() == "body");
    CHECK(std::ranges::count(events, "body") == 1);
}

TEST_CASE("Progress is reported at most every 200 ms") {
    TestServer server;
    server.serve("/data", {.size = 12000, .stall_at = 4000, .resumable = true});
    const TempDir directory;
    TestClock time;
    Engine engine(time.clock());
    const auto file = directory.file(u8"slow");
    writeFile(file, "");
    std::vector<uint64_t> sizes;
    size_t before_due = 0;

    const HttpResult result = engine.send(get(server.url("/data"), file),
                                          {.on_body =
                                                   [&](long, const std::vector<Header>&, BodyAction) {
                                                       // The first part is reported at once.
                                                       waitUntil([&] { return dwso::fileSize(file) == 4000; });
                                                       time.awaitRound();
                                                       time.advance(199ms);
                                                       server.resume();
                                                       waitUntil([&] { return dwso::fileSize(file) == 8000; });
                                                       time.awaitRound();
                                                       // What the HTTP thread has reported so far comes before this.
                                                       asio::post(engine.context, [&] {
                                                           before_due = sizes.size();
                                                           time.advance(1ms);
                                                           time.awaitRound();
                                                           server.resume();
                                                       });
                                                   },
                                           .on_progress = [&](uint64_t size) { sizes.push_back(size); }});

    CHECK(result.end == HttpEnd::Answered);
    CHECK(before_due == 1);
    REQUIRE(sizes.size() == 2);
    CHECK(sizes.back() == 8000);
}

TEST_CASE("The headers arrive as they are given, and no Accept-Encoding is added") {
    TestServer server;
    server.serve("/data", {.size = 10});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"headers");
    writeFile(file, "");
    HttpRequest request = get(server.url("/data"), file);
    request.headers = {{"Accept", "text/plain"},
                       {"User-Agent", "an agent/1.0"},
                       {"X-Empty", ""},
                       {"X-Marks", "a: b; c;"},
                       {"x-lower", "日本"}};

    CHECK(engine.send(std::move(request)).end == HttpEnd::Answered);

    REQUIRE(server.requests().size() == 1);
    const SeenRequest seen = server.requests()[0];
    CHECK(seen.header("Accept") == "text/plain");
    CHECK(seen.count("Accept") == 1);
    CHECK(seen.header("User-Agent") == "an agent/1.0");
    CHECK(seen.count("User-Agent") == 1);
    CHECK(seen.header("X-Empty") == "");
    CHECK(seen.header("X-Marks") == "a: b; c;");
    CHECK(seen.header("x-lower") == "日本");
    CHECK(seen.count("Accept-Encoding") == 0);
    CHECK(seen.count("Range") == 0);
    CHECK(seen.headers.size() == 6);  // those given and Host
}

TEST_CASE("A HEAD and the GET after it use one connection") {
    TestServer server;
    server.serve("/data", {.size = 100000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"one");
    writeFile(file, "");

    CHECK(engine.send(head(server.url("/data"))).end == HttpEnd::Answered);
    CHECK(engine.send(get(server.url("/data"), file)).end == HttpEnd::Answered);

    REQUIRE(server.requests().size() == 2);
    CHECK(server.requests()[0].connection == server.requests()[1].connection);
}

TEST_CASE("A proxy is asked for the whole URL, also of a host that does not exist") {
    TestServer server;
    server.serve("/data", {.size = 3000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"proxied");
    writeFile(file, "");
    HttpRequest request = get("http://no-such-host.invalid/data", file);
    request.proxy = std::format("http://127.0.0.1:{}", server.port());

    const HttpResult result = engine.send(std::move(request));

    CHECK(result.end == HttpEnd::Answered);
    CHECK(readFile(file) == TestServer::content(0, 3000));
    REQUIRE(server.requests().size() == 1);
    CHECK(server.requests()[0].target == "http://no-such-host.invalid/data");
}

TEST_CASE("Without a proxy in the request none is taken from the environment") {
    TestServer server;
    server.serve("/data", {.size = 10});
    // A proxy that would refuse the connection, and nothing that excepts the server from it.
    for (const char* name : {"no_proxy", "NO_PROXY"}) SetEnvironmentVariableA(name, nullptr);
    for (const char* name : {"http_proxy", "ALL_PROXY"}) SetEnvironmentVariableA(name, "http://127.0.0.1:1");
    Engine engine;

    const HttpResult result = engine.send(head(server.url("/data")));

    for (const char* name : {"http_proxy", "ALL_PROXY"}) SetEnvironmentVariableA(name, nullptr);
    CHECK(result.end == HttpEnd::Answered);
    CHECK(server.requests().size() == 1);
}

TEST_CASE("No connect timeout is the longest one, not the 300 s of libcurl") {
    CHECK(dwso::connectTimeoutOption(0ms) == LONG_MAX);
    CHECK(dwso::connectTimeoutOption(30s) == 30000);
    CHECK(dwso::connectTimeoutOption(std::chrono::milliseconds::max()) == LONG_MAX);
    CHECK(dwso::transferTimeoutOption(0ms) == 0);
    CHECK(dwso::transferTimeoutOption(300s) == 300000);
    CHECK(dwso::transferTimeoutOption(std::chrono::milliseconds::max()) == LONG_MAX);
}

TEST_CASE("A server that does not answer within the timeout ends the exchange with the text of libcurl") {
    TestServer server;
    server.serveRaw("/silent", "", true);
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"unanswered");
    writeFile(file, "kept");
    HttpRequest request = get(server.url("/silent"), file);
    request.timeout = 1ms;

    const HttpResult result = engine.send(std::move(request));

    CHECK(result.end == HttpEnd::Failed);
    // libcurl names what it was doing when the time ran out, which can still be the connecting.
    CHECK(result.error.contains("timed out after "));
    CHECK(readFile(file) == "kept");
}

TEST_CASE("A server that sends nothing ends the exchange after the time without a byte") {
    TestServer server;
    server.serveRaw("/before-headers", "", true);
    server.serve("/in-body", {.size = 100000, .stall_at = 4000});
    const TempDir directory;
    TestClock time;
    Engine engine(time.clock());
    const auto file = directory.file(u8"stalled");
    writeFile(file, "kept");
    const auto [path, size] = GENERATE(table<std::string, uint64_t>({{"/before-headers", 4}, {"/in-body", 4000}}));
    HttpRequest request = get(server.url(path), file);
    request.stall_timeout = 1h;
    std::optional<HttpResult> result;

    engine.start(std::move(request), result);
    asio::post(engine.context, [&] {
        waitUntil([&] { return !server.requests().empty() && dwso::fileSize(file) == size; });
        time.advance(1h);
    });
    engine.run();

    REQUIRE(result.has_value());
    CHECK(result->end == HttpEnd::Failed);
    CHECK(result->error == "the server sent nothing for 3600 s");
    CHECK(result->file_size == size);
    CHECK(readFile(file) == (size == 4 ? std::string("kept") : TestServer::content(0, size)));
}

TEST_CASE("A body that goes on arriving is not stalled, however long it takes") {
    TestServer server;
    server.serve("/data", {.size = 12000, .stall_at = 4000, .resumable = true});
    const TempDir directory;
    TestClock time;
    Engine engine(time.clock());
    const auto file = directory.file(u8"steady");
    writeFile(file, "");
    HttpRequest request = get(server.url("/data"), file);
    request.stall_timeout = 10s;

    // 12 seconds in all, and never more than 6 without a byte.
    const HttpResult result =
            engine.send(std::move(request), {.on_body = [&](long, const std::vector<Header>&, BodyAction) {
                            for (const uint64_t arrived : {uint64_t{4000}, uint64_t{8000}}) {
                                waitUntil([&] { return dwso::fileSize(file) == arrived; });
                                time.advance(6s);
                                time.awaitRound();
                                server.resume();
                            }
                        }});

    CHECK(result.end == HttpEnd::Answered);
    CHECK(result.file_size == 12000);
}

TEST_CASE("A body that ends early is incomplete and keeps what arrived") {
    TestServer server;
    server.serveRaw("/short", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\n01234");
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"short");
    writeFile(file, "");

    const HttpResult result = engine.send(get(server.url("/short"), file));

    CHECK(result.end == HttpEnd::Failed);
    CHECK(result.status == 200);
    CHECK(result.error == "Incomplete download: received 5 of 10 bytes (connection closed early)");
    CHECK(readFile(file) == "01234");
}

TEST_CASE("The length of a continued body counts from the start of the file") {
    TestServer server;
    server.serve("/cut", {.size = 5000, .cut_at = 300});
    // Without a length, the range says where the part ends.
    server.serveRaw("/unannounced",
                    "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 1000-4999/5000\r\n"
                    "Transfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n",
                    true);
    server.serveRaw("/too-long",
                    "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 1000-1001/1002\r\n"
                    "Content-Length: 5\r\n\r\nabcde",
                    true);
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    writeFile(file, TestServer::content(0, 1000));
    const auto [path, error, size] = GENERATE(table<std::string, std::string, uint64_t>(
            {{"/cut", "Incomplete download: received 1300 of 5000 bytes (connection closed early)", 1300},
             {"/unannounced", "Incomplete download: received 1003 of 5000 bytes (connection closed early)", 1003},
             {"/too-long", "the server sent more bytes than it had announced", 1005}}));

    const HttpResult result = engine.send(get(server.url(path), file, 1000));

    CHECK(result.end == HttpEnd::Failed);
    CHECK(result.error == error);
    CHECK(result.file_size == size);
}

TEST_CASE("A chunked body that is cut off fails and keeps what arrived") {
    TestServer server;
    server.serve("/data", {.size = 100000, .send_length = false, .cut_at = 5000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"chunked");
    writeFile(file, "");

    const HttpResult result = engine.send(get(server.url("/data"), file));

    CHECK(result.end == HttpEnd::Failed);
    CHECK_FALSE(result.error.empty());
    CHECK(readFile(file) == TestServer::content(0, 5000));
}

TEST_CASE("Cancelling ends the exchange with the file closed and the bytes kept") {
    TestServer server;
    server.serve("/data", {.size = 1000000, .stall_at = 50000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"cancelled");
    writeFile(file, "");
    std::optional<HttpResult> result;
    asio::cancellation_signal cancel;

    engine.start(get(server.url("/data"), file), result,
                 {.on_progress = [&](uint64_t) { cancel.emit(asio::cancellation_type::terminal); }}, &cancel);
    engine.run();

    REQUIRE(result.has_value());
    CHECK(result->end == HttpEnd::Cancelled);
    CHECK(result->error.empty());
    CHECK(result->file_size > 0);
    CHECK(readFile(file) == TestServer::content(0, result->file_size));
    CHECK(std::filesystem::remove(file));
}

TEST_CASE("A coroutine that was cancelled before the call sends nothing") {
    TestServer server;
    server.serve("/data", {.size = 100});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"kept");
    writeFile(file, "kept");
    std::optional<HttpResult> result;
    asio::cancellation_signal cancel;

    asio::co_spawn(
            engine.context,
            [&]() -> asio::awaitable<void> {
                co_await asio::this_coro::throw_if_cancelled(false);
                cancel.emit(asio::cancellation_type::terminal);
                result = co_await engine.http->send(get(server.url("/data"), file), {});
            },
            asio::bind_cancellation_slot(cancel.slot(), asio::detached));
    engine.run();

    REQUIRE(result.has_value());
    CHECK(result->end == HttpEnd::Cancelled);
    CHECK(result->file_size == 4);
    CHECK(readFile(file) == "kept");
    CHECK(server.requests().empty());
}

TEST_CASE("A cancellation that follows the start at once ends the exchange") {
    TestServer server;
    server.serve("/data", {.size = 100000, .stall_at = 10});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"at-once");
    writeFile(file, "");
    std::optional<HttpResult> result;
    asio::cancellation_signal cancel;

    engine.start(get(server.url("/data"), file), result, {}, &cancel);
    asio::post(engine.context, [&] { cancel.emit(asio::cancellation_type::terminal); });
    engine.run();

    REQUIRE(result.has_value());
    CHECK(result->end == HttpEnd::Cancelled);
}

// Whether no handle but the one of this call has the file open.
bool closed(const std::filesystem::path& file) {
    const HANDLE handle =
            CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    CloseHandle(handle);
    return true;
}

TEST_CASE("A cancellation after the result was posted changes nothing") {
    TestServer server;
    server.serve("/data", {.size = 5000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"late");
    writeFile(file, "");
    std::optional<HttpResult> result;
    asio::cancellation_signal cancel;

    engine.start(get(server.url("/data"), file), result,
                 {.on_body =
                          [&](long, const std::vector<Header>&, BodyAction) {
                              // Holds the engine thread until the HTTP thread is done with the exchange, so that the
                              // result waits in the queue. The HTTP thread reads the cancellation afterwards.
                              const auto limit = std::chrono::steady_clock::now() + 5s;
                              while (!(dwso::fileSize(file) == 5000 && closed(file)) &&
                                     std::chrono::steady_clock::now() < limit) {
                                  std::this_thread::yield();
                              }
                              REQUIRE(closed(file));
                              cancel.emit(asio::cancellation_type::terminal);
                          }},
                 &cancel);
    engine.run();

    REQUIRE(result.has_value());
    CHECK(result->end == HttpEnd::Answered);
    CHECK(result->file_size == 5000);
}

TEST_CASE("A cancellation of an exchange that has ended does not reach the next one for the file") {
    TestServer server;
    server.serve("/first", {.size = 100});
    server.serve("/second", {.size = 2000, .stall_at = 1000, .resumable = true});
    const TempDir directory;
    TestClock time;
    Engine engine(time.clock());
    const auto file = directory.file(u8"reused");
    writeFile(file, "");
    std::optional<HttpResult> first;
    std::optional<HttpResult> second;
    asio::cancellation_signal cancel_first;

    engine.start(get(server.url("/first"), file), first, {}, &cancel_first);
    engine.run();
    engine.start(get(server.url("/second"), file), second,
                 {.on_body = [&](long, const std::vector<Header>&, BodyAction) {
                     cancel_first.emit(asio::cancellation_type::terminal);
                     // The HTTP thread has seen a cancellation before the rest arrives.
                     time.awaitRound();
                     server.resume();
                 }});
    engine.run();

    REQUIRE(first.has_value());
    CHECK(first->end == HttpEnd::Answered);
    REQUIRE(second.has_value());
    CHECK(second->end == HttpEnd::Answered);
    CHECK(readFile(file) == TestServer::content(0, 2000));
}

TEST_CASE("A cancellation ends the exchange that the coroutine awaits, not an earlier one") {
    TestServer server;
    server.serve("/data", {.size = 100000, .stall_at = 1000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"second");
    writeFile(file, "");
    std::optional<HttpResult> first;
    std::optional<HttpResult> second;
    asio::cancellation_signal cancel;

    asio::co_spawn(
            engine.context,
            [&]() -> asio::awaitable<void> {
                co_await asio::this_coro::throw_if_cancelled(false);
                first = co_await engine.http->send(head(server.url("/data")), {});
                second = co_await engine.http->send(get(server.url("/data"), file), {.on_progress = [&](uint64_t) {
                                                        cancel.emit(asio::cancellation_type::terminal);
                                                    }});
            },
            asio::bind_cancellation_slot(cancel.slot(), asio::detached));
    engine.run();

    REQUIRE(first.has_value());
    CHECK(first->end == HttpEnd::Answered);
    REQUIRE(second.has_value());
    CHECK(second->end == HttpEnd::Cancelled);
}

TEST_CASE("Destroying the thread cancels running and queued exchanges") {
    TestServer server;
    server.serve("/data", {.size = 1000000, .stall_at = 50000});
    server.serve("/silent", {.size = 10, .stall_at = 0});
    const TempDir directory;
    Engine engine;
    std::vector<std::optional<HttpResult>> results(5);
    std::vector<std::filesystem::path> files;
    for (int i = 0; i < 5; ++i) {
        files.push_back(directory.file(u8"running") += std::to_string(i));
        writeFile(files.back(), "");
    }
    int running = 0;

    for (size_t i = 0; i < 4; ++i) {
        engine.start(get(server.url("/data"), files[i]), results[i],
                     {.on_progress = [&, reported = false](uint64_t) mutable {
                         if (std::exchange(reported, true) || ++running < 4) return;
                         // The HTTP thread may not have seen this one when the destructor runs. It cannot complete.
                         engine.start(get(server.url("/silent"), files[4]), results[4]);
                         asio::post(engine.context, [&] { engine.http.reset(); });
                     }});
    }
    engine.run();

    for (const auto& result : results) {
        REQUIRE(result.has_value());
        CHECK(result->end == HttpEnd::Cancelled);
    }
    for (const auto& file : files) CHECK(std::filesystem::remove(file));
}

TEST_CASE("A cancellation after the thread is gone does nothing") {
    TestServer server;
    server.serve("/data", {.size = 1000000, .stall_at = 50000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"gone");
    writeFile(file, "");
    std::optional<HttpResult> result;
    asio::cancellation_signal cancel;

    engine.start(get(server.url("/data"), file), result,
                 {.on_progress =
                          [&](uint64_t) {
                              asio::post(engine.context, [&] {
                                  engine.http.reset();
                                  cancel.emit(asio::cancellation_type::terminal);
                              });
                          }},
                 &cancel);
    engine.run();

    REQUIRE(result.has_value());
    CHECK(result->end == HttpEnd::Cancelled);
}

TEST_CASE("A waiting coroutine is destroyed with the execution context") {
    TestServer server;
    server.serve("/data", {.size = 1000000, .stall_at = 50000});
    const TempDir directory;
    std::optional<HttpResult> result;
    const auto captured = std::make_shared<int>(0);
    const auto file = directory.file(u8"abandoned");
    writeFile(file, "");
    {
        Engine engine;
        engine.start(get(server.url("/data"), file), result,
                     {.on_progress = [&engine, captured](uint64_t) { engine.context.stop(); }});
        engine.context.run_for(10s);
        engine.http.reset();
        CHECK(captured.use_count() == 2);
    }
    CHECK(captured.use_count() == 1);
    CHECK_FALSE(result.has_value());
}

TEST_CASE("libcurl offers only HTTP, and HTTPS on Windows") {
    const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
    std::vector<std::string_view> protocols;
    for (const char* const* protocol = info->protocols; *protocol != nullptr; ++protocol) {
        protocols.emplace_back(*protocol);
    }
    CHECK(protocols == std::vector<std::string_view>{"http", "https"});
    REQUIRE(info->ssl_version != nullptr);
    CHECK(std::string_view(info->ssl_version).starts_with("Schannel"));
    CHECK((info->features & CURL_VERSION_LIBZ) != 0);
    CHECK((info->features & CURL_VERSION_BROTLI) != 0);
    CHECK((info->features & CURL_VERSION_HTTP2) != 0);
    // zstd is not built. libcurl would take one installed on the build machine.
    CHECK((info->features & CURL_VERSION_ZSTD) == 0);
}

}  // namespace
