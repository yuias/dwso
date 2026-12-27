#include "engine/http_thread.h"

#include <curl/curl.h>

#include <algorithm>
#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/post.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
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

#include "support/temp_dir.h"
#include "support/test_server.h"

namespace {

using dwso::HttpThread;
using dwso::TransferEnd;
using dwso::TransferRequest;
using dwso::TransferResult;
using dwso::testing::readFile;
using dwso::testing::Resource;
using dwso::testing::TempDir;
using dwso::testing::TestServer;

// An answer with a compressed body, after which the connection is closed.
std::string compressed(std::string_view encoding) {
    const std::string_view body = TestServer::encodedBody(encoding);
    return std::format("HTTP/1.1 200 OK\r\nContent-Encoding: {}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                       encoding, body.size(), body);
}

void writeFile(const std::filesystem::path& path, std::string_view bytes) {
    std::ofstream(path, std::ios::binary) << bytes;
}

size_t appendBody(char* data, size_t size, size_t count, void* body) {
    static_cast<std::string*>(body)->append(data, size * count);
    return size * count;
}

asio::awaitable<void> fetchInto(HttpThread& http, TransferRequest request, std::function<void(uint64_t)> on_progress,
                                std::optional<TransferResult>& result) {
    const std::thread::id engine_thread = std::this_thread::get_id();
    result = co_await http.fetch(std::move(request), std::move(on_progress));
    CHECK(std::this_thread::get_id() == engine_thread);
}

// The test thread is the engine thread.
struct Engine {
    void start(TransferRequest request, std::optional<TransferResult>& result,
               std::function<void(uint64_t)> on_progress = {}) {
        asio::co_spawn(context, fetchInto(*http, std::move(request), std::move(on_progress), result), asio::detached);
    }

    // Returns when nothing is left to do. The limit turns a transfer that never ends into a failure.
    void run() {
        context.run_for(std::chrono::seconds(10));
        REQUIRE(context.stopped());
        context.restart();
    }

    TransferResult fetch(TransferRequest request) {
        std::optional<TransferResult> result;
        start(std::move(request), result);
        run();
        REQUIRE(result.has_value());
        return *result;
    }

    asio::io_context context;
    std::optional<HttpThread> http{std::in_place, context.get_executor()};
};

}  // namespace

TEST_CASE("A whole file arrives with the right content") {
    TestServer server;
    server.serve("/data", {.size = 300000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"ファイル.bin");
    writeFile(file, "what was there before");

    const TransferResult result = engine.fetch({.id = 1, .url = server.url("/data"), .file = file});

    CHECK(result.end == TransferEnd::Complete);
    CHECK(result.status == 200);
    CHECK(result.file_size == 300000);
    CHECK(result.error.empty());
    CHECK(readFile(file) == TestServer::content(0, 300000));
}

TEST_CASE("An empty resource creates an empty file") {
    TestServer server;
    server.serve("/data", {.size = 0});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"empty");

    const TransferResult result = engine.fetch({.id = 1, .url = server.url("/data"), .file = file});

    CHECK(result.end == TransferEnd::Complete);
    CHECK(result.file_size == 0);
    CHECK(std::filesystem::exists(file));
}

TEST_CASE("A resumed transfer appends the rest, also after a redirect") {
    TestServer server;
    server.serve("/data", {.size = 300000});
    server.serve("/redirect", {.location = "/data"});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    writeFile(file, TestServer::content(0, 100000));
    const std::string target = GENERATE("/data", "/redirect");

    const TransferResult result =
            engine.fetch({.id = 1, .url = server.url(target), .file = file, .resume_from = 100000});

    CHECK(result.end == TransferEnd::Complete);
    CHECK(result.status == 206);
    CHECK(result.file_size == 300000);
    CHECK(readFile(file) == TestServer::content(0, 300000));
}

TEST_CASE("A resumed transfer leaves the file as it was when the response is not the rest of it") {
    TestServer server;
    server.serve("/ignore", {.size = 5000, .range = Resource::Range::Ignore});
    server.serve("/shifted", {.size = 5000, .range = Resource::Range::Shifted});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    const std::string part = TestServer::content(0, 1000);
    writeFile(file, part);
    const auto [target, status] = GENERATE(table<std::string, long>({
            {"/ignore", 200},
            {"/shifted", 206},
            {"/missing", 404},
    }));

    const TransferResult result = engine.fetch({.id = 1, .url = server.url(target), .file = file, .resume_from = 1000});

    CHECK(result.end == TransferEnd::Failed);
    CHECK(result.status == status);
    CHECK(result.file_size == 1000);
    CHECK_FALSE(result.error.empty());
    CHECK(readFile(file) == part);
}

TEST_CASE("A file without the size to resume from is not changed") {
    TestServer server;
    server.serve("/data", {.size = 5000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    writeFile(file, TestServer::content(0, 999));

    const TransferResult result =
            engine.fetch({.id = 1, .url = server.url("/data"), .file = file, .resume_from = 1000});

    CHECK(result.end == TransferEnd::Failed);
    CHECK(result.status == 0);
    CHECK(result.file_size == 999);
    CHECK_FALSE(result.error.empty());
}

TEST_CASE("A 404 is a failure and creates no file") {
    const TestServer server;
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"missing");

    const TransferResult result = engine.fetch({.id = 1, .url = server.url("/missing"), .file = file});

    CHECK(result.end == TransferEnd::Failed);
    CHECK(result.status == 404);
    CHECK(result.file_size == 0);
    CHECK(result.error.contains("404"));
    CHECK_FALSE(std::filesystem::exists(file));
}

TEST_CASE("A refused connection is a failure") {
    asio::io_context context;
    // Bound but not listening: the port refuses connections and no other program can take it.
    asio::ip::tcp::socket socket(context, asio::ip::tcp::v4());
    socket.bind({asio::ip::address_v4::loopback(), 0});
    const TempDir directory;
    Engine engine;

    const TransferResult result =
            engine.fetch({.id = 1,
                          .url = std::format("http://127.0.0.1:{}/", socket.local_endpoint().port()),
                          .file = directory.file(u8"refused")});

    CHECK(result.end == TransferEnd::Failed);
    CHECK(result.status == 0);
    CHECK_FALSE(result.error.empty());
}

TEST_CASE("A file that cannot be opened ends the transfer with a message that names it") {
    TestServer server;
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"no-such-directory") / u8"ファイル.bin";
    server.serve("/data", {.size = GENERATE(uint64_t{5000}, uint64_t{0})});

    const TransferResult result = engine.fetch({.id = 1, .url = server.url("/data"), .file = file});

    CHECK(result.end == TransferEnd::Failed);
    CHECK(result.file_size == 0);
    const std::u8string name = u8"ファイル.bin";
    CHECK(result.error.contains(std::string(name.begin(), name.end())));
}

TEST_CASE("A compressed body is saved as the server sends it") {
    TestServer server;
    server.serveRaw("/gzip", compressed("gzip"));
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"compressed");

    const TransferResult result = engine.fetch({.id = 1, .url = server.url("/gzip"), .file = file});

    CHECK(result.end == TransferEnd::Complete);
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
    // An empty string asks for every encoding that this libcurl can decode.
    REQUIRE(curl_easy_setopt(easy.get(), CURLOPT_ACCEPT_ENCODING, "") == CURLE_OK);
    curl_easy_setopt(easy.get(), CURLOPT_WRITEFUNCTION, &appendBody);
    curl_easy_setopt(easy.get(), CURLOPT_WRITEDATA, &body);

    REQUIRE(curl_easy_perform(easy.get()) == CURLE_OK);

    CHECK(body == TestServer::decodedText());
}

TEST_CASE("Progress is reported at most every 100 ms") {
    TestServer server;
    server.serve("/data", {.size = 200000, .chunk = 5000, .delay = std::chrono::milliseconds(10)});
    const TempDir directory;
    Engine engine;
    std::optional<TransferResult> result;
    std::vector<uint64_t> sizes;

    const auto started = std::chrono::steady_clock::now();
    engine.start({.id = 1, .url = server.url("/data"), .file = directory.file(u8"slow")}, result,
                 [&](uint64_t size) { sizes.push_back(size); });
    engine.run();
    const auto elapsed = std::chrono::steady_clock::now() - started;

    REQUIRE(result.has_value());
    CHECK(result->end == TransferEnd::Complete);
    REQUIRE(sizes.size() >= 2);
    CHECK(sizes.size() <= static_cast<size_t>(elapsed / std::chrono::milliseconds(100)) + 1);
    CHECK(std::ranges::adjacent_find(sizes, std::greater_equal<>{}) == sizes.end());
    CHECK(sizes.back() <= 200000);
}

TEST_CASE("Cancelling ends the transfer with the file closed") {
    TestServer server;
    server.serve("/data", {.size = 1000000, .stall_at = 50000});
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"cancelled");
    std::optional<TransferResult> result;

    engine.start({.id = 7, .url = server.url("/data"), .file = file}, result,
                 [&](uint64_t) { engine.http->cancel(7); });
    engine.run();

    REQUIRE(result.has_value());
    CHECK(result->end == TransferEnd::Cancelled);
    CHECK(result->error.empty());
    CHECK(result->file_size > 0);
    CHECK(readFile(file) == TestServer::content(0, result->file_size));
    CHECK(std::filesystem::remove(file));
}

TEST_CASE("Destroying the thread cancels running and queued transfers") {
    TestServer server;
    server.serve("/data", {.size = 1000000, .stall_at = 50000});
    server.serve("/silent", {.size = 10, .stall_at = 0});
    const TempDir directory;
    Engine engine;
    std::vector<std::optional<TransferResult>> results(5);
    int running = 0;

    for (uint64_t i = 0; i < 4; ++i) {
        engine.start({.id = i, .url = server.url("/data"), .file = directory.file(u8"running") += std::to_string(i)},
                     results[static_cast<size_t>(i)], [&, reported = false](uint64_t) mutable {
                         if (std::exchange(reported, true) || ++running < 4) return;
                         // The HTTP thread may not have seen this one when the destructor runs. It cannot complete.
                         engine.start({.id = 4, .url = server.url("/silent"), .file = directory.file(u8"queued")},
                                      results[4]);
                         asio::post(engine.context, [&] { engine.http.reset(); });
                     });
    }
    engine.run();

    for (const auto& result : results) {
        REQUIRE(result.has_value());
        CHECK(result->end == TransferEnd::Cancelled);
    }
    for (uint64_t i = 0; i < 4; ++i) {
        CHECK(std::filesystem::remove(directory.file(u8"running") += std::to_string(i)));
    }
}

TEST_CASE("A waiting coroutine is destroyed with the execution context") {
    TestServer server;
    server.serve("/data", {.size = 1000000, .stall_at = 50000});
    const TempDir directory;
    std::optional<TransferResult> result;
    const auto captured = std::make_shared<int>(0);
    {
        Engine engine;
        engine.start({.id = 1, .url = server.url("/data"), .file = directory.file(u8"abandoned")}, result,
                     [&engine, captured](uint64_t) { engine.context.stop(); });
        engine.context.run_for(std::chrono::seconds(10));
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
#ifdef _WIN32
    CHECK(protocols == std::vector<std::string_view>{"http", "https"});
    REQUIRE(info->ssl_version != nullptr);
    CHECK(std::string_view(info->ssl_version).starts_with("Schannel"));
#else
    CHECK(protocols == std::vector<std::string_view>{"http"});
#endif
    CHECK((info->features & CURL_VERSION_LIBZ) != 0);
    CHECK((info->features & CURL_VERSION_BROTLI) != 0);
    CHECK((info->features & CURL_VERSION_HTTP2) != 0);
    // zstd is not built. libcurl would take one installed on the build machine.
    CHECK((info->features & CURL_VERSION_ZSTD) == 0);
}
