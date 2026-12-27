#ifndef DWSO_MODEL_URL_H_
#define DWSO_MODEL_URL_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "model/config.h"

// URLs as the WHATWG URL Standard reads and writes them.

namespace dwso {

// A URL in that form. The fragment is dropped, because it is never sent.
struct ParsedUrl {
    std::string href{};
    std::string scheme{};        // without `:`
    std::string host{};          // without the port; an IPv6 address is in brackets
    uint16_t port = 0;           // that of the scheme when the URL names none; 0 when the scheme has none
    std::string without_user{};  // href without user and password
    // `user:password`, percent-decoded; empty when the URL names neither, or when one of them is not UTF-8 then.
    std::string credentials{};
};

std::optional<ParsedUrl> parseUrl(std::string_view url);
// A `%` that two hex digits do not follow stays as it is.
std::string percentDecode(std::string_view text);
// `location` as a reference that is found on the page `base`.
std::optional<ParsedUrl> resolveUrl(std::string_view base, std::string_view location);

// The URL as a log or an error message may show it: scheme, host, port and path, without user, password, query and
// fragment. `<invalid URL>` for a text that is no URL with a host, because what of it is a credential is not known
// then: `user:password@host/path` reads as a URL of the scheme `user`.
std::string loggableUrl(std::string_view url);

// Whether the text is a URL that can be queued. `ftp` and `ftps` are accepted, although the download of one
// fails.
bool isDownloadUrl(std::string_view url);

// One URL for each number of the first `[start-end]` in the text, padded with zeros when the start is written so; the
// text itself when it has none. None at all when the range ends before it starts or has more than 1,000 numbers.
std::vector<std::string> expandUrl(std::string_view url);

// The Referer that the policy gives for the download of this URL. Nothing when the policy sends none, or when it needs
// the host of a URL that has none.
std::optional<std::string> refererFor(const Referrer& policy, std::string_view url);

// The most URLs that one paste, drop or added range may give.
inline constexpr size_t kMaxUrlsPerRegistration = 1000;

// The URLs of a pasted or dropped text, in its order, each once and as written: a line that holds nothing else, or
// each word that is one, without the brackets and quotes around it. Stops after one URL more than
// kMaxUrlsPerRegistration, so that the caller sees that the text has more.
std::vector<std::string> parseUrlText(std::string_view text);

// The URL of the text of an Internet Shortcut (`.url`) file: the first `URL` of its `[InternetShortcut]` section, when
// that is a URL that can be queued.
std::optional<std::string> parseInternetShortcut(std::string_view content);

}  // namespace dwso

#endif  // DWSO_MODEL_URL_H_
