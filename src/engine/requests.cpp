#include "engine/requests.h"

#include <algorithm>
#include <asio/awaitable.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "engine/http_thread.h"
#include "engine/part_plan.h"
#include "engine/response.h"
#include "engine/url.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/settings.h"
#include "model/task.h"

namespace dwso {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kMaxRedirects = 10;

char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool sameName(std::string_view a, std::string_view b) { return std::ranges::equal(a, b, {}, lowerAscii, lowerAscii); }

const Header* findHeader(const std::vector<Header>& headers, std::string_view name) {
    const auto found = std::ranges::find_if(headers, [&](const Header& header) { return sameName(header.name, name); });
    return found == headers.end() ? nullptr : &*found;
}

void eraseHeader(std::vector<Header>& headers, std::string_view name) {
    std::erase_if(headers, [&](const Header& header) { return sameName(header.name, name); });
}

void replaceHeader(std::vector<Header>& headers, std::string name, std::string value) {
    eraseHeader(headers, name);
    headers.push_back({.name = std::move(name), .value = std::move(value)});
}

// A token of RFC 9110.
bool isName(std::string_view name) {
    constexpr std::string_view kMarks = "!#$%&'*+-.^_`|~";
    return !name.empty() && std::ranges::all_of(name, [&](char c) {
        return (c >= '0' && c <= '9') || (lowerAscii(c) >= 'a' && lowerAscii(c) <= 'z') ||
               kMarks.find(c) != std::string_view::npos;
    });
}

// A line feed in a value would add a header or end the request. Bytes above 127 are sent as they are.
bool isValue(std::string_view value) {
    return std::ranges::all_of(value, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return (byte >= 32 || c == '\t') && byte != 127;
    });
}

std::expected<void, Error> checkHeaders(const std::vector<Header>& headers) {
    for (const Header& header : headers) {
        if (!isName(header.name)) return std::unexpected(Error{"invalid HTTP header name"});
        if (!isValue(header.value)) return std::unexpected(Error{"failed to parse header value"});
    }
    return {};
}

std::string base64(std::string_view bytes) {
    constexpr std::string_view kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string text;
    for (size_t at = 0; at < bytes.size(); at += 3) {
        const size_t count = std::min<size_t>(bytes.size() - at, 3);
        uint32_t group = 0;
        for (size_t i = 0; i < 3; ++i) {
            group = group << 8 | (i < count ? static_cast<unsigned char>(bytes[at + i]) : 0U);
        }
        for (size_t i = 0; i < 4; ++i) text += i <= count ? kDigits[group >> (18 - 6 * i) & 63] : '=';
    }
    return text;
}

RequestResult failed(std::string url, bool redirected, std::string error) {
    return {.http = {.end = HttpEnd::Failed, .error = std::move(error)},
            .url = std::move(url),
            .redirected = redirected};
}

}  // namespace

std::expected<std::vector<Header>, Error> requestHeaders(const DownloadTask& task, const Config& config) {
    std::vector<Header> headers{{.name = "Accept", .value = "*/*"},
                                {.name = "User-Agent", .value = userAgentFor(config, task)}};
    const bool own_referer =
            std::ranges::any_of(task.headers, [](const auto& header) { return sameName(header.first, "referer"); });
    if (!own_referer) {
        if (auto referer = refererFor(referrerFor(config, task), task.url)) {
            headers.push_back({.name = "Referer", .value = std::move(*referer)});
        }
    }
    for (const auto& [name, value] : task.headers) replaceHeader(headers, name, value);
    // Nothing is decoded, so that the lengths of HEAD, GET and file are those of the same bytes.
    if (!findHeader(headers, "Accept-Encoding")) headers.push_back({.name = "Accept-Encoding", .value = "identity"});
    if (const auto valid = checkHeaders(headers); !valid) return std::unexpected(valid.error());
    return headers;
}

asio::awaitable<RequestResult> Requests::head(std::string url, std::vector<Header> headers) {
    thread_.check();
    co_return co_await follow(std::move(url), std::move(headers), {.head = true}, {}, deadline());
}

asio::awaitable<RequestResult> Requests::get(std::string url, std::vector<Header> headers, std::filesystem::path file,
                                             PartPlan plan, HttpEvents events) {
    thread_.check();
    const Deadline end = deadline();
    const uint64_t offset = plan.action == PartAction::Continue ? plan.offset : 0;

    std::vector<Header> asked = headers;
    if (offset > 0) {
        // Those of the task would contradict the request for the rest.
        eraseHeader(asked, "Range");
        eraseHeader(asked, "If-Range");
        if (plan.if_range) asked.push_back({.name = "If-Range", .value = *plan.if_range});
    }
    RequestResult result = co_await follow(url, std::move(asked), {.file = file, .offset = offset}, events, end);

    if (offset > 0 && result.http.end == HttpEnd::Answered && result.http.body == BodyAction::Refuse &&
        (result.http.status == 416 || result.http.status == 206)) {
        result = co_await follow(std::move(url), std::move(headers), {.file = std::move(file)}, std::move(events), end);
    }

    HttpResult& http = result.http;
    if (http.end == HttpEnd::Answered && http.body == BodyAction::Refuse) {
        http.end = HttpEnd::Failed;
        http.error = statusText(http.status);
        if (http.status == 401 || http.status == 407) {
            http.error +=
                    std::format(": realm={}", readResponse(http.status, http.headers).auth_realm.value_or("unknown"));
        }
    }
    co_return result;
}

asio::awaitable<RequestResult> Requests::follow(std::string url, std::vector<Header> headers, HttpRequest request,
                                                HttpEvents events, Deadline deadline) {
    thread_.check();
    const Header* const referer = findHeader(headers, "Referer");
    const auto own_referer = referer ? std::optional(referer->value) : std::nullopt;
    bool redirected = false;
    for (int redirects = 0;;) {
        const auto parsed = parseUrl(url);
        if (!parsed) co_return failed(std::move(url), redirected, "invalid URL");
        if (parsed->scheme != "http" && parsed->scheme != "https") {
            co_return failed(parsed->without_user, redirected, "only http and https can be downloaded");
        }
        // A user in the URL of the download goes into a header, which stays for a redirect to another URL of the same
        // server. A user that a Location names is not sent.
        if (redirects == 0 && !parsed->credentials.empty() && !findHeader(headers, "Authorization")) {
            headers.push_back({.name = "Authorization", .value = "Basic " + base64(parsed->credentials)});
        }
        if (const auto valid = checkHeaders(headers); !valid) {
            co_return failed(parsed->without_user, redirected, valid.error().message);
        }

        HttpRequest next_request = request;
        next_request.url = parsed->without_user;
        next_request.headers = headers;
        next_request.proxy = proxy_.proxyFor(parsed->without_user);
        next_request.connect_timeout = timeouts_.connect;
        next_request.stall_timeout = timeouts_.stall;
        if (timeouts_.request.count() > 0) {
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
            // 0 would be no limit.
            if (left.count() <= 0) {
                co_return failed(parsed->without_user, redirected,
                                 std::format("Operation timed out after {} milliseconds", timeouts_.request.count()));
            }
            next_request.timeout = left;
        }

        HttpResult http = co_await http_.send(std::move(next_request), events);
        if (http.end != HttpEnd::Answered) {
            co_return RequestResult{.http = std::move(http), .url = parsed->without_user, .redirected = redirected};
        }
        auto next = followRedirect(parsed->href, headers, http.status, http.headers, own_referer);
        if (!next) co_return failed(parsed->without_user, redirected, next.error().message);
        if (!*next) {
            co_return RequestResult{.http = std::move(http), .url = parsed->without_user, .redirected = redirected};
        }
        if (++redirects > kMaxRedirects) {
            co_return failed(parsed->without_user, redirected, "too many redirects");
        }
        url = std::move((*next)->url);
        headers = std::move((*next)->headers);
        redirected = true;
    }
}

Requests::Deadline Requests::deadline() const {
    thread_.check();
    if (timeouts_.request.count() <= 0) return Deadline::max();
    // A limit of years, as a file edited by hand can have, stays within what the clock holds.
    return Clock::now() + std::min<std::chrono::milliseconds>(timeouts_.request, std::chrono::hours(24 * 365));
}

}  // namespace dwso
