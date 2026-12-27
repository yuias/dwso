#ifndef DWSO_ENGINE_HTTP_THREAD_H_
#define DWSO_ENGINE_HTTP_THREAD_H_

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "base/thread_check.h"
#include "engine/part_plan.h"
#include "model/messages.h"

namespace dwso {

// The time that the limits of the requests and the reports of progress go by.
using MonotonicClock = std::function<std::chrono::steady_clock::time_point()>;
inline std::chrono::steady_clock::time_point steadyNow() { return std::chrono::steady_clock::now(); }

// One request and its answer. No redirect is followed.
struct HttpRequest {
    bool head = false;
    std::string url{};              // as parseUrl writes it, so the host is ASCII
    std::vector<Header> headers{};  // checked, sent as they are
    std::string proxy{};            // empty: none
    // 0: no limit. `timeout` is for the whole exchange, `stall_timeout` for the time without a received byte.
    std::chrono::milliseconds connect_timeout{0};
    std::chrono::milliseconds timeout{0};
    std::chrono::milliseconds stall_timeout{0};
    std::filesystem::path file{};  // of a GET; exists
    uint64_t offset = 0;           // of a GET. More than 0: only the rest is asked for
};

enum class HttpEnd {
    Answered,  // the status and the headers are there, and an accepted body is complete
    Cancelled,
    Failed
};

struct HttpResult {
    HttpEnd end = HttpEnd::Failed;
    long status = 0;                       // 0 when no response arrived
    std::vector<Header> headers{};         // of the response
    BodyAction body = BodyAction::Refuse;  // what was done with the body of a GET
    uint64_t file_size = 0;                // of the file of a GET after the exchange
    std::string error{};                   // empty unless end is Failed
};

// Both run on the engine thread, and only while the coroutine that awaits send() still waits.
struct HttpEvents {
    // The body is accepted, and the file has been emptied if the body replaces it. Before the first progress.
    std::function<void(long status, const std::vector<Header>& headers, BodyAction action)> on_body{};
    // The size of the file so far, at most every 200 ms, so the last value can be smaller than the final size.
    std::function<void(uint64_t)> on_progress{};
};

// The values of CURLOPT_CONNECTTIMEOUT_MS and CURLOPT_TIMEOUT_MS for a limit, where 0 is no limit.
long connectTimeoutOption(std::chrono::milliseconds limit);
long transferTimeoutOption(std::chrono::milliseconds limit);

// Does the exchanges on a thread of its own, which also writes the bodies to their files. The constructor, the
// destructor and send() are used on the engine thread only.
//
// The coroutine that awaits send() resumes on the engine executor, after the file has been closed. While it waits, the
// execution context does not run out of work. What arrived stays in the file however the exchange ends.
//
// The destructor ends the exchanges that are still running as Cancelled and joins the thread. A coroutine that waits
// for one of them is not resumed by the destructor itself but the next time the executor runs, when this object no
// longer exists. If the execution context is destroyed without running again, the coroutine is destroyed with it and
// never resumes. This object has to be destroyed before the execution context.
class HttpThread {
public:
    // `now` is called on both threads. Only the waits for the network take real time whatever it says, so a change of
    // it is seen within 200 ms.
    explicit HttpThread(asio::any_io_executor engine, MonotonicClock now = steadyNow);
    ~HttpThread();
    HttpThread(const HttpThread&) = delete;
    HttpThread& operator=(const HttpThread&) = delete;

    // Terminal cancellation of the awaiting coroutine ends the exchange as Cancelled. A coroutine that was cancelled
    // before the call sends nothing. A cancellation after the exchange has ended changes nothing of it.
    asio::awaitable<HttpResult> send(HttpRequest request, HttpEvents events);

private:
    class Impl;  // keeps libcurl out of this header
    std::unique_ptr<Impl> impl_;
    ThreadCheck thread_;
};

}  // namespace dwso

#endif  // DWSO_ENGINE_HTTP_THREAD_H_
