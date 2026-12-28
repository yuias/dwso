#ifndef DWSO_TESTS_SUPPORT_TEST_SERVER_H_
#define DWSO_TESTS_SUPPORT_TEST_SERVER_H_

#include <asio/awaitable.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <asio/steady_timer.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "base/mutex.h"
#include "model/messages.h"

namespace dwso::testing {

// What the server has at a path. The bytes are computed from their position, see TestServer::content.
//
// Without a location and with a status of 200, a HEAD is answered with the length and no body, and a GET with the
// bytes. A GET with `Range: bytes=N-` is answered as `range` says, with 416 when there is nothing at N, and with the
// whole resource when it has an `If-Range` that is neither the strong `ETag` nor the `Last-Modified` of `headers`.
struct Resource {
    uint64_t size = 0;
    uint64_t salt = 0;              // another content, so that two resources can be told apart
    std::vector<Header> headers{};  // sent with every answer of the resource
    bool accept_ranges = true;      // whether `Accept-Ranges: bytes` is sent
    bool send_length = true;        // else the body is chunked, and no length is known
    enum class Range {
        Honour,
        Ignore,         // 200 with the whole resource
        Shifted,        // a part that starts one byte too late
        NoContentRange  // 206 without the header that says which part it is
    } range = Range::Honour;
    uint64_t chunk = 65536;              // bytes that are sent at a time
    std::optional<uint64_t> stall_at{};  // send that many bytes of a body, then nothing
    bool resumable = false;              // with stall_at: each resume() lets that many more bytes of the body go
    std::optional<uint64_t> cut_at{};    // send that many bytes of a body, then close the connection
    std::vector<int> get_statuses{};     // for the first GETs, before the resource itself is sent; 0: the resource
    int head_status = 200;
    std::string location{};  // where to redirect to; with a status that is no redirect, 302 is sent
};

struct SeenRequest {
    std::string method;
    std::string target;  // as it was sent
    std::vector<Header> headers;
    size_t connection;  // counts the connections from 1

    // The value of the header, compared without ASCII case; nothing when there is none.
    std::optional<std::string> header(std::string_view name) const;
    // How many headers of this name were sent.
    size_t count(std::string_view name) const;
};

// A small HTTP/1.1 server on 127.0.0.1 that runs on a thread of its own. Connections stay open between requests.
//
// The path of a request is looked up with its query and then without, also with `%xx` decoded. A request for an
// absolute URL, as a proxy gets it, is answered by the path of that URL. A path that was not given is answered with
// 404 and a body. The answers other than 200 and 206 to a GET, redirects aside, have a body of 100 bytes, which must
// not end up in a file.
class TestServer {
public:
    TestServer();
    ~TestServer();
    TestServer(const TestServer&) = delete;
    TestServer& operator=(const TestServer&) = delete;

    std::string url(std::string_view target) const;
    uint16_t port() const;

    // Adds or replaces what is at the path. A GET that is being answered keeps the old one.
    void serve(std::string path, Resource resource);
    // Answers every request for the path with these bytes, and closes the connection, or holds it open and silent.
    void serveRaw(std::string path, std::string bytes, bool hold = false);

    // Lets the resumable answers go on. Each answer takes the calls in turn, those before it included.
    void resume();

    // In the order in which they arrived.
    std::vector<SeenRequest> requests() const;
    // The largest number of GETs that were being answered at the same time.
    size_t peakGets() const;

    // The bytes from begin up to end of a resource.
    static std::string content(uint64_t begin, uint64_t end, uint64_t salt = 0);

    // A compressed body for the encoding `gzip`, `br` or `zstd`, and what each decodes to.
    static std::string_view encodedBody(std::string_view encoding);
    static std::string decodedText();

private:
    struct Entry {
        Resource resource;
        std::optional<std::string> raw;
        bool hold = false;
        size_t gets = 0;  // GETs that have been received
    };
    // A copy of what answers one request, so that serve() does not change it under way.
    struct Answer {
        Entry entry;
        size_t get_number;
    };

    asio::awaitable<void> accept();
    asio::awaitable<void> converse(asio::ip::tcp::socket socket, size_t connection);
    std::optional<Answer> record(SeenRequest request);
    void countGet(int change);

    mutable Mutex mutex_;
    std::map<std::string, Entry, std::less<>> entries_ DWSO_GUARDED_BY(mutex_);
    std::vector<SeenRequest> requests_ DWSO_GUARDED_BY(mutex_);
    size_t gets_ DWSO_GUARDED_BY(mutex_) = 0;
    size_t peak_gets_ DWSO_GUARDED_BY(mutex_) = 0;
    asio::io_context context_;  // after what its coroutines use, so that it is destroyed first
    asio::ip::tcp::acceptor acceptor_;
    asio::steady_timer resumed_{context_, asio::steady_timer::time_point::max()};  // cancelled by each resume()
    size_t resumes_ = 0;                                                           // of the server thread
    std::thread thread_;
};

}  // namespace dwso::testing

#endif  // DWSO_TESTS_SUPPORT_TEST_SERVER_H_
