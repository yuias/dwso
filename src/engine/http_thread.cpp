#include "engine/http_thread.h"

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <asio/any_completion_handler.hpp>
#include <asio/async_result.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/post.hpp>
#include <asio/use_awaitable.hpp>
#include <charconv>
#include <chrono>
#include <format>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace dwso {
namespace {

using Clock = std::chrono::steady_clock;
using ProgressCallback = std::function<void(uint64_t)>;

constexpr std::chrono::milliseconds kProgressInterval{100};
// curl_multi_wakeup ends the wait when there is a command; this only bounds the wait should that ever fail.
constexpr std::chrono::milliseconds kIdleWait{1000};

// Why this program, rather than libcurl, ended a transfer.
enum class Failure { None, PartSize, Status, Range, Open, Write, Setup };

struct EasyCleanup {
    void operator()(CURL* easy) const { curl_easy_cleanup(easy); }
};

struct MultiCleanup {
    void operator()(CURLM* multi) const { curl_multi_cleanup(multi); }
};

struct Transfer {
    TransferRequest request;
    std::weak_ptr<ProgressCallback> on_progress;
    asio::any_completion_handler<void(TransferResult)> done;
    asio::executor_work_guard<asio::any_io_executor> work;

    // The members below are used on the HTTP thread only.
    std::unique_ptr<CURL, EasyCleanup> easy{};
    std::ofstream file{};
    std::array<char, CURL_ERROR_SIZE> curl_error{};
    Failure failure = Failure::None;
    uint64_t size = 0;  // bytes in the file
    uint64_t reported_size = 0;
    Clock::time_point reported_at{};
};

// content_range is "bytes <first>-<last>/<total or *>". Appending is right only for a part that starts where the
// file ends and reaches the end of the resource.
bool continuesAt(std::string_view content_range, uint64_t offset) {
    constexpr std::string_view kUnit = "bytes ";
    if (!content_range.starts_with(kUnit)) return false;
    const char* const end = content_range.data() + content_range.size();
    uint64_t first = 0;
    uint64_t last = 0;
    uint64_t total = 0;
    auto parsed = std::from_chars(content_range.data() + kUnit.size(), end, first);
    if (parsed.ec != std::errc{} || first != offset || parsed.ptr == end || *parsed.ptr != '-') return false;
    parsed = std::from_chars(parsed.ptr + 1, end, last);
    if (parsed.ec != std::errc{} || parsed.ptr == end || *parsed.ptr != '/') return false;
    if (std::string_view(parsed.ptr + 1, end) == "*") return true;
    parsed = std::from_chars(parsed.ptr + 1, end, total);
    return parsed.ec == std::errc{} && parsed.ptr == end && last + 1 == total;
}

long responseStatus(const Transfer& transfer) {
    long status = 0;
    if (transfer.easy) curl_easy_getinfo(transfer.easy.get(), CURLINFO_RESPONSE_CODE, &status);
    return status;
}

// Called when the response is known, so that an error response leaves the file as it was.
bool openFile(Transfer& transfer) noexcept {
    const bool resumed = transfer.request.resume_from > 0;
    const long status = responseStatus(transfer);
    // A server that ignores Range answers 200 with the whole resource, which must not be appended.
    if (resumed ? status != 206 : status < 200 || status >= 300 || status == 206) {
        transfer.failure = Failure::Status;
        return false;
    }
    if (resumed) {
        curl_header* header = nullptr;
        if (curl_easy_header(transfer.easy.get(), "Content-Range", 0, CURLH_HEADER, -1, &header) != CURLHE_OK ||
            !continuesAt(header->value, transfer.request.resume_from)) {
            transfer.failure = Failure::Range;
            return false;
        }
    }
    transfer.file.open(transfer.request.file, std::ios::binary | (resumed ? std::ios::app : std::ios::trunc));
    if (!transfer.file) {
        transfer.failure = Failure::Open;
        return false;
    }
    return true;
}

// noexcept because an exception must not pass through libcurl.
size_t writeBody(char* data, size_t size, size_t count, void* user) noexcept {
    Transfer& transfer = *static_cast<Transfer*>(user);
    const size_t bytes = size * count;
    if (!transfer.file.is_open() && !openFile(transfer)) return CURL_WRITEFUNC_ERROR;
    if (!transfer.file.write(data, static_cast<std::streamsize>(bytes))) {
        transfer.failure = Failure::Write;
        return CURL_WRITEFUNC_ERROR;
    }
    transfer.size += bytes;
    return bytes;
}

std::string describeFailure(const Transfer& transfer, long status, CURLcode code) {
    const std::u8string u8_path = transfer.request.file.u8string();  // string() fails outside the ANSI code page
    const std::string path(u8_path.begin(), u8_path.end());
    switch (transfer.failure) {
        case Failure::PartSize:
            return std::format("cannot resume: {} is not {} bytes long", path, transfer.request.resume_from);
        case Failure::Status:
            return transfer.request.resume_from > 0 ? std::format("the server answered {} instead of 206", status)
                                                    : std::format("the server answered {}", status);
        case Failure::Range: return "the server did not send the rest of the file from the requested position";
        case Failure::Open: return std::format("cannot open {}", path);
        case Failure::Write: return std::format("cannot write {}", path);
        case Failure::Setup: return "libcurl could not start the transfer";
        case Failure::None: break;
    }
    return transfer.curl_error.front() != '\0' ? transfer.curl_error.data() : curl_easy_strerror(code);
}

class CurlLibrary {
public:
    CurlLibrary() {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) throw std::runtime_error("curl_global_init failed");
    }
    ~CurlLibrary() { curl_global_cleanup(); }
    CurlLibrary(const CurlLibrary&) = delete;
    CurlLibrary& operator=(const CurlLibrary&) = delete;
};

}  // namespace

class HttpThread::Impl {
public:
    explicit Impl(asio::any_io_executor engine) : engine_(std::move(engine)), multi_(curl_multi_init()) {
        if (!multi_) throw std::runtime_error("curl_multi_init failed");
        thread_ = std::thread([this] { run(); });
    }

    ~Impl() {
        {
            const std::scoped_lock lock(mutex_);
            stopping_ = true;
        }
        curl_multi_wakeup(multi_.get());
        thread_.join();
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    const asio::any_io_executor& engine() const { return engine_; }

    void add(std::unique_ptr<Transfer> transfer) { send({.transfer = std::move(transfer)}); }
    void cancel(uint64_t id) { send({.cancel_id = id}); }

private:
    // Starts a transfer, or cancels one when there is no transfer. One queue keeps the two in order.
    struct Command {
        std::unique_ptr<Transfer> transfer{};
        uint64_t cancel_id = 0;
    };

    void send(Command command) {
        {
            const std::scoped_lock lock(mutex_);
            commands_.push_back(std::move(command));
        }
        curl_multi_wakeup(multi_.get());
    }

    // Everything from here on runs on the HTTP thread.

    void run() {
        for (;;) {
            std::vector<Command> commands;
            bool stopping = false;
            {
                const std::scoped_lock lock(mutex_);
                commands.swap(commands_);
                stopping = stopping_;
            }
            for (Command& command : commands) {
                if (command.transfer) {
                    start(std::move(command.transfer));
                } else {
                    cancelRunning(command.cancel_id);
                }
            }
            if (stopping) break;

            int still_running = 0;
            curl_multi_perform(multi_.get(), &still_running);
            int remaining = 0;
            while (const CURLMsg* message = curl_multi_info_read(multi_.get(), &remaining)) {
                if (message->msg != CURLMSG_DONE) continue;
                const auto found = std::ranges::find_if(
                        running_, [&](const auto& transfer) { return transfer->easy.get() == message->easy_handle; });
                const CURLcode code = message->data.result;  // removing the handle invalidates the message
                finish(take(found), code, false);
            }
            reportProgress();
            // The shorter wait lets progress that arrived within the interval be reported without more data.
            const auto wait = running_.empty() ? kIdleWait : kProgressInterval;
            curl_multi_poll(multi_.get(), nullptr, 0, static_cast<int>(wait.count()), nullptr);
        }
        while (!running_.empty()) finish(take(running_.begin()), CURLE_OK, true);
    }

    void start(std::unique_ptr<Transfer> transfer) {
        const TransferRequest& request = transfer->request;
        if (request.resume_from > 0) {
            std::error_code error;
            const auto size = std::filesystem::file_size(request.file, error);
            if (error || size != request.resume_from) {
                transfer->failure = Failure::PartSize;
                finish(std::move(transfer), CURLE_OK, false);
                return;
            }
        }
        transfer->size = transfer->reported_size = request.resume_from;
        transfer->easy.reset(curl_easy_init());
        CURL* const easy = transfer->easy.get();
        if (easy == nullptr || curl_easy_setopt(easy, CURLOPT_URL, request.url.c_str()) != CURLE_OK ||
            (request.resume_from > 0 &&
             curl_easy_setopt(easy, CURLOPT_RANGE, std::format("{}-", request.resume_from).c_str()) != CURLE_OK)) {
            transfer->failure = Failure::Setup;
            finish(std::move(transfer), CURLE_OK, false);
            return;
        }
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &writeBody);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, transfer.get());
        curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, transfer->curl_error.data());
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);  // signals are not safe with several threads
        if (curl_multi_add_handle(multi_.get(), easy) != CURLM_OK) {
            transfer->failure = Failure::Setup;
            finish(std::move(transfer), CURLE_OK, false);
            return;
        }
        running_.push_back(std::move(transfer));
    }

    void cancelRunning(uint64_t id) {
        for (auto it = running_.begin(); it != running_.end();) {
            if ((*it)->request.id != id) {
                ++it;
                continue;
            }
            const auto index = it - running_.begin();
            finish(take(it), CURLE_OK, true);
            it = running_.begin() + index;
        }
    }

    std::unique_ptr<Transfer> take(std::vector<std::unique_ptr<Transfer>>::iterator position) {
        std::unique_ptr<Transfer> transfer = std::move(*position);
        running_.erase(position);
        curl_multi_remove_handle(multi_.get(), transfer->easy.get());
        return transfer;
    }

    // Closes the file and only then tells the engine, so that the caller can use or delete it at once.
    void finish(std::unique_ptr<Transfer> transfer, CURLcode code, bool cancelled) {
        // A response without a body reaches no write callback, yet has to be checked and to create the file.
        if (!cancelled && code == CURLE_OK && transfer->failure == Failure::None && !transfer->file.is_open()) {
            openFile(*transfer);
        }
        if (transfer->file.is_open()) {
            transfer->file.close();  // writes what is still buffered, which fails on a full disk
            if (!transfer->file && transfer->failure == Failure::None) transfer->failure = Failure::Write;
        }

        TransferResult result{
                .end = TransferEnd::Complete, .status = responseStatus(*transfer), .file_size = 0, .error = {}};
        if (transfer->failure != Failure::None || (!cancelled && code != CURLE_OK)) {
            result.end = TransferEnd::Failed;
            result.error = describeFailure(*transfer, result.status, code);
        } else if (cancelled) {
            result.end = TransferEnd::Cancelled;
        }
        std::error_code error;
        const auto size = std::filesystem::file_size(transfer->request.file, error);
        if (!error) result.file_size = size;

        asio::post(engine_, [done = std::move(transfer->done), result = std::move(result)]() mutable {
            std::move(done)(std::move(result));
        });
    }

    void reportProgress() {
        const Clock::time_point now = Clock::now();
        for (const auto& transfer : running_) {
            if (transfer->size == transfer->reported_size || now - transfer->reported_at < kProgressInterval) continue;
            transfer->reported_size = transfer->size;
            transfer->reported_at = now;
            asio::post(engine_, [on_progress = transfer->on_progress, size = transfer->size] {
                // Expired once the coroutine has resumed.
                if (const auto callback = on_progress.lock(); callback && *callback) (*callback)(size);
            });
        }
    }

    const asio::any_io_executor engine_;
    const CurlLibrary library_;
    const std::unique_ptr<CURLM, MultiCleanup> multi_;
    std::mutex mutex_;
    std::vector<Command> commands_;                   // guarded by mutex_
    bool stopping_ = false;                           // guarded by mutex_
    std::vector<std::unique_ptr<Transfer>> running_;  // HTTP thread only
    std::thread thread_;
};

HttpThread::HttpThread(asio::any_io_executor engine) : impl_(std::make_unique<Impl>(std::move(engine))) {}

HttpThread::~HttpThread() = default;

asio::awaitable<TransferResult> HttpThread::fetch(TransferRequest request, ProgressCallback on_progress) {
    // The coroutine owns the callback and the HTTP thread only refers to it, so what the callback captured is
    // destroyed on the engine thread.
    const auto callback = std::make_shared<ProgressCallback>(std::move(on_progress));
    co_return co_await asio::async_initiate<const asio::use_awaitable_t<>&, void(TransferResult)>(
            [impl = impl_.get()](auto done, TransferRequest moved, std::weak_ptr<ProgressCallback> progress) {
                impl->add(std::make_unique<Transfer>(std::move(moved), std::move(progress), std::move(done),
                                                     asio::make_work_guard(impl->engine())));
            },
            asio::use_awaitable, std::move(request), std::weak_ptr<ProgressCallback>(callback));
}

void HttpThread::cancel(uint64_t id) { impl_->cancel(id); }

}  // namespace dwso
