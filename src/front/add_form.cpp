#include "front/add_form.h"

#include <utility>
#include <vector>

#include "base/utf.h"
#include "model/naming.h"
#include "model/text.h"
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

bool asksPreview(bool expand, bool skip_preview) { return !expand && !skip_preview; }

std::string previewName(const PreviewInfo& info, const std::string& url) {
    return info.filename ? sanitizeFilename(*info.filename) : nameOf(url);
}

PreviewText previewText(const Translator& translator, const std::string& url,
                        const std::optional<std::expected<PreviewInfo, std::string>>& answer) {
    const Translator& t = translator;
    if (!answer) return {.waiting = t.text("preview-loading")};
    if (!*answer) return {.note = t.text("preview-failed")};
    const PreviewInfo& info = **answer;
    if (info.status >= 400) return {.note = t.text("gui-preview-http", {{"status", std::to_string(info.status)}})};
    PreviewText text;
    const auto add = [&text](std::string key, std::string name, std::string value) {
        text.facts.push_back({.key = std::move(key), .name = std::move(name), .value = std::move(value)});
    };
    add("name", t.text("gui-column-name"), previewName(info, url));
    add("size", t.text("gui-column-size"), info.size ? formatSize(*info.size) : t.text("preview-size-unknown"));
    add("resume", t.text("gui-preview-resume"),
        t.text(info.resume_supported ? "dialog-choice-yes" : "dialog-choice-no"));
    if (info.last_modified) add("modified", t.text("gui-preview-modified"), *info.last_modified);
    if (info.etag) add("etag", t.text("gui-preview-etag"), *info.etag);
    return text;
}

}  // namespace dwso
