#ifndef DWSO_MODEL_HEADER_RULES_H_
#define DWSO_MODEL_HEADER_RULES_H_

#include <string_view>

// Which headers can be sent, and which of their values are not shown.

namespace dwso {

// A token of RFC 9110.
bool isHeaderName(std::string_view name);
// A line feed in a value would add a header or end the request. Bytes above 127 are sent as they are.
bool isHeaderValue(std::string_view value);

// Whether the value of this header can be a credential. Compared without ASCII case.
bool isSensitiveHeader(std::string_view name);
// What may be shown of the value of this header: `<redacted>` for a sensitive one.
std::string_view shownHeaderValue(std::string_view name, std::string_view value);

}  // namespace dwso

#endif  // DWSO_MODEL_HEADER_RULES_H_
