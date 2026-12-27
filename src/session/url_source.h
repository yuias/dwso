#ifndef DWSO_SESSION_URL_SOURCE_H_
#define DWSO_SESSION_URL_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "contract/intent.h"
#include "contract/notice.h"

// Finding the URLs in what the user hands over.

namespace dwso {

// The URLs of one registration, to be added as they are written.
struct FoundUrls {
    std::vector<std::string> urls{};
    AddSummary summary{};  // what is known before they are added: invalid_ranges and truncated
    // Of a drop: the files that were not read, and the formats and files that were too large.
    size_t skipped_files = 0;
    size_t too_large = 0;
};

// The largest dropped file that is read.
inline constexpr uint64_t kMaxDroppedFileBytes = 1024 * 1024;

struct DroppedFile {
    std::filesystem::path path{};
    std::string content{};
};

// What was read of the files of a drop.
struct DroppedFiles {
    std::vector<DroppedFile> read{};
    size_t skipped = 0;  // directories, other extensions and files that could not be read
    size_t too_large = 0;
};

// Reads the `.url` and `.txt` files among the paths, which are not moved or changed. It waits for the disk.
DroppedFiles readDroppedFiles(const std::vector<std::filesystem::path>& paths);

// The `href` of each `<a>` of a fragment of HTML that is a URL that can be queued, each once, in their order. A tag or
// a value that the fragment cuts off gives nothing.
std::vector<std::string> htmlLinks(std::string_view html);

// The URLs of a text, as those of a paste are taken.
FoundUrls urlsOfText(std::string_view text);

// The URLs of a drop or a paste, each range such as `[1-3]` written out, at most kMaxUrlsPerRegistration. Of a drop,
// the first of its formats and files that has a URL counts; of a paste, the links of its HTML count only when its text
// has no URL. `files` are those of the drop.
FoundUrls urlsOfInput(const UrlInput& input, const DroppedFiles& files);

}  // namespace dwso

#endif  // DWSO_SESSION_URL_SOURCE_H_
