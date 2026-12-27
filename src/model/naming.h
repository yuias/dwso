#ifndef DWSO_MODEL_NAMING_H_
#define DWSO_MODEL_NAMING_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// The names of downloaded files. Their length is counted in UTF-16 units, as Windows counts it.

namespace dwso {

// A name that stays in the directory it is joined to: separators, `:` and the other characters that Windows refuses
// become `_`, trailing spaces and dots go, the name of a device gets `_` in front, and the result has at most 255
// UTF-16 units. A name that this function returned is returned unchanged by it.
std::string sanitizeFilename(std::string_view name);

// The last segment of the URL up to `?`, or `download`. The text is taken as it is written, so it is not yet a safe
// name.
std::string filenameFromUrl(std::string_view url);

// The names to try for a file of which the name is taken: 0 gives `name`, 1 `name[unix_ms].ext`, and from 2 on
// `name[unix_ms](1).ext` up to (10000). Nothing after that. `name` has come through sanitizeFilename; the result has
// at most 255 UTF-16 units too.
std::optional<std::string> candidateName(std::string_view name, int64_t unix_ms, uint32_t number);

}  // namespace dwso

#endif  // DWSO_MODEL_NAMING_H_
