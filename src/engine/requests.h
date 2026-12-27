#ifndef DWSO_ENGINE_REQUESTS_H_
#define DWSO_ENGINE_REQUESTS_H_

#include <asio/awaitable.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/thread_check.h"
#include "engine/http_thread.h"
#include "engine/part_plan.h"
#include "engine/proxy.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task.h"

// The requests of a download: a HEAD or a GET with its redirects.

namespace dwso {

// The headers of the requests for this download, in this order: Accept, User-Agent, Referer, then those of the task,
// which replace one of the same name, and Accept-Encoding. An `authorization` takes the place of an Authorization of
// the task. An error for a header that cannot be sent.
std::expected<std::vector<Header>, Error> requestHeaders(
        const DownloadTask& task, const Config& config, const std::optional<std::string>& authorization = std::nullopt);

// The value of an Authorization header of the scheme Basic.
std::string basicAuthorization(std::string_view user, std::string_view password);

// 0: no limit.
struct RequestTimeouts {
    std::chrono::milliseconds connect{0};
    // For one HEAD, and again for one GET: redirects and the repetition without Range included.
    std::chrono::milliseconds request{0};
    std::chrono::milliseconds stall{0};  // without a received byte
};

struct RequestResult {
    HttpResult http{};  // of the last exchange
    std::string url{};  // that was asked last, without user and password
    bool redirected = false;
    // Of a GET: the answer was there and its body was refused, so that its status is why the request failed.
    bool refused = false;
};

// Used on the engine thread. It must outlive the coroutines that it returns.
class Requests {
public:
    Requests(HttpThread& http, ProxyRules proxy, RequestTimeouts timeouts, MonotonicClock now = steadyNow)
        : http_(http), proxy_(std::move(proxy)), timeouts_(timeouts), now_(std::move(now)) {}

    // `headers` are those of requestHeaders. Every answer counts as Answered, whatever its status.
    asio::awaitable<RequestResult> head(std::string url, std::vector<Header> headers);
    // Continues the file when the plan says so. An answer whose body is not the one that was asked for, that is, a 416
    // or a part from another place, is followed by one request for the whole file. An answer whose body is refused in
    // the end is Failed, with the text of its status.
    asio::awaitable<RequestResult> get(std::string url, std::vector<Header> headers, std::filesystem::path file,
                                       PartPlan plan, HttpEvents events);

private:
    using Deadline = std::chrono::steady_clock::time_point;

    // One exchange and those that its redirects lead to. `request` has all but the URL, the headers and the proxy.
    asio::awaitable<RequestResult> follow(std::string url, std::vector<Header> headers, HttpRequest request,
                                          HttpEvents events, Deadline deadline);
    Deadline deadline() const;

    HttpThread& http_;
    const ProxyRules proxy_;
    const RequestTimeouts timeouts_;
    const MonotonicClock now_;  // of the request timeout
    ThreadCheck thread_;
};

}  // namespace dwso

#endif  // DWSO_ENGINE_REQUESTS_H_
