#ifndef DWSO_BASE_UTF_H_
#define DWSO_BASE_UTF_H_

#include <string>
#include <string_view>

namespace dwso {

// Ill-formed input becomes U+FFFD, one for each maximal ill-formed part, as the Unicode standard recommends.
std::u16string toUtf16(std::string_view text);
std::string toUtf8(std::u16string_view text);

}  // namespace dwso

#endif  // DWSO_BASE_UTF_H_
