#include "support/test_server.h"

#include <algorithm>
#include <array>
#include <asio/buffer.hpp>
#include <asio/as_tuple.hpp>
#include <asio/post.hpp>
#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/read.hpp>
#include <asio/read_until.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <asio/write.hpp>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/mutex.h"
#include "model/messages.h"

namespace dwso::testing {
namespace {

using asio::ip::tcp;
using namespace std::string_view_literals;

// TestServer::decodedText() as gzip, as brotli and as zstd, made once with other programs.
constexpr std::string_view kGzipBody =
        "\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x0a\x73\x54\x48\xcb\xcc\x49\x55\xc8\x2c\x56\x28\x4e\x2c\x4b"
        "\x4d\x51\x28\xcf\x2c\xc9\x50\x28\xc9\x48\x55\x48\xaa\x2c\x49\x2d\x56\x28\xc9\x48\x2c\x01\x73\x8b"
        "\x53\x8b\xca\x52\x8b\x14\x8a\x4b\xf2\x8b\x52\x8b\xf5\xb8\x1c\x47\xb5\x8d\x6a\x1b\xd5\x36\xaa\x0d"
        "\x59\x1b\x00\x79\x2e\xb8\xda\x4c\x04\x00\x00"sv;
constexpr std::string_view kBrotliBody =
        "\x1b\x4b\x04\x40\x1d\x09\x36\x4e\x72\x0f\xe6\x8e\x46\xa8\xf4\x56\x08\x12\xa3\xd3\x20\x65\x73\x74"
        "\x0b\x2d\x0f\x36\xe0\xc0\xa1\x80\x02\xc4\xc1\xfd\x72\xd1\x3a\x24\xa2\xe1\xa4\xaf\x3c\xf5\x37\x63"
        "\xe9\x1b\xd0\xd4\xe9\x4c\x3a\x7f\x0e\x00"sv;
constexpr std::string_view kZstdBody =
        "\x28\xb5\x2f\xfd\x60\x4c\x03\xb5\x01\x00\x22\x83\x0a\x10\xc0\xeb\x68\x4b\x86\x51\x2b\x9c\x8d\xd6"
        "\xa3\x38\x70\x6c\x61\x01\x20\xdc\x88\xf2\x45\x27\xf4\x73\x58\xf6\xce\x45\x6a\xcb\x5a\x9e\x6a\x71"
        "\x1a\xef\xaf\x3e\x67\x2a\x02\x02\x00\x12\x68\xf5\xeb\x44\x98\x64"sv;

constexpr size_t kErrorPageSize = 100;

char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool sameName(std::string_view a, std::string_view b) { return std::ranges::equal(a, b, {}, lowerAscii, lowerAscii); }

std::optional<std::string> valueOf(const std::vector<Header>& headers, std::string_view name) {
    const auto found = std::ranges::find_if(headers, [&](const Header& header) { return sameName(header.name, name); });
    if (found == headers.end()) return std::nullopt;
    return found->value;
}

std::optional<uint64_t> number(std::string_view text) {
    uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

std::string percentDecoded(std::string_view text) {
    std::string decoded;
    for (size_t i = 0; i < text.size(); ++i) {
        unsigned code = 0;
        if (text[i] == '%' && i + 2 < text.size() &&
            std::from_chars(text.data() + i + 1, text.data() + i + 3, code, 16).ptr == text.data() + i + 3) {
            decoded += static_cast<char>(code);
            i += 2;
        } else {
            decoded += text[i];
        }
    }
    return decoded;
}

// The request line and the headers, without the body, which no request of a download has.
SeenRequest readRequest(std::string_view head, size_t connection) {
    SeenRequest request{.method = {}, .target = {}, .headers = {}, .connection = connection};
    const size_t line_end = head.find("\r\n");
    const std::string_view line = head.substr(0, line_end);
    const size_t first = line.find(' ');
    const size_t last = line.rfind(' ');
    if (first == std::string_view::npos || last == first) return request;
    request.method = line.substr(0, first);
    request.target = line.substr(first + 1, last - first - 1);
    for (size_t at = line_end + 2; at < head.size();) {
        const size_t end = head.find("\r\n", at);
        const std::string_view field = head.substr(at, end - at);
        at = end + 2;
        const size_t colon = field.find(':');
        if (colon == std::string_view::npos) continue;
        std::string_view value = field.substr(colon + 1);
        while (value.starts_with(' ') || value.starts_with('\t')) value.remove_prefix(1);
        while (value.ends_with(' ') || value.ends_with('\t')) value.remove_suffix(1);
        request.headers.push_back({.name = std::string(field.substr(0, colon)), .value = std::string(value)});
    }
    return request;
}

std::string_view reason(int status) {
    switch (status) {
        case 200: return "OK";
        case 206: return "Partial Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 303: return "See Other";
        case 307: return "Temporary Redirect";
        case 308: return "Permanent Redirect";
        case 401: return "Unauthorized";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 416: return "Range Not Satisfiable";
        default: return "Status";
    }
}

bool isRedirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

// What is sent for one request.
struct Response {
    int status = 200;
    std::vector<Header> headers;
    // The body is `page`, or else the bytes of the resource from begin up to end.
    std::string page{};
    uint64_t begin = 0;
    uint64_t end = 0;
    bool chunked = false;
};

// Whether the If-Range of the request, if it has one, names the version that the resource is.
bool sameVersion(const Resource& resource, const SeenRequest& request) {
    const auto if_range = request.header("if-range");
    if (!if_range) return true;
    const bool weak = if_range->starts_with("W/");
    return (!weak && valueOf(resource.headers, "etag") == *if_range) ||
           valueOf(resource.headers, "last-modified") == *if_range;
}

Response respond(const Resource& resource, const SeenRequest& request, size_t get_number) {
    const bool head = request.method == "HEAD";
    int status = head ? resource.head_status : 200;
    if (!head && get_number < resource.get_statuses.size() && resource.get_statuses[get_number] != 0) {
        status = resource.get_statuses[get_number];
    }
    if (!resource.location.empty() && status == 200) status = 302;

    Response response{.status = status, .headers = resource.headers};
    const auto length = [&](uint64_t size) {
        response.headers.push_back({.name = "Content-Length", .value = std::to_string(size)});
    };
    if (status != 200) {
        if (isRedirect(status)) {
            if (!resource.location.empty()) {
                response.headers.push_back({.name = "Location", .value = resource.location});
            }
            length(0);
        } else {
            length(kErrorPageSize);
            if (!head) response.page = std::string(kErrorPageSize, 'E');
        }
        return response;
    }

    if (resource.accept_ranges) response.headers.push_back({.name = "Accept-Ranges", .value = "bytes"});
    if (head) {
        if (resource.send_length) length(resource.size);
        return response;
    }

    uint64_t begin = 0;
    std::optional<uint64_t> asked;
    if (const auto range = request.header("range");
        range && range->starts_with("bytes=") && range->ends_with('-') && resource.range != Resource::Range::Ignore) {
        asked = number(std::string_view(*range).substr(6, range->size() - 7));
    }
    if (asked && sameVersion(resource, request)) {
        begin = *asked + (resource.range == Resource::Range::Shifted ? 1 : 0);
        if (begin >= resource.size) {
            response.status = 416;
            response.headers.push_back({.name = "Content-Range", .value = std::format("bytes */{}", resource.size)});
            length(0);
            return response;
        }
        response.status = 206;
        if (resource.range != Resource::Range::NoContentRange) {
            response.headers.push_back(
                    {.name = "Content-Range",
                     .value = std::format("bytes {}-{}/{}", begin, resource.size - 1, resource.size)});
        }
    }
    response.begin = begin;
    response.end = resource.size;
    response.chunked = !resource.send_length;
    if (response.chunked) {
        response.headers.push_back({.name = "Transfer-Encoding", .value = "chunked"});
    } else {
        length(response.end - response.begin);
    }
    return response;
}

std::string headText(const Response& response) {
    std::string text = std::format("HTTP/1.1 {} {}\r\n", response.status, reason(response.status));
    for (const Header& header : response.headers) text += std::format("{}: {}\r\n", header.name, header.value);
    return text + "\r\n";
}

asio::awaitable<void> write(tcp::socket& socket, std::string_view bytes) {
    co_await asio::async_write(socket, asio::buffer(bytes), asio::use_awaitable);
}

// Sends nothing until the client closes the connection, which ends this with an exception.
asio::awaitable<void> hold(tcp::socket& socket) {
    std::array<char, 1024> ignored{};
    for (;;) co_await socket.async_read_some(asio::buffer(ignored), asio::use_awaitable);
}

}  // namespace

std::optional<std::string> SeenRequest::header(std::string_view name) const { return valueOf(headers, name); }

size_t SeenRequest::count(std::string_view name) const {
    return static_cast<size_t>(
            std::ranges::count_if(headers, [&](const Header& header) { return sameName(header.name, name); }));
}

TestServer::TestServer() : acceptor_(context_, tcp::endpoint(asio::ip::address_v4::loopback(), 0)) {
    asio::co_spawn(context_, accept(), asio::detached);
    thread_ = std::thread([this] { context_.run(); });
}

TestServer::~TestServer() {
    context_.stop();
    thread_.join();
}

std::string TestServer::url(std::string_view target) const {
    return std::format("http://127.0.0.1:{}{}", port(), target);
}

uint16_t TestServer::port() const { return acceptor_.local_endpoint().port(); }

void TestServer::serve(std::string path, Resource resource) {
    const MutexLock lock(mutex_);
    entries_.insert_or_assign(std::move(path), Entry{.resource = std::move(resource), .raw = std::nullopt});
}

void TestServer::serveRaw(std::string path, std::string bytes, bool hold) {
    const MutexLock lock(mutex_);
    entries_.insert_or_assign(std::move(path), Entry{.resource = {}, .raw = std::move(bytes), .hold = hold});
}

void TestServer::resume() {
    asio::post(context_, [this] {
        ++resumes_;
        resumed_.cancel();
    });
}

std::vector<SeenRequest> TestServer::requests() const {
    const MutexLock lock(mutex_);
    return requests_;
}

size_t TestServer::peakGets() const {
    const MutexLock lock(mutex_);
    return peak_gets_;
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
    if (encoding == "br") return kBrotliBody;
    if (encoding == "zstd") return kZstdBody;
    return kGzipBody;
}

std::string TestServer::decodedText() {
    std::string text;
    for (int i = 0; i < 20; ++i) text += "A file is saved with the bytes that the server stores.\n";
    return text;
}

std::optional<TestServer::Answer> TestServer::record(SeenRequest request) {
    std::string_view path = request.target;
    if (const size_t scheme = path.find("://"); !path.starts_with('/') && scheme != std::string_view::npos) {
        const size_t slash = path.find('/', scheme + 3);
        path = slash == std::string_view::npos ? std::string_view("/") : path.substr(slash);
    }
    const std::string_view without_query = path.substr(0, path.find('?'));
    const MutexLock lock(mutex_);
    auto found = entries_.find(path);
    if (found == entries_.end()) found = entries_.find(without_query);
    if (found == entries_.end()) found = entries_.find(percentDecoded(without_query));
    const bool get = request.method == "GET";
    requests_.push_back(std::move(request));
    if (found == entries_.end()) return std::nullopt;
    Answer answer{.entry = found->second, .get_number = found->second.gets};
    if (get) ++found->second.gets;
    return answer;
}

void TestServer::countGet(int change) {
    const MutexLock lock(mutex_);
    gets_ = static_cast<size_t>(static_cast<int>(gets_) + change);
    peak_gets_ = std::max(peak_gets_, gets_);
}

asio::awaitable<void> TestServer::accept() {
    for (size_t connection = 1;; ++connection) {
        tcp::socket socket = co_await acceptor_.async_accept(asio::use_awaitable);
        asio::co_spawn(context_, converse(std::move(socket), connection), asio::detached);
    }
}

// An error, such as the client closing the connection, ends the coroutine with an exception that is discarded.
asio::awaitable<void> TestServer::converse(tcp::socket socket, size_t connection) {
    // Counts a GET from its arrival to the last bytes of its answer. Those are counted as sent before they are, so
    // that a client which asks again on receiving them is not counted twice.
    struct Get {
        TestServer* server = nullptr;
        void end() {
            if (server) std::exchange(server, nullptr)->countGet(-1);
        }
        ~Get() { end(); }
    };

    std::string buffer;
    for (;;) {
        const size_t length =
                co_await asio::async_read_until(socket, asio::dynamic_buffer(buffer), "\r\n\r\n", asio::use_awaitable);
        const SeenRequest request = readRequest(std::string_view(buffer).substr(0, length - 2), connection);
        buffer.erase(0, length);
        const bool head = request.method == "HEAD";
        const std::optional<Answer> answer = record(request);
        Get get;
        if (request.method == "GET") {
            countGet(1);
            get.server = this;
        }

        if (!answer) {
            Response missing{.status = 404,
                             .headers = {{.name = "Content-Length", .value = std::to_string(kErrorPageSize)}}};
            if (!head) missing.page = std::string(kErrorPageSize, 'E');
            get.end();
            co_await write(socket, headText(missing) + missing.page);
            continue;
        }
        const Resource& resource = answer->entry.resource;
        if (answer->entry.raw) {
            if (!answer->entry.hold) get.end();
            co_await write(socket, *answer->entry.raw);
            if (answer->entry.hold) co_await hold(socket);
            break;
        }

        const Response response = respond(resource, request, answer->get_number);
        const uint64_t body_size = response.page.empty() ? response.end - response.begin : response.page.size();
        if (body_size == 0 && !response.chunked) get.end();
        co_await write(socket, headText(response));

        // Positions in the body where it stops.
        const uint64_t stall_at = std::min(resource.stall_at.value_or(body_size), body_size);
        const uint64_t cut_at = std::min(resource.cut_at.value_or(body_size), body_size);
        uint64_t send = std::min(stall_at, cut_at);
        const uint64_t chunk = std::max<uint64_t>(resource.chunk, 1);
        size_t resumes_taken = 0;
        for (uint64_t position = 0; position < body_size;) {
            if (position == send) {
                if (!resource.resumable || send == cut_at) break;
                while (resumes_ == resumes_taken) co_await resumed_.async_wait(asio::as_tuple(asio::use_awaitable));
                ++resumes_taken;
                send = std::min({body_size, cut_at, send + stall_at});
            }
            const uint64_t next = std::min(send, position + chunk);
            std::string bytes =
                    response.page.empty()
                            ? content(response.begin + position, response.begin + next, resource.salt)
                            : response.page.substr(static_cast<size_t>(position), static_cast<size_t>(next - position));
            if (response.chunked) bytes = std::format("{:x}\r\n", bytes.size()) + bytes + "\r\n";
            position = next;
            if (position == body_size && !response.chunked) get.end();
            co_await write(socket, bytes);
        }
        if (cut_at < body_size && cut_at <= stall_at) break;
        if (send < body_size) co_await hold(socket);
        if (response.chunked) {
            get.end();
            co_await write(socket, "0\r\n\r\n");
        }
    }
    asio::error_code ignored;
    socket.shutdown(tcp::socket::shutdown_send, ignored);
}

}  // namespace dwso::testing
