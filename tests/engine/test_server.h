#ifndef DWSO_TESTS_ENGINE_TEST_SERVER_H_
#define DWSO_TESTS_ENGINE_TEST_SERVER_H_

#include <asio/awaitable.hpp>
#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>

namespace dwso::testing {

// A small HTTP/1.1 server on 127.0.0.1 that runs on a thread of its own.
//
// "/data?size=N" answers with N bytes computed from their position and honours "Range: bytes=N-". More query
// parameters:
//   chunk=N, delay=MS  send N bytes at a time and wait after each, which sets the speed
//   stall=N            send N bytes of the body and then nothing
//   range=ignore       answer a range request with 200 and the whole resource
//   range=shifted      answer a range request with a part that starts one byte too late
// "/redirect?..." redirects to "/data?...". Every other path is answered with 404 and a body.
class TestServer {
public:
    TestServer();
    ~TestServer();
    TestServer(const TestServer&) = delete;
    TestServer& operator=(const TestServer&) = delete;

    std::string url(std::string_view target) const;

    // The bytes from begin up to end of every resource.
    static std::string content(uint64_t begin, uint64_t end);

private:
    asio::awaitable<void> accept();

    asio::io_context context_;
    asio::ip::tcp::acceptor acceptor_;
    std::thread thread_;
};

}  // namespace dwso::testing

#endif  // DWSO_TESTS_ENGINE_TEST_SERVER_H_
