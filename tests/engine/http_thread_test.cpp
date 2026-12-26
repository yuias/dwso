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
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "test_server.h"

namespace {

using dwso::HttpThread;
using dwso::TransferEnd;
using dwso::TransferRequest;
using dwso::TransferResult;
using dwso::testing::TestServer;

// A directory with a name outside ASCII, because downloads go to such paths too.
class TempDir {
public:
    TempDir() : path_(std::filesystem::temp_directory_path() / u8"dwso-テスト-") {
        path_ += std::to_string(std::random_device{}());
        std::filesystem::create_directory(path_);
    }
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    std::filesystem::path file(std::u8string_view name) const { return path_ / name; }

private:
    std::filesystem::path path_;
};

std::string readFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void writeFile(const std::filesystem::path& path, std::string_view bytes) {
    std::ofstream(path, std::ios::binary) << bytes;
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
    const TestServer server;
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"ファイル.bin");
    writeFile(file, "what was there before");

    const TransferResult result = engine.fetch({.id = 1, .url = server.url("/data?size=300000"), .file = file});

    CHECK(result.end == TransferEnd::Complete);
    CHECK(result.status == 200);
    CHECK(result.file_size == 300000);
    CHECK(result.error.empty());
    CHECK(readFile(file) == TestServer::content(0, 300000));
}

TEST_CASE("An empty resource creates an empty file") {
    const TestServer server;
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"empty");

    const TransferResult result = engine.fetch({.id = 1, .url = server.url("/data?size=0"), .file = file});

    CHECK(result.end == TransferEnd::Complete);
    CHECK(result.file_size == 0);
    CHECK(std::filesystem::exists(file));
}

TEST_CASE("A resumed transfer appends the rest, also after a redirect") {
    const TestServer server;
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    writeFile(file, TestServer::content(0, 100000));
    const std::string target = GENERATE("/data?size=300000", "/redirect?size=300000");

    const TransferResult result =
            engine.fetch({.id = 1, .url = server.url(target), .file = file, .resume_from = 100000});

    CHECK(result.end == TransferEnd::Complete);
    CHECK(result.status == 206);
    CHECK(result.file_size == 300000);
    CHECK(readFile(file) == TestServer::content(0, 300000));
}

TEST_CASE("A resumed transfer leaves the file as it was when the response is not the rest of it") {
    const TestServer server;
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    const std::string part = TestServer::content(0, 1000);
    writeFile(file, part);
    const auto [target, status] = GENERATE(table<std::string, long>({
            {"/data?size=5000&range=ignore", 200},
            {"/data?size=5000&range=shifted", 206},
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
    const TestServer server;
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"part");
    writeFile(file, TestServer::content(0, 999));

    const TransferResult result =
            engine.fetch({.id = 1, .url = server.url("/data?size=5000"), .file = file, .resume_from = 1000});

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
    const TestServer server;
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"no-such-directory") / u8"ファイル.bin";
    const std::string size = GENERATE("5000", "0");

    const TransferResult result = engine.fetch({.id = 1, .url = server.url("/data?size=" + size), .file = file});

    CHECK(result.end == TransferEnd::Failed);
    CHECK(result.file_size == 0);
    const std::u8string name = u8"ファイル.bin";
    CHECK(result.error.contains(std::string(name.begin(), name.end())));
}

TEST_CASE("Progress is reported at most every 100 ms") {
    const TestServer server;
    const TempDir directory;
    Engine engine;
    std::optional<TransferResult> result;
    std::vector<uint64_t> sizes;

    const auto started = std::chrono::steady_clock::now();
    engine.start(
            {.id = 1, .url = server.url("/data?size=200000&chunk=5000&delay=10"), .file = directory.file(u8"slow")},
            result, [&](uint64_t size) { sizes.push_back(size); });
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
    const TestServer server;
    const TempDir directory;
    Engine engine;
    const auto file = directory.file(u8"cancelled");
    std::optional<TransferResult> result;

    engine.start({.id = 7, .url = server.url("/data?size=1000000&stall=50000"), .file = file}, result,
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
    const TestServer server;
    const TempDir directory;
    Engine engine;
    std::vector<std::optional<TransferResult>> results(5);
    int running = 0;

    for (uint64_t i = 0; i < 4; ++i) {
        engine.start(
                {.id = i,
                 .url = server.url("/data?size=1000000&stall=50000"),
                 .file = directory.file(u8"running") += std::to_string(i)},
                results[static_cast<size_t>(i)], [&, reported = false](uint64_t) mutable {
                    if (std::exchange(reported, true) || ++running < 4) return;
                    // The HTTP thread may not have seen this one when the destructor runs. It cannot complete.
                    engine.start(
                            {.id = 4, .url = server.url("/data?size=10&stall=0"), .file = directory.file(u8"queued")},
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
    const TestServer server;
    const TempDir directory;
    std::optional<TransferResult> result;
    const auto captured = std::make_shared<int>(0);
    {
        Engine engine;
        engine.start(
                {.id = 1, .url = server.url("/data?size=1000000&stall=50000"), .file = directory.file(u8"abandoned")},
                result, [&engine, captured](uint64_t) { engine.context.stop(); });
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
    // None of these libraries is built yet. libcurl would take the ones installed on the build machine.
    CHECK((info->features & (CURL_VERSION_LIBZ | CURL_VERSION_BROTLI | CURL_VERSION_ZSTD | CURL_VERSION_HTTP2)) == 0);
}
