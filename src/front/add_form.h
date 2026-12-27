#ifndef DWSO_FRONT_ADD_FORM_H_
#define DWSO_FRONT_ADD_FORM_H_

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "contract/event.h"
#include "contract/translator.h"

// The rules of the dialog that adds one URL, or what a range in it writes out.

namespace dwso {

// What a range such as `[1-10]` in a URL writes out.
struct RangeFacts {
    size_t count = 0;     // 0: it cannot be expanded
    std::string first{};  // the names of the first and the last download
    std::string last{};
};
// Of the text of the URL field; nothing without a range.
std::optional<RangeFacts> rangeOf(std::string_view typed);

enum class AddProblem { Url, Range };
// Why a URL, without the white space around it, is not added. With `expand` the range in it is taken.
std::optional<AddProblem> addProblem(std::string_view url, bool expand);

// Whether Add asks the server about the URL before it adds. A range is not previewed URL by URL.
bool asksPreview(bool expand, bool skip_preview);

// The name that a preview shows: that of the server as the download would take it, else that of the URL.
std::string previewName(const PreviewInfo& info, const std::string& url);

// What a preview shows below the URL: that the answer is awaited, why there is none to show, or what the server said.
struct PreviewText {
    struct Fact {
        std::string key{};  // tells it from the others
        std::string name{};
        std::string value{};
    };
    std::string waiting{};  // empty once there is an answer
    std::string note{};     // of a request that failed or that the server refused
    std::vector<Fact> facts{};
};
PreviewText previewText(const Translator& translator, const std::string& url,
                        const std::optional<std::expected<PreviewInfo, std::string>>& answer);

}  // namespace dwso

#endif  // DWSO_FRONT_ADD_FORM_H_
