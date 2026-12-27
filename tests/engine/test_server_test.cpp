#include <algorithm>
#include <array>
#include <asio/buffer.hpp>
#include <asio/error.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/read_until.hpp>
#include <asio/write.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "support/test_server.h"

namespace {

using asio::ip::tcp;
using dwso::testing::Resource;
using dwso::testing::SeenRequest;
using dwso::testing::TestServer;
using Clock = std::chrono::steady_clock;

struct Reply {
    std::string status_line;
    std::map<std::string, std::string> headers;  // the names as they were sent
    std::string body;

    int status() const { return std::stoi(status_line.substr(9, 3)); }
    std::optional<std::string> header(const std::string& name) const {
        const auto found = headers.find(name);
        return found == headers.end() ? std::nullopt : std::optional(found->second);
    }
};

// A connection to the server that shows what arrives byte for byte.
class Client {
public:
    explicit Client(const TestServer& server) { socket_.connect({asio::ip::address_v4::loopback(), server.port()}); }

    void send(const std::string& method, const std::string& target, const std::string& headers = {}) {
        asio::write(socket_,
                    asio::buffer(std::format("{} {} HTTP/1.1\r\nHost: test\r\n{}\r\n", method, target, headers)));
    }

    // False when nothing more arrives within the time, or the connection has ended.
    bool more(std::chrono::milliseconds limit = std::chrono::seconds(5)) {
        std::array<char, 65536> bytes{};
        std::optional<size_t> read;
        socket_.async_read_some(asio::buffer(bytes), [&](const asio::error_code& error, size_t count) {
            if (error && error != asio::error::operation_aborted) closed_ = true;
            if (!error) read = count;
        });
        context_.restart();
        context_.run_for(limit);
        if (!context_.stopped()) {
            socket_.cancel();
            context_.run();
        }
        if (!read) return false;
        buffer_.append(bytes.data(), *read);
        return true;
    }

    std::string take(size_t size) {
        while (buffer_.size() < size) REQUIRE(more());
        std::string bytes = buffer_.substr(0, size);
        buffer_.erase(0, size);
        return bytes;
    }

    std::string line() {
        size_t end = 0;
        while ((end = buffer_.find("\r\n")) == std::string::npos) REQUIRE(more());
        return take(end + 2).substr(0, end);
    }

    Reply headerBlock() {
        Reply reply{.status_line = line(), .headers = {}, .body = {}};
        for (std::string field = line(); !field.empty(); field = line()) {
            const size_t colon = field.find(": ");
            REQUIRE(colon != std::string::npos);
            reply.headers.emplace(field.substr(0, colon), field.substr(colon + 2));
        }
        return reply;
    }

    Reply receive(bool head = false) {
        Reply reply = headerBlock();
        if (head) return reply;
        if (reply.header("Transfer-Encoding") == "chunked") {
            for (;;) {
                const std::string size_line = line();
                size_t size = 0;
                std::from_chars(size_line.data(), size_line.data() + size_line.size(), size, 16);
                if (size == 0) break;
                reply.body += take(size);
                CHECK(line().empty());
            }
            CHECK(line().empty());
        } else if (const auto length = reply.header("Content-Length")) {
            reply.body = take(std::stoul(*length));
        }
        return reply;
    }

    Reply get(const std::string& target, const std::string& headers = {}) {
        send("GET", target, headers);
        return receive();
    }

    Reply head(const std::string& target) {
        send("HEAD", target);
        return receive(true);
    }

    // Whether the server closes the connection without sending anything more.
    bool ends() { return !more() && closed_ && buffer_.empty(); }
    // Whether the connection stays open and silent for a moment.
    bool silent() { return !more(std::chrono::milliseconds(100)) && !closed_ && buffer_.empty(); }

private:
    asio::io_context context_;
    tcp::socket socket_{context_};
    std::string buffer_;
    bool closed_ = false;
};

TEST_CASE("The server answers a HEAD without a body and a GET with the bytes, on one connection") {
    TestServer server;
    server.serve("/a", {.size = 100000, .headers = {{"ETag", "\"v1\""}, {"X-Extra", "1"}}});
    server.serve("/b", {.size = 10, .salt = 1});
    Client client(server);

    const Reply head = client.head("/a");
    CHECK(head.status() == 200);
    CHECK(head.header("Content-Length") == "100000");
    CHECK(head.header("Accept-Ranges") == "bytes");
    CHECK(head.header("ETag") == "\"v1\"");
    CHECK(head.header("X-Extra") == "1");

    const Reply get = client.get("/a");
    CHECK(get.status() == 200);
    CHECK(get.header("Content-Length") == "100000");
    CHECK(get.header("ETag") == "\"v1\"");
    CHECK(get.body == TestServer::content(0, 100000));
    CHECK(client.get("/b").body == TestServer::content(0, 10, 1));
    CHECK(TestServer::content(0, 10) != TestServer::content(0, 10, 1));
    CHECK(client.silent());

    Client other(server);
    CHECK(other.get("/b").status() == 200);
    const std::vector<SeenRequest> seen = server.requests();
    REQUIRE(seen.size() == 4);
    CHECK(seen[0].method == "HEAD");
    CHECK(seen[0].target == "/a");
    CHECK(seen[1].method == "GET");
    CHECK(seen[1].connection == seen[0].connection);
    CHECK(seen[2].connection == seen[0].connection);
    CHECK(seen[3].connection != seen[0].connection);
    CHECK(server.peakGets() == 1);
}

TEST_CASE("The headers of a request are recorded in their order") {
    TestServer server;
    Client client(server);

    client.get("/x", "B: 2\r\nA:   1 \r\nb: 3\r\nEmpty:\r\n");

    const std::vector<SeenRequest> seen = server.requests();
    REQUIRE(seen.size() == 1);
    REQUIRE(seen[0].headers.size() == 5);
    CHECK(seen[0].headers[1] == dwso::Header{"B", "2"});
    CHECK(seen[0].headers[2] == dwso::Header{"A", "1"});
    CHECK(seen[0].header("a") == "1");
    CHECK(seen[0].header("empty") == "");
    CHECK_FALSE(seen[0].header("missing"));
    CHECK(seen[0].count("B") == 2);
}

TEST_CASE("Without ranges and without a length the answer says so") {
    TestServer server;
    server.serve("/a", {.size = 150000, .accept_ranges = false, .send_length = false, .chunk = 40000});
    Client client(server);

    const Reply head = client.head("/a");
    CHECK_FALSE(head.header("Content-Length"));
    CHECK_FALSE(head.header("Accept-Ranges"));

    const Reply get = client.get("/a");
    CHECK_FALSE(get.header("Content-Length"));
    CHECK(get.header("Transfer-Encoding") == "chunked");
    CHECK(get.body == TestServer::content(0, 150000));
    // The connection is usable afterwards.
    CHECK(client.head("/a").status() == 200);
}

TEST_CASE("A range is answered with the rest, and with 416 when there is none") {
    TestServer server;
    server.serve("/a", {.size = 1000});
    Client client(server);

    const Reply part = client.get("/a", "Range: bytes=600-\r\n");
    CHECK(part.status() == 206);
    CHECK(part.header("Content-Range") == "bytes 600-999/1000");
    CHECK(part.header("Content-Length") == "400");
    CHECK(part.body == TestServer::content(600, 1000));

    const std::string beyond = GENERATE("1000", "1001");
    const Reply none = client.get("/a", "Range: bytes=" + beyond + "-\r\n");
    CHECK(none.status() == 416);
    CHECK(none.header("Content-Range") == "bytes */1000");
    CHECK(none.body.empty());
}

TEST_CASE("A range can be ignored, shifted or left unnamed") {
    TestServer server;
    server.serve("/ignore", {.size = 1000, .range = Resource::Range::Ignore});
    server.serve("/shifted", {.size = 1000, .range = Resource::Range::Shifted});
    server.serve("/unnamed", {.size = 1000, .range = Resource::Range::NoContentRange});
    Client client(server);
    const std::string range = "Range: bytes=600-\r\n";

    const Reply whole = client.get("/ignore", range);
    CHECK(whole.status() == 200);
    CHECK(whole.body == TestServer::content(0, 1000));

    const Reply shifted = client.get("/shifted", range);
    CHECK(shifted.status() == 206);
    CHECK(shifted.header("Content-Range") == "bytes 601-999/1000");
    CHECK(shifted.body == TestServer::content(601, 1000));

    const Reply unnamed = client.get("/unnamed", range);
    CHECK(unnamed.status() == 206);
    CHECK_FALSE(unnamed.header("Content-Range"));
    CHECK(unnamed.body == TestServer::content(600, 1000));
}

TEST_CASE("If-Range is compared with a strong ETag and with Last-Modified") {
    TestServer server;
    const std::string modified = "Wed, 21 Oct 2015 07:28:00 GMT";
    server.serve("/a", {.size = 100, .headers = {{"ETag", "\"v1\""}, {"Last-Modified", modified}}});
    server.serve("/weak", {.size = 100, .headers = {{"ETag", "W/\"v1\""}}});
    Client client(server);
    const auto status = [&](const std::string& path, const std::string& validator) {
        return client.get(path, "Range: bytes=10-\r\nIf-Range: " + validator + "\r\n").status();
    };

    CHECK(status("/a", "\"v1\"") == 206);
    CHECK(status("/a", modified) == 206);
    CHECK(status("/a", "\"v2\"") == 200);
    CHECK(status("/a", "Thu, 22 Oct 2015 07:28:00 GMT") == 200);
    CHECK(status("/weak", "W/\"v1\"") == 200);
}

TEST_CASE("The first GETs have the statuses of the list, and the HEAD its own") {
    TestServer server;
    server.serve("/a", {.size = 10, .get_statuses = {500, 0, 401}, .head_status = 405});
    Client client(server);

    const Reply head = client.head("/a");
    CHECK(head.status() == 405);
    CHECK(head.header("Content-Length") == "100");

    const Reply first = client.get("/a");
    CHECK(first.status() == 500);
    CHECK(first.body == std::string(100, 'E'));
    CHECK(client.get("/a").body == TestServer::content(0, 10));
    CHECK(client.get("/a").status() == 401);
    CHECK(client.get("/a").status() == 200);
    CHECK(client.head("/a").status() == 405);

    // What is served again starts over.
    server.serve("/a", {.size = 20, .get_statuses = {404}});
    CHECK(client.get("/a").status() == 404);
    CHECK(client.get("/a").body == TestServer::content(0, 20));
}

TEST_CASE("A location redirects HEAD and GET") {
    TestServer server;
    server.serve("/found", {.location = "/target"});
    server.serve("/other", {.get_statuses = {307}, .head_status = 301, .location = "http://example.invalid/x"});
    server.serve("/nowhere", {.get_statuses = {303}, .head_status = 308});
    Client client(server);

    const Reply head = client.head("/found");
    CHECK(head.status() == 302);
    CHECK(head.header("Location") == "/target");
    const Reply get = client.get("/found");
    CHECK(get.status() == 302);
    CHECK(get.header("Location") == "/target");
    CHECK(get.body.empty());

    CHECK(client.head("/other").status() == 301);
    CHECK(client.get("/other").status() == 307);
    CHECK(client.get("/other").header("Location") == "http://example.invalid/x");

    const Reply nowhere = client.head("/nowhere");
    CHECK(nowhere.status() == 308);
    CHECK_FALSE(nowhere.header("Location"));
    CHECK(client.get("/nowhere").status() == 303);
}

TEST_CASE("An unknown path is answered with 404 and a body, and the connection stays") {
    TestServer server;
    server.serve("/a", {.size = 5});
    Client client(server);

    const Reply missing = client.get("/missing");
    CHECK(missing.status() == 404);
    CHECK(missing.body == std::string(100, 'E'));
    CHECK(client.head("/missing").status() == 404);
    CHECK(client.get("/a").status() == 200);
}

TEST_CASE("A path is found with or without its query, decoded, and in an absolute URL") {
    TestServer server;
    server.serve("/a", {.size = 5});
    server.serve("/q?x=1", {.size = 6});
    server.serve("/ファイル 1", {.size = 7});
    Client client(server);

    CHECK(client.get("/a?anything=1").body.size() == 5);
    CHECK(client.get("/q?x=1").body.size() == 6);
    CHECK(client.get("/q?x=2").status() == 404);
    CHECK(client.get("/%E3%83%95%E3%82%A1%E3%82%A4%E3%83%AB%201").body.size() == 7);
    CHECK(client.get("http://no-such-host.invalid:81/a").body.size() == 5);
    CHECK(server.requests().back().target == "http://no-such-host.invalid:81/a");
}

TEST_CASE("A delay is waited after each chunk and before each answer") {
    TestServer server;
    server.serve("/body", {.size = 400, .chunk = 100, .delay = std::chrono::milliseconds(20)});
    server.serve("/head", {.size = 1, .header_delay = std::chrono::milliseconds(60)});
    Client client(server);

    auto started = Clock::now();
    CHECK(client.get("/body").body == TestServer::content(0, 400));
    CHECK(Clock::now() - started >= std::chrono::milliseconds(50));

    started = Clock::now();
    CHECK(client.head("/head").status() == 200);
    CHECK(Clock::now() - started >= std::chrono::milliseconds(50));
}

TEST_CASE("A stalled body stops and the connection stays open") {
    TestServer server;
    server.serve("/a", {.size = 1000, .stall_at = 300});
    Client client(server);

    client.send("GET", "/a");
    CHECK(client.headerBlock().header("Content-Length") == "1000");
    CHECK(client.take(300) == TestServer::content(0, 300));
    CHECK(client.silent());
}

TEST_CASE("The place of a stall or a cut counts from the first byte of the answer") {
    TestServer server;
    server.serve("/a", {.size = 1000, .cut_at = 300});
    server.serve("/chunked", {.size = 1000, .send_length = false, .cut_at = 0});
    Client client(server);

    client.send("GET", "/a", "Range: bytes=500-\r\n");
    CHECK(client.headerBlock().header("Content-Length") == "500");
    CHECK(client.take(300) == TestServer::content(500, 800));
    CHECK(client.ends());

    Client second(server);
    second.send("GET", "/chunked");
    CHECK(second.headerBlock().status() == 200);
    CHECK(second.ends());
}

TEST_CASE("Raw bytes are sent, and the connection is closed or held") {
    TestServer server;
    server.serveRaw("/closed", "not HTTP at all");
    server.serveRaw("/held", "HTTP/1.1 200", true);
    server.serveRaw("/silent", "", true);

    Client closed(server);
    closed.send("GET", "/closed");
    CHECK(closed.take(15) == "not HTTP at all");
    CHECK(closed.ends());

    Client held(server);
    held.send("HEAD", "/held");
    CHECK(held.take(12) == "HTTP/1.1 200");
    CHECK(held.silent());

    Client silent(server);
    silent.send("GET", "/silent");
    CHECK(silent.silent());
}

TEST_CASE("The most GETs at the same time are counted") {
    TestServer server;
    server.serve("/stall", {.size = 10, .stall_at = 5});
    server.serve("/a", {.size = 10});

    Client first(server);
    first.send("GET", "/stall");
    first.headerBlock();
    CHECK(server.peakGets() == 1);
    Client second(server);
    second.send("GET", "/stall");
    second.headerBlock();
    CHECK(server.peakGets() == 2);
    Client third(server);
    third.send("HEAD", "/a");
    third.headerBlock();
    CHECK(server.peakGets() == 2);
}

TEST_CASE("The compressed bodies are those of the text") {
    CHECK(TestServer::encodedBody("gzip").starts_with("\x1f\x8b"));
    CHECK(TestServer::encodedBody("br") != TestServer::encodedBody("gzip"));
    CHECK(TestServer::decodedText().size() == 1100);
}

}  // namespace
