#ifndef DWSO_BASE_LOWERCASE_H_
#define DWSO_BASE_LOWERCASE_H_

#include <string>
#include <string_view>

namespace dwso {

// The full mappings of Unicode without a locale, with the final form of the Greek capital sigma at the end of a word.
// The version of Unicode is named in lowercase.inc. Ill-formed UTF-8 becomes U+FFFD.
std::string toLowercase(std::string_view text);

}  // namespace dwso

#endif  // DWSO_BASE_LOWERCASE_H_
