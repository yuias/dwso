#ifndef DWSO_SESSION_URL_SOURCE_H_
#define DWSO_SESSION_URL_SOURCE_H_

#include <string>
#include <string_view>
#include <vector>

#include "contract/notice.h"

// Finding the URLs in what the user hands over.

namespace dwso {

// The URLs of one registration, to be added as they are written.
struct FoundUrls {
    std::vector<std::string> urls{};
    AddSummary summary{};  // what is known before they are added: invalid_ranges and truncated
};

// The URLs of a pasted text, each range such as `[1-3]` written out, at most kMaxUrlsPerRegistration.
FoundUrls urlsOfText(std::string_view text);

}  // namespace dwso

#endif  // DWSO_SESSION_URL_SOURCE_H_
