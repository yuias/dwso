#include "test_server.h"

#include <algorithm>
#include <asio/buffer.hpp>
#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/read_until.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <asio/write.hpp>
#include <charconv>
#include <chrono>
#include <format>

namespace dwso::testing {
namespace {

using asio::ip::tcp;
using namespace std::string_view_literals;

// TestServer::decodedText() as gzip and as brotli, made once with another implementation.
constexpr std::string_view kGzipBody =
        "\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x0a\x73\x54\x48\xcb\xcc\x49\x55\xc8\x2c\x56\x28\x4e\x2c\x4b"
        "\x4d\x51\x28\xcf\x2c\xc9\x50\x28\xc9\x48\x55\x48\xaa\x2c\x49\x2d\x56\x28\xc9\x48\x2c\x01\x73\x8b"
        "\x53\x8b\xca\x52\x8b\x14\x8a\x4b\xf2\x8b\x52\x8b\xf5\xb8\x1c\x47\xb5\x8d\x6a\x1b\xd5\x36\xaa\x0d"
        "\x59\x1b\x00\x79\x2e\xb8\xda\x4c\x04\x00\x00"sv;
constexpr std::string_view kBrotliBody =
        "\x1b\x4b\x04\x40\x1d\x09\x36\x4e\x72\x0f\xe6\x8e\x46\xa8\xf4\x56\x08\x12\xa3\xd3\x20\x65\x73\x74"
        "\x0b\x2d\x0f\x36\xe0\xc0\xa1\x80\x02\xc4\xc1\xfd\x72\xd1\x3a\x24\xa2\xe1\xa4\xaf\x3c\xf5\x37\x63"
        "\xe9\x1b\xd0\xd4\xe9\x4c\x3a\x7f\x0e\x00"sv;

// The number that follows key, or fallback when the key is absent.
uint64_t numberAfter(std::string_view text, std::string_view key, uint64_t fallback) {
    const size_t at = text.find(key);
    if (at == std::string_view::npos) return fallback;
    uint64_t value = fallback;
    std::from_chars(text.data() + at + key.size(), text.data() + text.size(), value);
    return value;
}

// An error, such as the client closing the connection, ends the coroutine with an exception that is discarded.
asio::awaitable<void> serve(tcp::socket socket, std::atomic<size_t>& requests) {
    std::string request;
    co_await asio::async_read_until(socket, asio::dynamic_buffer(request), "\r\n\r\n", asio::use_awaitable);
    ++requests;
    const std::string_view head = request;
    const size_t target_begin = head.find(' ') + 1;
    const std::string_view target = head.substr(target_begin, head.find(' ', target_begin) - target_begin);

    if (target == "/gzip" || target == "/br") {
        const std::string_view encoding = target.substr(1);
        const std::string_view body = TestServer::encodedBody(encoding);
        const std::string response = std::format(
                "HTTP/1.1 200 OK\r\nContent-Encoding: {}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                encoding, body.size(), body);
        co_await asio::async_write(socket, asio::buffer(response), asio::use_awaitable);
        co_return;
    }

    std::string header;
    uint64_t begin = 0;
    uint64_t end = 0;
    if (target.starts_with("/redirect?")) {
        header = std::format("HTTP/1.1 302 Found\r\nLocation: /data?{}\r\nContent-Length: 0\r\n",
                             target.substr(target.find('?') + 1));
    } else if (target.starts_with("/data?")) {
        const uint64_t size = numberAfter(target, "size=", 0);
        end = size;
        const bool ranged =
                head.find("\r\nRange: bytes=") != std::string_view::npos && !target.contains("range=ignore");
        if (ranged) {
            begin = numberAfter(head, "\r\nRange: bytes=", 0);
            if (target.contains("range=shifted")) ++begin;
        }
        if (ranged && begin >= size) {
            begin = end = 0;
            header = std::format("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */{}\r\n", size);
        } else if (ranged) {
            header = std::format("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {}-{}/{}\r\n", begin, size - 1,
                                 size);
        } else {
            header = "HTTP/1.1 200 OK\r\n";
        }
        header += std::format("Content-Length: {}\r\n", end - begin);
    } else {
        end = 100;  // a body that must not end up in a file
        header = "HTTP/1.1 404 Not Found\r\nContent-Length: 100\r\n";
    }
    header += "Connection: close\r\n\r\n";
    co_await asio::async_write(socket, asio::buffer(header), asio::use_awaitable);

    const uint64_t chunk = numberAfter(target, "chunk=", 65536);
    const uint64_t salt = numberAfter(target, "salt=", 0);
    const std::chrono::milliseconds delay(numberAfter(target, "delay=", 0));
    const uint64_t stall_at = begin + numberAfter(target, "stall=", end);
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (uint64_t position = begin; position < std::min(end, stall_at);) {
        const uint64_t next = std::min({end, stall_at, position + chunk});
        const std::string body = TestServer::content(position, next, salt);
        co_await asio::async_write(socket, asio::buffer(body), asio::use_awaitable);
        position = next;
        if (delay.count() > 0) {
            timer.expires_after(delay);
            co_await timer.async_wait(asio::use_awaitable);
        }
    }
    if (stall_at < end) {
        // Holds the connection open until the server is destroyed.
        timer.expires_at(asio::steady_timer::time_point::max());
        co_await timer.async_wait(asio::use_awaitable);
    }
}

}  // namespace

TestServer::TestServer() : acceptor_(context_, tcp::endpoint(asio::ip::address_v4::loopback(), 0)) {
    asio::co_spawn(context_, accept(), asio::detached);
    thread_ = std::thread([this] { context_.run(); });
}

TestServer::~TestServer() {
    context_.stop();
    thread_.join();
}

std::string TestServer::url(std::string_view target) const {
    return std::format("http://127.0.0.1:{}{}", acceptor_.local_endpoint().port(), target);
}

std::string TestServer::content(uint64_t begin, uint64_t end, uint64_t salt) {
    std::string bytes(static_cast<size_t>(end - begin), '\0');
    for (size_t i = 0; i < bytes.size(); ++i) {
        // Mixes higher bits in, so that a part that is shifted by 256 or 65536 bytes does not look right.
        const uint64_t position = begin + i;
        bytes[i] = static_cast<char>((position * 31 + (position >> 8) + (position >> 16) + salt * 41) & 0xff);
    }
    return bytes;
}

std::string_view TestServer::encodedBody(std::string_view encoding) {
    return encoding == "br" ? kBrotliBody : kGzipBody;
}

std::string TestServer::decodedText() {
    std::string text;
    for (int i = 0; i < 20; ++i) text += "A file is saved with the bytes that the server stores.\n";
    return text;
}

asio::awaitable<void> TestServer::accept() {
    for (;;) {
        tcp::socket socket = co_await acceptor_.async_accept(asio::use_awaitable);
        asio::co_spawn(context_, serve(std::move(socket), requests_), asio::detached);
    }
}

}  // namespace dwso::testing
