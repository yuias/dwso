#ifndef DWSO_ENGINE_RESPONSE_H_
#define DWSO_ENGINE_RESPONSE_H_

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/error.h"
#include "model/messages.h"

// What is read from the answer of a server.

namespace dwso {

struct ServerInfo {
    long status = 0;
    std::optional<uint64_t> size = std::nullopt;
    bool resume_supported = false;
    std::optional<std::string> etag = std::nullopt;
    std::optional<std::string> last_modified = std::nullopt;
    std::optional<std::string> filename = std::nullopt;  // of Content-Disposition
    std::optional<std::string> content_type = std::nullopt;
    std::map<std::string, std::string> headers{};  // the useful ones, with names in lower case
    std::optional<std::string> auth_realm = std::nullopt;
};

// A value with a byte outside ASCII or a control character other than tab counts as absent.
ServerInfo readResponse(long status, std::span<const Header> headers);

// `HTTP 404 - Not Found`.
std::string statusText(long status);

struct ContentRange {
    uint64_t first = 0;
    uint64_t last = 0;
    std::optional<uint64_t> total = std::nullopt;  // none for `*`
};

// `bytes <first>-<last>/<total or *>`. Nothing for any other text, and for numbers that contradict each other.
std::optional<ContentRange> parseContentRange(std::string_view value);

struct NextRequest {
    std::string url{};
    std::vector<Header> headers{};
};

// The request that follows the answer to one for `url` with these headers; nothing when the answer is no redirect or
// names no place to go. `own_referer` is the Referer of the first request of the chain.
//
// On the way to another host, port or scheme the headers with credentials are removed. The caller passes on the headers
// that it gets, so they stay away, also on the way back.
std::expected<std::optional<NextRequest>, Error> followRedirect(const std::string& url, std::vector<Header> headers,
                                                                long status, std::span<const Header> response,
                                                                const std::optional<std::string>& own_referer);

}  // namespace dwso

#endif  // DWSO_ENGINE_RESPONSE_H_
