#include "engine/url.h"

#include <ada.h>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "base/utf.h"
#include "model/config.h"

namespace dwso {
namespace {

constexpr uint64_t kMaxExpansion = 1000;

// Ada takes only well-formed UTF-8.
std::optional<ada::url_aggregator> parseWithAda(std::string_view url, const ada::url_aggregator* base = nullptr) {
    if (!isUtf8(url)) return std::nullopt;
    auto parsed = ada::parse<ada::url_aggregator>(url, base);
    if (!parsed) return std::nullopt;
    return std::move(*parsed);
}

uint16_t portOf(const ada::url_aggregator& url) {
    const std::string_view text = url.get_port();  // empty for the port of the scheme
    uint16_t port = 0;
    if (!text.empty()) {
        std::from_chars(text.data(), text.data() + text.size(), port);
        return port;
    }
    const std::string_view protocol = url.get_protocol();
    if (protocol == "http:" || protocol == "ws:") return 80;
    if (protocol == "https:" || protocol == "wss:") return 443;
    if (protocol == "ftp:") return 21;
    return 0;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

ParsedUrl describe(ada::url_aggregator url) {
    url.set_hash("");
    ParsedUrl parsed{.href = std::string(url.get_href()),
                     .scheme = std::string(url.get_protocol()),
                     .host = std::string(url.get_hostname()),
                     .port = portOf(url)};
    parsed.scheme.pop_back();  // the `:`
    const std::string user = percentDecode(url.get_username());
    const std::string password = percentDecode(url.get_password());
    if ((!user.empty() || !password.empty()) && isUtf8(user) && isUtf8(password)) {
        parsed.credentials = user + ':' + password;
    }
    url.set_username("");
    url.set_password("");
    parsed.without_user = std::string(url.get_href());
    return parsed;
}

// The position after the digits that begin at `pos`.
size_t skipDigits(std::string_view text, size_t pos) {
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
    return pos;
}

struct Range {
    std::string_view text;  // with the brackets
    std::string_view first;
    std::string_view last;
};

std::optional<Range> findRange(std::string_view url) {
    for (size_t open = url.find('['); open != std::string_view::npos; open = url.find('[', open + 1)) {
        const size_t dash = skipDigits(url, open + 1);
        if (dash == open + 1 || dash == url.size() || url[dash] != '-') continue;
        const size_t close = skipDigits(url, dash + 1);
        if (close == dash + 1 || close == url.size() || url[close] != ']') continue;
        return Range{.text = url.substr(open, close + 1 - open),
                     .first = url.substr(open + 1, dash - open - 1),
                     .last = url.substr(dash + 1, close - dash - 1)};
    }
    return std::nullopt;
}

}  // namespace

std::optional<ParsedUrl> parseUrl(std::string_view url) {
    auto parsed = parseWithAda(url);
    if (!parsed) return std::nullopt;
    return describe(std::move(*parsed));
}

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

std::optional<ParsedUrl> resolveUrl(std::string_view base, std::string_view location) {
    const auto parsed_base = parseWithAda(base);
    if (!parsed_base) return std::nullopt;
    auto parsed = parseWithAda(location, &*parsed_base);
    if (!parsed) return std::nullopt;
    return describe(std::move(*parsed));
}

std::string loggableUrl(std::string_view url) {
    const auto parsed = parseUrl(url);
    if (!parsed || parsed->host.empty()) return "<invalid URL>";
    // The first `?` starts the query: the host has none, and the path has it percent-encoded.
    return parsed->without_user.substr(0, parsed->without_user.find('?'));
}

bool isDownloadUrl(std::string_view url) {
    const auto parsed = parseWithAda(url);
    if (!parsed) return false;
    const std::string_view protocol = parsed->get_protocol();
    return protocol == "http:" || protocol == "https:" || protocol == "ftp:" || protocol == "ftps:";
}

std::vector<std::string> expandUrl(std::string_view url) {
    const auto range = findRange(url);
    if (!range) return {std::string(url)};
    uint64_t start = 0;
    uint64_t end = 0;
    // A number that does not fit makes this no range.
    if (std::from_chars(range->first.data(), range->first.data() + range->first.size(), start).ec != std::errc{} ||
        std::from_chars(range->last.data(), range->last.data() + range->last.size(), end).ec != std::errc{}) {
        return {std::string(url)};
    }
    if (end < start || end - start >= kMaxExpansion) return {};

    const size_t width = range->first.size() > 1 && range->first.front() == '0' ? range->first.size() : 0;
    std::vector<std::string> urls;
    // Counted from 0, because `end` can be the largest number.
    for (uint64_t i = 0; i <= end - start; ++i) {
        const std::string number = std::format("{:0{}}", start + i, width);
        std::string expanded;
        size_t copied = 0;
        for (size_t at = url.find(range->text); at != std::string_view::npos; at = url.find(range->text, copied)) {
            expanded.append(url.substr(copied, at - copied)).append(number);
            copied = at + range->text.size();
        }
        expanded.append(url.substr(copied));
        urls.push_back(std::move(expanded));
    }
    return urls;
}

std::optional<std::string> refererFor(const Referrer& policy, std::string_view url) {
    switch (policy.policy) {
        case ReferrerPolicy::None: return std::nullopt;
        case ReferrerPolicy::SameAsUrl: return std::string(url);
        case ReferrerPolicy::Custom:
            if (policy.custom.empty()) return std::nullopt;
            return policy.custom;
        case ReferrerPolicy::UrlPath:
        case ReferrerPolicy::UrlOrigin: break;
    }

    const auto parsed = parseWithAda(url);
    if (!parsed || parsed->get_hostname().empty()) return std::nullopt;
    const bool with_path = policy.policy == ReferrerPolicy::UrlPath;
    std::string referer = std::format("{}//", parsed->get_protocol());
    if (with_path && (!parsed->get_username().empty() || !parsed->get_password().empty())) {
        referer += parsed->get_username();
        if (!parsed->get_password().empty()) referer.append(":").append(parsed->get_password());
        referer += '@';
    }
    // The host of a scheme such as `ftps` keeps its case.
    for (const char c : parsed->get_hostname()) {
        referer += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    if (!parsed->get_port().empty()) referer.append(":").append(parsed->get_port());

    const std::string_view path = parsed->get_pathname();
    const size_t slash = path.rfind('/');
    referer += with_path && slash != std::string_view::npos ? path.substr(0, slash + 1) : std::string_view("/");
    return referer;
}

}  // namespace dwso
