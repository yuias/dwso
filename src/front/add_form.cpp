#include "front/add_form.h"

#include <vector>

#include "base/utf.h"
#include "model/naming.h"
#include "model/url.h"

namespace dwso {
namespace {

// The name that the list shows for a new download of this URL.
std::string nameOf(const std::string& url) { return sanitizeFilename(filenameFromUrl(url)); }

}  // namespace

std::optional<RangeFacts> rangeOf(std::string_view typed) {
    const std::string url(trimWhiteSpace(typed));
    const std::vector<std::string> urls = expandUrl(url);
    if (urls.size() == 1 && urls.front() == url) return std::nullopt;
    if (urls.empty()) return RangeFacts{};
    return RangeFacts{.count = urls.size(), .first = nameOf(urls.front()), .last = nameOf(urls.back())};
}

std::optional<AddProblem> addProblem(std::string_view url, bool expand) {
    if (!isDownloadUrl(url)) return AddProblem::Url;
    if (expand && expandUrl(url).empty()) return AddProblem::Range;
    return std::nullopt;
}

std::string previewName(const PreviewInfo& info, const std::string& url) {
    return info.filename ? sanitizeFilename(*info.filename) : nameOf(url);
}

}  // namespace dwso
