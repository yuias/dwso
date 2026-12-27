#include "session/url_source.h"

#include <algorithm>
#include <charconv>
#include <expected>
#include <iterator>
#include <optional>
#include <set>
#include <system_error>
#include <utility>
#include <variant>

#include "base/file.h"
#include "base/lowercase.h"
#include "base/utf.h"
#include "model/text.h"
#include "model/url.h"

namespace dwso {
namespace {

FoundUrls expanded(const std::vector<std::string>& urls) {
    FoundUrls found;
    for (const std::string& url : urls) {
        std::vector<std::string> written = expandUrl(url);
        if (written.empty()) {
            ++found.summary.invalid_ranges;
        } else if (found.urls.size() <= kMaxUrlsPerRegistration) {
            // Past the limit only the ranges that cannot be written out are still counted.
            found.urls.insert(found.urls.end(), std::make_move_iterator(written.begin()),
                              std::make_move_iterator(written.end()));
        }
    }
    if (found.urls.size() > kMaxUrlsPerRegistration) {
        found.urls.resize(kMaxUrlsPerRegistration);
        found.summary.truncated = true;
    }
    return found;
}

std::string extensionOf(const std::filesystem::path& path) { return toLowercase(pathText(path.extension())); }

std::vector<std::string> urlsOfFiles(const DroppedFiles& files) {
    std::vector<std::string> urls;
    std::set<std::string> seen;
    for (const DroppedFile& file : files.read) {
        const std::string text = decodeTextFile(file.content);
        std::vector<std::string> found;
        if (extensionOf(file.path) != ".url") {
            found = parseUrlText(text);
        } else if (std::optional<std::string> url = parseInternetShortcut(text)) {
            found.push_back(std::move(*url));
        }
        for (std::string& url : found) {
            // One more than is taken, so that the cut is told.
            if (urls.size() > kMaxUrlsPerRegistration) return urls;
            if (seen.insert(url).second) urls.push_back(std::move(url));
        }
    }
    return urls;
}

bool isAsciiSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

struct Href {
    std::optional<std::string_view> value{};
    size_t end = 0;  // behind what was looked at
};

// The raw value of the first `href` of the tag whose attributes begin at `pos`; nothing when the tag has none, or when
// the text ends before the tag or the value does.
Href hrefOfTag(std::string_view html, size_t pos) {
    std::optional<std::string_view> href;
    const auto skipSpace = [&] {
        while (pos < html.size() && isAsciiSpace(html[pos])) ++pos;
    };
    for (;;) {
        while (pos < html.size() && (isAsciiSpace(html[pos]) || html[pos] == '/')) ++pos;
        if (pos >= html.size()) return {.end = html.size()};
        if (html[pos] == '>') return {.value = href, .end = pos + 1};
        const size_t name_start = pos;
        while (pos < html.size() && !isAsciiSpace(html[pos]) && html[pos] != '=' && html[pos] != '>' &&
               html[pos] != '/') {
            ++pos;
        }
        const std::string_view name = html.substr(name_start, pos - name_start);
        skipSpace();
        if (pos >= html.size() || html[pos] != '=') continue;
        ++pos;
        skipSpace();
        if (pos >= html.size()) return {.end = html.size()};

        std::string_view value;
        if (html[pos] == '"' || html[pos] == '\'') {
            const size_t close = html.find(html[pos], pos + 1);
            if (close == std::string_view::npos) return {.end = html.size()};
            value = html.substr(pos + 1, close - pos - 1);
            pos = close + 1;
        } else {
            const size_t start = pos;
            while (pos < html.size() && !isAsciiSpace(html[pos]) && html[pos] != '>') ++pos;
            // Nothing ends the value, so it may be cut off.
            if (pos >= html.size()) return {.end = html.size()};
            value = html.substr(start, pos - start);
        }
        if (!href && toLowercase(name) == "href") href = value;
    }
}

// The character that a reference such as `amp` or `#x41` stands for.
std::optional<char32_t> referenced(std::string_view name) {
    if (name == "amp") return U'&';
    if (name == "quot") return U'"';
    if (name == "lt") return U'<';
    if (name == "gt") return U'>';
    if (name == "apos") return U'\'';
    if (!name.starts_with('#')) return std::nullopt;
    name.remove_prefix(1);
    int radix = 10;
    if (name.starts_with('x') || name.starts_with('X')) {
        name.remove_prefix(1);
        radix = 16;
    }
    uint32_t code = 0;
    const char* const last = name.data() + name.size();
    const auto [stopped, error] = std::from_chars(name.data(), last, code, radix);
    const bool scalar = code != 0 && code <= 0x10FFFF && (code < 0xD800 || code > 0xDFFF);
    if (error != std::errc() || stopped != last || !scalar) return std::nullopt;
    return static_cast<char32_t>(code);
}

// A reference without `;`, an unknown one and a number that is no character stay as they are written.
std::string decodeEntities(std::string_view text) {
    // The longest reference that is decoded is `&#x10FFFF;`.
    constexpr size_t kLongest = 10;
    std::string out;
    for (;;) {
        const size_t amp = text.find('&');
        out += text.substr(0, amp);
        if (amp == std::string_view::npos) return out;
        text.remove_prefix(amp);
        const size_t semicolon = text.substr(0, kLongest).find(';');
        std::optional<char32_t> found;
        if (semicolon != std::string_view::npos) found = referenced(text.substr(1, semicolon - 1));
        if (found) {
            appendUtf8(out, *found);
            text.remove_prefix(semicolon + 1);
        } else {
            out += '&';
            text.remove_prefix(1);
        }
    }
}

bool hasWhiteSpace(std::string_view text) {
    for (size_t pos = 0; pos < text.size();) {
        if (isWhiteSpace(decodeUtf8(text, pos))) return true;
    }
    return false;
}

std::vector<std::string> urlsOfDrop(const DroppedData& data, const DroppedFiles& files) {
    const auto of = [](const std::optional<std::string>& text) {
        return text ? parseUrlText(*text) : std::vector<std::string>();
    };
    std::vector<std::string> urls = of(data.url);
    // The first line is the URL, and the second the title of the link, which may look like one.
    if (urls.empty() && data.moz_url) {
        urls = parseUrlText(std::string_view(*data.moz_url).substr(0, data.moz_url->find('\n')));
    }
    if (urls.empty()) urls = urlsOfFiles(files);
    if (urls.empty()) urls = of(data.text);
    if (urls.empty()) urls = of(data.url_narrow);
    return urls;
}

}  // namespace

FoundUrls urlsOfText(std::string_view text) { return expanded(parseUrlText(text)); }

DroppedFiles readDroppedFiles(const std::vector<std::filesystem::path>& paths) {
    DroppedFiles files;
    for (const std::filesystem::path& path : paths) {
        const std::string extension = extensionOf(path);
        // Nothing for a directory.
        const std::optional<uint64_t> size = extension == ".url" || extension == ".txt" ? fileSize(path) : std::nullopt;
        if (!size) {
            ++files.skipped;
            continue;
        }
        if (*size > kMaxDroppedFileBytes) {
            ++files.too_large;
            continue;
        }
        std::expected<std::string, FileError> content = readFile(path);
        if (!content) {
            ++files.skipped;
        } else if (content->size() > kMaxDroppedFileBytes) {  // it can have grown meanwhile
            ++files.too_large;
        } else {
            files.read.push_back({.path = path, .content = std::move(*content)});
        }
    }
    return files;
}

std::vector<std::string> htmlLinks(std::string_view html) {
    std::vector<std::string> links;
    std::set<std::string> seen;
    size_t pos = 0;
    // One more than is taken, so that the cut is told.
    while (links.size() <= kMaxUrlsPerRegistration) {
        const size_t open = html.find('<', pos);
        if (open == std::string_view::npos) break;
        const size_t tag = open + 1;
        if (html.substr(tag).starts_with("!--")) {
            // A link that is commented out is none.
            const size_t end = html.find("-->", tag);
            if (end == std::string_view::npos) break;
            pos = end + 3;
            continue;
        }
        const bool anchor =
                tag + 1 < html.size() && (html[tag] == 'a' || html[tag] == 'A') && isAsciiSpace(html[tag + 1]);
        if (!anchor) {
            pos = tag;
            continue;
        }
        const Href href = hrefOfTag(html, tag + 1);
        pos = href.end;
        if (!href.value) continue;
        const std::string decoded = decodeEntities(*href.value);
        const std::string url(trimWhiteSpace(decoded));
        if (isDownloadUrl(url) && !hasWhiteSpace(url) && seen.insert(url).second) links.push_back(url);
    }
    return links;
}

FoundUrls urlsOfInput(const UrlInput& input, const DroppedFiles& files) {
    if (const auto* const pasted = std::get_if<PastedData>(&input)) {
        std::vector<std::string> urls = parseUrlText(pasted->text);
        if (urls.empty() && pasted->html) urls = htmlLinks(*pasted->html);
        return expanded(urls);
    }
    const auto& dropped = std::get<DroppedData>(input);
    FoundUrls found = expanded(urlsOfDrop(dropped, files));
    found.skipped_files = files.skipped + dropped.skipped_paths;
    found.too_large = files.too_large + dropped.too_large;
    return found;
}

}  // namespace dwso
