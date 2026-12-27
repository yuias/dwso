#include "engine/response.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/utf.h"
#include "engine/url.h"
#include "model/messages.h"

namespace dwso {
namespace {

// The headers of which the values are kept.
constexpr std::array<std::string_view, 16> kUsefulHeaders{
        "accept-ranges",    "content-range", "etag",           "last-modified",       "cache-control",
        "expires",          "content-type",  "content-length", "content-disposition", "content-encoding",
        "server",           "x-request-id",  "x-served-by",    "retry-after",         "x-ratelimit-remaining",
        "x-ratelimit-reset"};

char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool sameName(std::string_view a, std::string_view b) { return std::ranges::equal(a, b, {}, lowerAscii, lowerAscii); }

const Header* findHeader(std::span<const Header> headers, std::string_view name) {
    const auto found = std::ranges::find_if(headers, [&](const Header& header) { return sameName(header.name, name); });
    return found == headers.end() ? nullptr : &*found;
}

bool isText(std::string_view value) {
    return std::ranges::all_of(value, [](char c) { return (c >= ' ' && c < '\x7f') || c == '\t'; });
}

// The value of the first header of this name.
std::optional<std::string> textValue(std::span<const Header> headers, std::string_view name) {
    const Header* header = findHeader(headers, name);
    if (!header || !isText(header->value)) return std::nullopt;
    return header->value;
}

std::optional<uint64_t> parseNumber(std::string_view text) {
    uint64_t number = 0;
    const char* const end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;
    return number;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    const char lower = lowerAscii(c);
    return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
}

// A `%` that two hex digits do not follow stays as it is.
std::string percentDecode(std::string_view text) {
    std::string decoded;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && hexDigit(text[i + 1]) >= 0 && hexDigit(text[i + 2]) >= 0) {
            decoded += static_cast<char>(hexDigit(text[i + 1]) * 16 + hexDigit(text[i + 2]));
            i += 2;
        } else {
            decoded += text[i];
        }
    }
    return decoded;
}

std::string_view trimBlanks(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

// `filename*` comes before `filename`. The keys are looked for as they are written here, and only UTF-8 is read.
std::optional<std::string> dispositionFilename(std::string_view value) {
    constexpr std::string_view kExtended = "filename*=";
    constexpr std::string_view kPlain = "filename=";
    if (const size_t at = value.find(kExtended); at != std::string_view::npos) {
        std::string_view rest = value.substr(at + kExtended.size());
        while (rest.starts_with('"')) rest.remove_prefix(1);
        if (const size_t tick = rest.find("''"); tick != std::string_view::npos) {
            const std::string_view encoded = rest.substr(tick + 2);
            std::string name = percentDecode(trimBlanks(encoded.substr(0, encoded.find_first_of(";\""))));
            // A name in another encoding gives no name at all, not that of `filename`.
            if (!isUtf8(name)) return std::nullopt;
            if (!name.empty()) return name;
        }
    }

    const size_t at = value.find(kPlain);
    if (at == std::string_view::npos) return std::nullopt;
    std::string_view rest = value.substr(at + kPlain.size());
    std::string name;
    if (rest.starts_with('"')) {
        for (size_t i = 1; i < rest.size() && rest[i] != '"'; ++i) {
            if (rest[i] == '\\' && ++i == rest.size()) break;
            name += rest[i];
        }
    } else {
        name = trimBlanks(rest.substr(0, rest.find(';')));
    }
    if (name.empty()) return std::nullopt;
    return name;
}

std::optional<std::string> realmOf(std::string_view challenge) {
    constexpr std::string_view kKey = "realm=";
    const size_t at = challenge.find(kKey);
    if (at == std::string_view::npos) return std::nullopt;
    std::string_view rest = challenge.substr(at + kKey.size());
    if (rest.starts_with('"')) {
        rest.remove_prefix(1);
        return std::string(rest.substr(0, rest.find('"')));
    }
    rest = trimBlanks(rest);
    if (rest.empty()) return std::nullopt;
    return std::string(rest.substr(0, rest.find_first_of(" \t")));
}

}  // namespace

ServerInfo readResponse(long status, std::span<const Header> headers) {
    ServerInfo info{.status = status,
                    .etag = textValue(headers, "etag"),
                    .last_modified = textValue(headers, "last-modified"),
                    .content_type = textValue(headers, "content-type")};
    if (const auto length = textValue(headers, "content-length")) info.size = parseNumber(*length);
    info.resume_supported = textValue(headers, "accept-ranges") == "bytes";
    if (const auto disposition = textValue(headers, "content-disposition")) {
        info.filename = dispositionFilename(*disposition);
    }
    for (const Header& header : headers) {
        std::string name = header.name;
        std::ranges::transform(name, name.begin(), lowerAscii);
        if (std::ranges::contains(kUsefulHeaders, name) && isText(header.value)) {
            info.headers.insert_or_assign(std::move(name), header.value);
        }
    }
    if (status == 401 || status == 407) {
        const auto challenge = textValue(headers, status == 401 ? "www-authenticate" : "proxy-authenticate");
        if (challenge) info.auth_realm = realmOf(*challenge);
    }
    return info;
}

std::string statusText(long status) {
    const auto text = [status](std::string_view description) {
        return std::format("HTTP {} - {}", status, description);
    };
    switch (status) {
        case 400: return text("Bad Request");
        case 401: return text("Unauthorized");
        case 403: return text("Forbidden");
        case 404: return text("Not Found");
        case 410: return text("Gone");
        case 429: return text("Too Many Requests");
        case 500: return text("Internal Server Error");
        case 502: return text("Bad Gateway");
        case 503: return text("Service Unavailable");
        case 504: return text("Gateway Timeout");
        default: break;
    }
    const std::string_view kind = status >= 400 && status < 500 ? "Client Error"
                                  : status >= 500               ? "Server Error"
                                                                : "HTTP Error";
    return text(std::format("{} ({})", kind, status));
}

std::optional<ContentRange> parseContentRange(std::string_view value) {
    constexpr std::string_view kUnit = "bytes ";
    if (!sameName(value.substr(0, kUnit.size()), kUnit)) return std::nullopt;
    value.remove_prefix(kUnit.size());
    const size_t dash = value.find('-');
    const size_t slash = value.find('/');
    if (dash == std::string_view::npos || slash == std::string_view::npos || slash < dash) return std::nullopt;

    // from_chars takes neither a sign nor a blank for an unsigned number, and reports one that is too large.
    const auto first = parseNumber(value.substr(0, dash));
    const auto last = parseNumber(value.substr(dash + 1, slash - dash - 1));
    // The largest number cannot be the last byte, because the length would not fit.
    if (!first || !last || *first > *last || *last == std::numeric_limits<uint64_t>::max()) return std::nullopt;
    ContentRange range{.first = *first, .last = *last};

    const std::string_view total = value.substr(slash + 1);
    if (total != "*") {
        range.total = parseNumber(total);
        if (!range.total || *range.total <= range.last) return std::nullopt;
    }
    return range;
}

std::expected<std::optional<NextRequest>, Error> followRedirect(const std::string& url, std::vector<Header> headers,
                                                                long status, std::span<const Header> response,
                                                                const std::optional<std::string>& own_referer) {
    if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) return std::nullopt;
    const Header* location = findHeader(response, "location");
    if (!location) return std::nullopt;
    // A Location in UTF-8 is resolved like any other; one that is not UTF-8 resolves to nothing.
    const auto previous = parseUrl(url);
    const auto next = previous ? resolveUrl(url, location->value) : std::nullopt;
    if (!next) return std::nullopt;
    if (next->scheme != "http" && next->scheme != "https") {
        return std::unexpected(
                Error{std::format("redirect to a URL that is not http or https: {}", next->without_user)});
    }

    if (next->scheme != previous->scheme || next->host != previous->host || next->port != previous->port) {
        std::erase_if(headers, [](const Header& header) {
            return sameName(header.name, "authorization") || sameName(header.name, "cookie") ||
                   sameName(header.name, "cookie2") || sameName(header.name, "proxy-authorization") ||
                   sameName(header.name, "www-authenticate");
        });
    }

    std::erase_if(headers, [](const Header& header) { return sameName(header.name, "referer"); });
    // A URL of https is not told to a server that is asked over http.
    if (previous->scheme != "https" || next->scheme != "http") {
        headers.push_back({.name = "Referer", .value = previous->without_user});
    } else if (own_referer) {
        headers.push_back({.name = "Referer", .value = *own_referer});
    }
    return NextRequest{.url = next->href, .headers = std::move(headers)};
}

}  // namespace dwso
