#include "engine/http_thread.h"

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <asio/any_completion_handler.hpp>
#include <asio/associated_cancellation_slot.hpp>
#include <asio/async_result.hpp>
#include <asio/cancellation_type.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/post.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "base/file.h"
#include "base/mutex.h"
#include "base/thread_check.h"
#include "engine/part_plan.h"
#include "engine/response.h"
#include "model/messages.h"

namespace dwso {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::milliseconds kProgressInterval{200};
// curl_multi_wakeup ends the wait when there is a command; this only bounds the wait should that ever fail.
constexpr std::chrono::milliseconds kIdleWait{1000};
constexpr long kBufferSize = 256L * 1024;

struct EasyCleanup {
    void operator()(CURL* easy) const { curl_easy_cleanup(easy); }
};

struct MultiCleanup {
    void operator()(CURLM* multi) const { curl_multi_cleanup(multi); }
};

struct ListCleanup {
    void operator()(curl_slist* list) const { curl_slist_free_all(list); }
};

struct Transfer {
    Transfer(uint64_t number_of_exchange, HttpRequest request_to_send, std::weak_ptr<HttpEvents> events_of_caller,
             asio::any_completion_handler<void(HttpResult)> handler, const asio::any_io_executor& engine_executor,
             const MonotonicClock& clock)
        : now(clock),
          number(number_of_exchange),
          request(std::move(request_to_send)),
          events(std::move(events_of_caller)),
          done(std::move(handler)),
          work(asio::make_work_guard(engine_executor)),
          engine(engine_executor) {}

    // Set on the engine thread and not changed afterwards.
    const MonotonicClock& now;
    const uint64_t number;
    const HttpRequest request;
    const std::weak_ptr<HttpEvents> events;  // locked on the engine thread only
    asio::any_completion_handler<void(HttpResult)> done;
    asio::executor_work_guard<asio::any_io_executor> work;
    const asio::any_io_executor engine;
    bool cancelled_before_start = false;

    // The members below are used on the HTTP thread only.
    std::unique_ptr<curl_slist, ListCleanup> header_list{};
    std::unique_ptr<CURL, EasyCleanup> easy{};  // after the list, which it uses
    std::array<char, CURL_ERROR_SIZE> curl_error{};
    std::optional<OutputFile> file{};  // open while a body is written
    std::vector<Header> response_headers{};
    bool headers_complete = false;
    bool refused = false;  // the body is not read, which ends the transfer with a write error
    BodyAction body = BodyAction::Refuse;
    std::optional<uint64_t> end_of_range{};  // the size of the file when an appended body is complete
    std::string failure{};                   // why this program ended the transfer
    uint64_t size = 0;                       // of the file
    uint64_t reported_size = 0;
    Clock::time_point reported_at{};
    Clock::time_point received_at{};
};

long responseStatus(const Transfer& transfer) {
    long status = 0;
    if (transfer.easy) curl_easy_getinfo(transfer.easy.get(), CURLINFO_RESPONSE_CODE, &status);
    return status;
}

const char* headerValue(const Transfer& transfer, const char* name) {
    curl_header* header = nullptr;
    if (curl_easy_header(transfer.easy.get(), name, 0, CURLH_HEADER, -1, &header) != CURLHE_OK) return nullptr;
    return header->value;
}

// Decides what becomes of the body, before the first byte of it is read. False: end the transfer here.
bool acceptBody(Transfer& transfer, long status) {
    const char* const content_range = headerValue(transfer, "Content-Range");
    const auto range = content_range ? parseContentRange(content_range) : std::nullopt;
    const BodyAction action = bodyAction(status, range, transfer.request.offset);
    if (action == BodyAction::Refuse) {
        // Without a body there is nothing to leave unread, and the connection can be used again.
        const char* const length = headerValue(transfer, "Content-Length");
        transfer.refused = !length || std::string_view(length) != "0";
        return !transfer.refused;
    }

    const uint64_t offset = action == BodyAction::Append ? transfer.request.offset : 0;
    auto file = OutputFile::open(transfer.request.file, offset);
    if (!file) {
        transfer.failure = file.error().message;
        return false;
    }
    transfer.file.emplace(std::move(*file));
    transfer.body = action;
    transfer.size = transfer.reported_size = offset;
    if (action == BodyAction::Append) transfer.end_of_range = range->last + 1;
    asio::post(transfer.engine, [events = transfer.events, status, headers = transfer.response_headers, action] {
        // Expired once the coroutine has resumed.
        if (const auto held = events.lock(); held && held->on_body) held->on_body(status, headers, action);
    });
    return true;
}

// These two are noexcept because an exception must not pass through libcurl.
size_t readHeader(char* data, size_t size, size_t count, void* user) noexcept {
    Transfer& transfer = *static_cast<Transfer*>(user);
    const size_t bytes = size * count;
    transfer.received_at = transfer.now();
    const std::string_view line(data, bytes);
    // The empty line ends the headers. Trailers come after it, and informational answers before the answer.
    if (transfer.headers_complete || (line != "\r\n" && line != "\n")) return bytes;
    const long status = responseStatus(transfer);
    if (status < 200) return bytes;

    transfer.headers_complete = true;
    for (curl_header* header = nullptr;
         (header = curl_easy_nextheader(transfer.easy.get(), CURLH_HEADER, -1, header)) != nullptr;) {
        transfer.response_headers.push_back({.name = header->name, .value = header->value});
    }
    if (transfer.request.head) return bytes;
    return acceptBody(transfer, status) ? bytes : CURL_WRITEFUNC_ERROR;
}

size_t writeBody(char* data, size_t size, size_t count, void* user) noexcept {
    Transfer& transfer = *static_cast<Transfer*>(user);
    const size_t bytes = size * count;
    transfer.received_at = transfer.now();
    if (!transfer.file) {
        transfer.refused = true;
        return CURL_WRITEFUNC_ERROR;
    }
    if (const auto written = transfer.file->write({data, bytes}); !written) {
        transfer.failure = written.error().message;
        return CURL_WRITEFUNC_ERROR;
    }
    transfer.size += bytes;
    return bytes;
}

// Sets the options of the easy handle. False when libcurl refuses one that the request depends on.
bool prepare(Transfer& transfer) {
    const HttpRequest& request = transfer.request;
    transfer.easy.reset(curl_easy_init());
    CURL* const easy = transfer.easy.get();
    if (easy == nullptr) return false;

    for (const Header& header : request.headers) {
        // libcurl leaves out `Name:` without a value, and takes `Name;` for a header with an empty one.
        const bool blank = header.value.find_first_not_of(" \t") == std::string::npos;
        const std::string line = blank ? header.name + ";" : std::format("{}: {}", header.name, header.value);
        curl_slist* const list = curl_slist_append(transfer.header_list.get(), line.c_str());
        if (list == nullptr) return false;
        (void)transfer.header_list.release();  // the same list, or the first element of a new one
        transfer.header_list.reset(list);
    }
    // For the CONNECT of a proxy, which does not get the headers of the request.
    const auto agent = std::ranges::find_if(request.headers, [](const Header& header) {
        return curl_strequal(header.name.c_str(), "User-Agent") != 0;
    });
    if (agent != request.headers.end() && curl_easy_setopt(easy, CURLOPT_USERAGENT, agent->value.c_str()) != CURLE_OK) {
        return false;
    }

    // The proxy is always set, also to none, so that libcurl never takes one from the environment.
    if (curl_easy_setopt(easy, CURLOPT_URL, request.url.c_str()) != CURLE_OK ||
        curl_easy_setopt(easy, CURLOPT_PROXY, request.proxy.c_str()) != CURLE_OK ||
        curl_easy_setopt(easy, CURLOPT_NOPROXY, "") != CURLE_OK ||
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https") != CURLE_OK ||
        curl_easy_setopt(easy, CURLOPT_HTTPHEADER, transfer.header_list.get()) != CURLE_OK ||
        (request.offset > 0 &&
         curl_easy_setopt(easy, CURLOPT_RANGE, std::format("{}-", request.offset).c_str()) != CURLE_OK)) {
        return false;
    }
    if (request.head) curl_easy_setopt(easy, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(easy, CURLOPT_PATH_AS_IS, 1L);  // the dots of the URL are resolved already
    curl_easy_setopt(easy, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, connectTimeoutOption(request.connect_timeout));
    curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, transferTimeoutOption(request.timeout));
    curl_easy_setopt(easy, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(easy, CURLOPT_TCP_KEEPIDLE, 15L);
    curl_easy_setopt(easy, CURLOPT_TCP_KEEPINTVL, 15L);
    curl_easy_setopt(easy, CURLOPT_TCP_KEEPCNT, 3L);
    // A revocation server that cannot be reached is not an error.
    curl_easy_setopt(easy, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_REVOKE_BEST_EFFORT));
    curl_easy_setopt(easy, CURLOPT_BUFFERSIZE, kBufferSize);
    curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, &readHeader);
    curl_easy_setopt(easy, CURLOPT_HEADERDATA, &transfer);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &writeBody);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, transfer.curl_error.data());
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);  // signals are not safe with several threads
    return true;
}

// Why an exchange that was not cancelled has failed; empty when it has not.
std::string failureOf(const Transfer& transfer, CURLcode code) {
    if (!transfer.failure.empty()) return transfer.failure;
    if (transfer.body != BodyAction::Refuse && code != CURLE_OPERATION_TIMEDOUT) {
        // The length of the body, counted from the start of the file.
        std::optional<uint64_t> expected = transfer.end_of_range;
        curl_off_t length = -1;
        if (!expected &&
            curl_easy_getinfo(transfer.easy.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length) == CURLE_OK &&
            length >= 0) {
            expected = static_cast<uint64_t>(length);
        }
        if (expected && transfer.size < *expected) {
            return std::format("Incomplete download: received {} of {} bytes (connection closed early)", transfer.size,
                               *expected);
        }
        if (expected && transfer.size > *expected) return "the server sent more bytes than it had announced";
    }
    // The write error of a refused body is the intended end.
    if (code == CURLE_OK || (transfer.refused && code == CURLE_WRITE_ERROR)) return {};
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

// Starts a transfer, or cancels one when there is no transfer. One queue keeps the two in order.
struct Command {
    std::unique_ptr<Transfer> transfer{};
    uint64_t cancel_number = 0;
};

// What the engine thread sends to the HTTP thread. A cancellation handler holds it weakly, because it can be run after
// HttpThread has been destroyed.
struct Mailbox {
    explicit Mailbox(CURLM* to_wake) : multi(to_wake) {}

    void send(Command command) {
        {
            const MutexLock lock(mutex);
            commands.push_back(std::move(command));
        }
        curl_multi_wakeup(multi);
    }

    CURLM* const multi;  // for curl_multi_wakeup, which any thread may call
    Mutex mutex;
    std::vector<Command> commands DWSO_GUARDED_BY(mutex);
    bool stopping DWSO_GUARDED_BY(mutex) = false;
};

}  // namespace

long connectTimeoutOption(std::chrono::milliseconds limit) {
    // libcurl takes 0 as 300 s, so no limit is the longest one.
    if (limit.count() <= 0) return LONG_MAX;
    return transferTimeoutOption(limit);
}

long transferTimeoutOption(std::chrono::milliseconds limit) {
    return static_cast<long>(std::clamp<int64_t>(limit.count(), 0, LONG_MAX));
}

class HttpThread::Impl {
public:
    Impl(asio::any_io_executor engine, MonotonicClock now)
        : engine_(std::move(engine)), now_(std::move(now)), multi_(curl_multi_init()) {
        if (!multi_) throw std::runtime_error("curl_multi_init failed");
        // One connection for each running transfer: files do not share the window of one connection, and one broken
        // connection ends one download.
        curl_multi_setopt(multi_.get(), CURLMOPT_PIPELINING, CURLPIPE_NOTHING);
        mailbox_ = std::make_shared<Mailbox>(multi_.get());
        thread_ = std::thread([this] { run(); });
    }

    ~Impl() {
        {
            const MutexLock lock(mailbox_->mutex);
            mailbox_->stopping = true;
        }
        curl_multi_wakeup(multi_.get());
        thread_.join();
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    // On the engine thread.
    void add(asio::any_completion_handler<void(HttpResult)> done, HttpRequest request, std::weak_ptr<HttpEvents> events,
             bool cancelled) {
        const uint64_t number = ++last_number_;
        auto slot = asio::get_associated_cancellation_slot(done);
        if (slot.is_connected() && !cancelled) {
            // The number names this exchange only, and the cancellation goes through the queue that carries the start,
            // so it cannot arrive first and cannot end a later exchange.
            slot.assign([mailbox = std::weak_ptr<Mailbox>(mailbox_), number](asio::cancellation_type type) {
                if ((type & asio::cancellation_type::terminal) == asio::cancellation_type::none) return;
                if (const auto held = mailbox.lock()) held->send({.cancel_number = number});
            });
        }
        auto transfer = std::make_unique<Transfer>(number, std::move(request), std::move(events), std::move(done),
                                                   engine_, now_);
        transfer->cancelled_before_start = cancelled;
        mailbox_->send({.transfer = std::move(transfer)});
    }

private:
    enum class Ended { ByLibcurl, Cancelled, Stalled, NotStarted };

    // Everything from here on runs on the HTTP thread.

    void run() {
        worker_.bind();
        for (;;) {
            std::vector<Command> commands;
            bool stopping = false;
            {
                const MutexLock lock(mailbox_->mutex);
                commands.swap(mailbox_->commands);
                stopping = mailbox_->stopping;
            }
            for (Command& command : commands) {
                if (!command.transfer) {
                    cancel(command.cancel_number);
                } else if (stopping || command.transfer->cancelled_before_start) {
                    finish(std::move(command.transfer), CURLE_OK, Ended::Cancelled);
                } else {
                    start(std::move(command.transfer));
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
                finish(take(found), code, Ended::ByLibcurl);
            }
            endStalled();
            reportProgress();
            curl_multi_poll(multi_.get(), nullptr, 0, static_cast<int>(waitTime().count()), nullptr);
        }
        while (!running_.empty()) finish(take(running_.begin()), CURLE_OK, Ended::Cancelled);
    }

    void start(std::unique_ptr<Transfer> transfer) {
        worker_.check();
        const HttpRequest& request = transfer->request;
        // A range for a file of another size would be of no use.
        if (!request.head && request.offset > 0 && fileSize(request.file) != request.offset) {
            transfer->failure =
                    std::format("cannot resume: {} is not {} bytes long", pathText(request.file), request.offset);
            finish(std::move(transfer), CURLE_OK, Ended::NotStarted);
            return;
        }
        transfer->received_at = now_();
        if (!prepare(*transfer) || curl_multi_add_handle(multi_.get(), transfer->easy.get()) != CURLM_OK) {
            transfer->failure = "libcurl could not start the transfer";
            finish(std::move(transfer), CURLE_OK, Ended::NotStarted);
            return;
        }
        running_.push_back(std::move(transfer));
    }

    void cancel(uint64_t number) {
        worker_.check();
        const auto found =
                std::ranges::find_if(running_, [&](const auto& transfer) { return transfer->number == number; });
        if (found != running_.end()) finish(take(found), CURLE_OK, Ended::Cancelled);
    }

    void endStalled() {
        worker_.check();
        const Clock::time_point now = now_();
        for (size_t i = 0; i < running_.size();) {
            const Transfer& transfer = *running_[i];
            const auto limit = transfer.request.stall_timeout;
            if (limit.count() == 0 || now - transfer.received_at < limit) {
                ++i;
                continue;
            }
            finish(take(running_.begin() + static_cast<std::ptrdiff_t>(i)), CURLE_OK, Ended::Stalled);
        }
    }

    std::chrono::milliseconds waitTime() const {
        worker_.check();
        if (running_.empty()) return kIdleWait;
        // The short wait lets progress that arrived within the interval be reported without more data.
        std::chrono::milliseconds wait = kProgressInterval;
        const Clock::time_point now = now_();
        for (const auto& transfer : running_) {
            const auto limit = transfer->request.stall_timeout;
            if (limit.count() == 0) continue;
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(transfer->received_at + limit - now);
            wait = std::clamp(left, std::chrono::milliseconds(0), wait);
        }
        return wait;
    }

    std::unique_ptr<Transfer> take(std::vector<std::unique_ptr<Transfer>>::iterator position) {
        worker_.check();
        std::unique_ptr<Transfer> transfer = std::move(*position);
        running_.erase(position);
        curl_multi_remove_handle(multi_.get(), transfer->easy.get());
        return transfer;
    }

    // Closes the file and only then tells the engine, so that the caller can use or delete it at once.
    void finish(std::unique_ptr<Transfer> transfer, CURLcode code, Ended ended) {
        worker_.check();
        if (transfer->file) {
            const auto closed = transfer->file->close();
            if (!closed && transfer->failure.empty()) transfer->failure = closed.error().message;
            transfer->file.reset();
        }

        HttpResult result{.end = HttpEnd::Answered,
                          .status = responseStatus(*transfer),
                          .headers = std::move(transfer->response_headers),
                          .body = transfer->body};
        if (ended == Ended::Cancelled && transfer->failure.empty()) {
            result.end = HttpEnd::Cancelled;
        } else if (ended == Ended::Stalled && transfer->failure.empty()) {
            result.error = std::format("the server sent nothing for {} s",
                                       std::chrono::duration<double>(transfer->request.stall_timeout).count());
        } else {
            result.error = failureOf(*transfer, code);
        }
        if (!result.error.empty()) result.end = HttpEnd::Failed;
        if (!transfer->request.head) result.file_size = fileSize(transfer->request.file).value_or(0);

        asio::post(transfer->engine, [done = std::move(transfer->done), result = std::move(result)]() mutable {
            // The handler of the cancellation belongs to this exchange.
            if (auto slot = asio::get_associated_cancellation_slot(done); slot.is_connected()) slot.clear();
            std::move(done)(std::move(result));
        });
    }

    void reportProgress() {
        worker_.check();
        const Clock::time_point now = now_();
        for (const auto& transfer : running_) {
            if (transfer->size == transfer->reported_size || now - transfer->reported_at < kProgressInterval) continue;
            transfer->reported_size = transfer->size;
            transfer->reported_at = now;
            asio::post(transfer->engine, [events = transfer->events, size = transfer->size] {
                // Expired once the coroutine has resumed.
                if (const auto held = events.lock(); held && held->on_progress) held->on_progress(size);
            });
        }
    }

    const asio::any_io_executor engine_;
    const MonotonicClock now_;  // before the transfers, which refer to it
    const CurlLibrary library_;
    const std::unique_ptr<CURLM, MultiCleanup> multi_;
    std::shared_ptr<Mailbox> mailbox_;                // after multi_, which it wakes
    uint64_t last_number_ = 0;                        // engine thread only
    std::vector<std::unique_ptr<Transfer>> running_;  // HTTP thread only
    ThreadCheck worker_;                              // of the HTTP thread, which binds it
    std::thread thread_;
};

HttpThread::HttpThread(asio::any_io_executor engine, MonotonicClock now)
    : impl_(std::make_unique<Impl>(std::move(engine), std::move(now))) {}

HttpThread::~HttpThread() { thread_.check(); }

asio::awaitable<HttpResult> HttpThread::send(HttpRequest request, HttpEvents events) {
    thread_.check();
    // The coroutine owns the callbacks and the HTTP thread only refers to them, so what they captured is destroyed on
    // the engine thread.
    const auto held = std::make_shared<HttpEvents>(std::move(events));
    // A cancellation that came before the handler is assigned would not reach it.
    const bool cancelled = (co_await asio::this_coro::cancellation_state).cancelled() != asio::cancellation_type::none;
    co_return co_await asio::async_initiate<const asio::use_awaitable_t<>&, void(HttpResult)>(
            [impl = impl_.get(), cancelled](auto done, HttpRequest moved, std::weak_ptr<HttpEvents> weak) {
                impl->add(std::move(done), std::move(moved), std::move(weak), cancelled);
            },
            asio::use_awaitable, std::move(request), std::weak_ptr<HttpEvents>(held));
}

}  // namespace dwso
