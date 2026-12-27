#include "session/url_source.h"

#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "model/url.h"

namespace dwso {

FoundUrls urlsOfText(std::string_view text) {
    FoundUrls found;
    for (const std::string& url : parseUrlText(text)) {
        std::vector<std::string> expanded = expandUrl(url);
        if (expanded.empty()) {
            ++found.summary.invalid_ranges;
        } else if (found.urls.size() <= kMaxUrlsPerRegistration) {
            // Past the limit only the ranges that cannot be written out are still counted.
            found.urls.insert(found.urls.end(), std::make_move_iterator(expanded.begin()),
                              std::make_move_iterator(expanded.end()));
        }
    }
    if (found.urls.size() > kMaxUrlsPerRegistration) {
        found.urls.resize(kMaxUrlsPerRegistration);
        found.summary.truncated = true;
    }
    return found;
}

}  // namespace dwso
