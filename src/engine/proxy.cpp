#include "engine/proxy.h"

#include <algorithm>
#include <asio/ip/address.hpp>
#include <asio/ip/address_v4.hpp>
#include <asio/ip/address_v6.hpp>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "base/utf.h"
#include "model/url.h"
#include "model/proxy_sources.h"

namespace dwso {
namespace {

constexpr std::string_view kDigits = "0123456789";
constexpr std::string_view kLetters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool sameText(std::string_view a, std::string_view b) { return std::ranges::equal(a, b, {}, lowerAscii, lowerAscii); }

bool isDigits(std::string_view text) {
    return !text.empty() && text.find_first_not_of(kDigits) == std::string_view::npos;
}

// A number written with digits only, up to `limit`.
std::optional<unsigned> parseNumber(std::string_view text, unsigned limit) {
    unsigned number = 0;
    if (!isDigits(text) || std::from_chars(text.data(), text.data() + text.size(), number).ec != std::errc{} ||
        number > limit) {
        return std::nullopt;
    }
    return number;
}

// Four numbers of one to three digits. `010` is read in a network, and not in a single address.
std::optional<asio::ip::address_v4> parseV4(std::string_view text, bool leading_zeros) {
    asio::ip::address_v4::bytes_type bytes{};
    size_t count = 0;
    for (const auto part : std::views::split(text, '.')) {
        const std::string_view digits(part.begin(), part.end());
        const auto number = parseNumber(digits, 255);
        if (count == bytes.size() || !number || digits.size() > 3) return std::nullopt;
        if (!leading_zeros && digits.size() > 1 && digits.front() == '0') return std::nullopt;
        bytes[count++] = static_cast<unsigned char>(*number);
    }
    if (count != bytes.size()) return std::nullopt;
    return asio::ip::address_v4(bytes);
}

std::optional<asio::ip::address> parseAddress(std::string_view text, bool leading_zeros = false) {
    if (const auto v4 = parseV4(text, leading_zeros)) return *v4;
    // Asio asks Windows, which also reads brackets, ports and zones. Only the plain form is an address here.
    if (std::ranges::count(text, ':') < 2 || text.find_first_not_of("0123456789abcdefABCDEF:.") != text.npos) {
        return std::nullopt;
    }
    std::error_code error;
    const auto v6 = asio::ip::make_address_v6(std::string(text), error);
    if (error) return std::nullopt;
    return v6;
}

// Whether the authority of a proxy setting may be written so.
bool isAuthority(std::string_view text) {
    constexpr std::string_view kMarks = "!$&'()*+,-.:;=@[]_~%";
    unsigned colons = 0;
    bool opened = false;
    bool closed = false;
    bool percent = false;
    for (const char c : text) {
        if (kDigits.find(c) == std::string_view::npos && kLetters.find(c) == std::string_view::npos &&
            kMarks.find(c) == std::string_view::npos) {
            return false;
        }
        if (c == '%') {
            percent = true;
        } else if (c == ':') {
            if (++colons > 8) return false;
        } else if (c == '[') {
            if (percent || opened) return false;
            opened = true;
        } else if (c == ']') {
            if (!opened || closed) return false;
            closed = true;
            // Those were of an IPv6 address.
            colons = 0;
            percent = false;
        } else if (c == '@') {
            // Those were of the user and the password.
            colons = 0;
            percent = false;
        }
    }
    return !text.empty() && opened == closed && colons <= 1 && text.back() != '@' && !percent;
}

// A proxy setting as libcurl takes it; empty when it names no proxy. The port is always written, because libcurl takes
// 1080 for a proxy without one instead of the port of the scheme.
std::string proxyUrl(std::string_view value) {
    std::string scheme = "http";
    std::string_view rest = value;
    bool has_scheme = false;
    if (const size_t end = value.find("://"); end != std::string_view::npos && value.find(':') == end) {
        scheme = value.substr(0, end);
        if (sameText(scheme, "http")) {
            scheme = "http";
        } else if (sameText(scheme, "https")) {
            scheme = "https";
        } else if (scheme != "socks4" && scheme != "socks4a" && scheme != "socks5" && scheme != "socks5h") {
            return {};
        }
        rest.remove_prefix(end + 3);
        has_scheme = true;
    }

    const std::string_view authority = rest.substr(0, rest.find_first_of("/?#"));
    // A path is allowed after a scheme only, and is not used.
    const std::string_view path = rest.substr(authority.size(), rest.find('#') - authority.size());
    if (!isAuthority(authority) || (!has_scheme && authority.size() != rest.size()) ||
        std::ranges::any_of(path, [](char c) { return (c >= '\0' && c <= ' ') || c == '\x7f'; })) {
        return {};
    }

    const size_t at = authority.find('@');
    const std::string_view user = at == std::string_view::npos ? std::string_view() : authority.substr(0, at + 1);
    const std::string_view host_port = authority.substr(user.size());
    if (!isAuthority(host_port)) return {};

    // The colons of an IPv6 address are inside its brackets.
    const size_t bracket = host_port.rfind(']');
    const size_t colon = host_port.find(':', bracket == std::string_view::npos ? 0 : bracket);
    const std::string_view host = host_port.substr(0, colon);
    std::optional<unsigned> port;
    if (colon != std::string_view::npos) port = parseNumber(host_port.substr(colon + 1), 65535);
    if (!port) port = scheme == "http" ? 80 : scheme == "https" ? 443 : 1080;
    return std::format("{}://{}{}:{}", scheme, user, host, *port);
}

// `10.*` and `10.*.*.*` as `10.0.0.0/8`; any other entry as it is.
std::string wildcardToNetwork(std::string_view entry) {
    std::string network;
    unsigned numbers = 0;
    bool wildcard = false;
    for (const auto range : std::views::split(entry, '.')) {
        std::string_view part(range.begin(), range.end());
        if (part == "*") {
            wildcard = true;
            continue;
        }
        if (part.starts_with('+')) part.remove_prefix(1);
        const auto number = parseNumber(part, 255);
        if (wildcard || !number || ++numbers > 3) return std::string(entry);
        network += std::format("{}.", *number);
    }
    if (!wildcard || numbers == 0) return std::string(entry);
    for (unsigned i = numbers; i < 4; ++i) network += "0.";
    network.pop_back();
    return std::format("{}/{}", network, numbers * 8);
}

// The entries of a list in the settings of Windows, which semicolons or white space separate.
std::vector<std::string_view> entriesOf(std::string_view list) {
    constexpr std::string_view kSeparators = "; \t\r\n";
    std::vector<std::string_view> entries;
    for (size_t start = list.find_first_not_of(kSeparators); start != std::string_view::npos;) {
        const size_t end = std::min(list.find_first_of(kSeparators, start), list.size());
        entries.push_back(list.substr(start, end - start));
        start = list.find_first_not_of(kSeparators, end);
    }
    return entries;
}

// What the ProxyServer of Windows names for `protocol`. The value is one proxy for all, or entries such as
// `http=a:1;https=b:2`. An entry of a protocol serves that one only; one without a protocol serves those that have no
// entry of their own.
std::string_view serverFor(std::string_view server, std::string_view protocol) {
    const std::vector<std::string_view> entries = entriesOf(server);
    // The documentation of WinINet and WinHTTP does not say what `socks=` alone stands for. It stays a whole value,
    // which names a proxy that cannot be reached, so that no request goes past the SOCKS proxy unnoticed.
    if (entries.size() == 1 && sameText(entries.front().substr(0, 6), "socks=")) return entries.front();
    std::string_view for_all;
    for (const std::string_view entry : entries) {
        const size_t equals = entry.find('=');
        const std::string_view name = entry.substr(0, equals);
        // Only letters before the `=`, so that one in the password of a proxy does not make its entry one of a
        // protocol.
        if (equals != std::string_view::npos && name.find_first_not_of(kLetters) == std::string_view::npos) {
            if (sameText(name, protocol)) return entry.substr(equals + 1);
        } else if (for_all.empty()) {
            for_all = entry;
        }
    }
    return for_all;
}

// The ProxyOverride of Windows in the form of NO_PROXY.
std::string bypassList(std::string_view override_list) {
    std::string list;
    for (const std::string_view entry : entriesOf(override_list)) {
        if (!list.empty()) list += ',';
        list += wildcardToNetwork(trimWhiteSpace(entry));
    }
    for (size_t at = list.find("*."); at != std::string::npos; at = list.find("*.", at)) list.erase(at, 2);
    return list;
}

// Whether the domain is `entry` or lies below it.
bool isWithin(std::string_view domain, std::string_view entry) {
    if (sameText(entry, domain) || (entry.starts_with('.') && sameText(entry.substr(1), domain))) return true;
    if (domain.size() > entry.size() && sameText(domain.substr(domain.size() - entry.size()), entry)) {
        return entry.starts_with('.') || domain[domain.size() - entry.size() - 1] == '.';
    }
    return entry == "*";
}

}  // namespace

ProxyRules::ProxyRules(const ProxySources& sources) {
    std::string http = sources.http;
    std::string https = sources.https;
    std::string no = sources.no;
    if (sources.system_enabled) {
        if (http.empty()) http = serverFor(sources.system_server, "http");
        if (https.empty()) https = serverFor(sources.system_server, "https");
        if (no.empty()) {
            no = bypassList(sources.system_bypass);
            local_ = std::ranges::any_of(entriesOf(sources.system_bypass),
                                         [](std::string_view entry) { return sameText(entry, "<local>"); });
        }
    }
    const std::string all = proxyUrl(sources.all);
    http_ = proxyUrl(http);
    if (http_.empty()) http_ = all;
    https_ = proxyUrl(https);
    if (https_.empty()) https_ = all;

    for (const auto part : std::views::split(no, ',')) {
        const std::string_view entry = trimWhiteSpace(std::string_view(part.begin(), part.end()));
        const size_t slash = entry.find('/');
        if (slash != std::string_view::npos) {
            const auto address = parseAddress(entry.substr(0, slash), true);
            const std::string_view length = entry.substr(slash + 1);
            if (address) {
                const bool v4 = address->is_v4();
                const auto prefix = parseNumber(length, v4 ? 32 : 128);
                if (prefix && length.size() <= (v4 ? 2U : 3U)) {
                    networks_.push_back({.address = *address, .prefix = *prefix});
                    continue;
                }
            }
        }
        if (const auto address = parseAddress(entry)) {
            networks_.push_back({.address = *address, .prefix = address->is_v4() ? 32U : 128U});
        } else if (!entry.empty()) {
            domains_.emplace_back(entry);
        }
    }
}

bool ProxyRules::bypasses(std::string_view host) const {
    if (host.starts_with('[') && host.ends_with(']')) host = host.substr(1, host.size() - 2);
    const auto address = parseAddress(host);
    // An address is compared with the addresses only, so not even `*` covers it.
    if (!address) {
        return (local_ && !host.contains('.')) ||
               std::ranges::any_of(domains_, [&](const std::string& entry) { return isWithin(host, entry); });
    }
    return std::ranges::any_of(networks_, [&](const Network& network) {
        if (network.address.is_v4() != address->is_v4()) return false;
        const auto sharesPrefix = [&](const auto& a, const auto& b) {
            for (unsigned bit = 0; bit < network.prefix; ++bit) {
                if (((a[bit / 8] ^ b[bit / 8]) & (0x80 >> (bit % 8))) != 0) return false;
            }
            return true;
        };
        if (address->is_v4()) return sharesPrefix(network.address.to_v4().to_bytes(), address->to_v4().to_bytes());
        return sharesPrefix(network.address.to_v6().to_bytes(), address->to_v6().to_bytes());
    });
}

std::string ProxyRules::proxyFor(std::string_view url) const {
    const auto parsed = parseUrl(url);
    if (!parsed || bypasses(parsed->host)) return {};
    if (parsed->scheme == "http") return http_;
    if (parsed->scheme == "https") return https_;
    return {};
}

}  // namespace dwso
