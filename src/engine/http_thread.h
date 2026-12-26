#ifndef DWSO_ENGINE_HTTP_THREAD_H_
#define DWSO_ENGINE_HTTP_THREAD_H_

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace dwso {

struct TransferRequest {
    uint64_t id;
    std::string url;
    std::filesystem::path file;
    // Bytes that the file already holds. When not 0, only the rest is requested and appended, and the file must
    // have exactly this size.
    uint64_t resume_from = 0;
};

enum class TransferEnd { Complete, Cancelled, Failed };

struct TransferResult {
    TransferEnd end;
    long status;         // HTTP status; 0 when no response arrived
    uint64_t file_size;  // size of the file on disk after the transfer; 0 when there is none
    std::string error;   // empty unless end is Failed
};

// Runs the transfers on a thread of its own. The constructor, the destructor and the methods are used on the
// engine thread only.
//
// The coroutine that awaits fetch() resumes on the engine executor, after the file has been closed. While it
// waits, the execution context does not run out of work.
//
// The destructor ends the transfers that are still running as Cancelled and joins the thread. A coroutine that
// waits for one of them is not resumed by the destructor itself but the next time the executor runs, when this
// object no longer exists. If the execution context is destroyed without running again, the coroutine is
// destroyed with it and never resumes. This object has to be destroyed before the execution context.
class HttpThread {
public:
    explicit HttpThread(asio::any_io_executor engine);
    ~HttpThread();
    HttpThread(const HttpThread&) = delete;
    HttpThread& operator=(const HttpThread&) = delete;

    // The file is created or changed only for a response that holds the requested bytes.
    // on_progress gets the size of the file so far. It runs on the engine thread, at most every 100 ms, so the
    // last value can be smaller than the final size.
    asio::awaitable<TransferResult> fetch(TransferRequest request, std::function<void(uint64_t)> on_progress);

    // Ends the transfers with this id as Cancelled. It has no effect on a fetch() that has not been awaited yet,
    // or on a transfer that has already ended but whose coroutine has not resumed.
    void cancel(uint64_t id);

private:
    class Impl;  // keeps libcurl out of this header
    std::unique_ptr<Impl> impl_;
};

}  // namespace dwso

#endif  // DWSO_ENGINE_HTTP_THREAD_H_
