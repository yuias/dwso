#ifndef DWSO_BASE_UTF_H_
#define DWSO_BASE_UTF_H_

#include <cstddef>
#include <string>
#include <string_view>

namespace dwso {

// Ill-formed input becomes U+FFFD, one for each maximal ill-formed part, as the Unicode standard recommends.
std::u16string toUtf16(std::string_view text);
std::string toUtf8(std::u16string_view text);

// The characters with the Unicode property White_Space.
bool isWhiteSpace(char32_t c);

// The text without the white space at its ends: the characters with the Unicode property White_Space.
std::string_view trimWhiteSpace(std::string_view text);

// Whether the whole text is well formed.
bool isUtf8(std::string_view text);

// The character at `pos`, which is below the size of the text. Moves `pos` past it.
char32_t decodeUtf8(std::string_view text, size_t& pos);

// Appends the UTF-8 form of `code`, which is a scalar value.
void appendUtf8(std::string& text, char32_t code);

}  // namespace dwso

#endif  // DWSO_BASE_UTF_H_
