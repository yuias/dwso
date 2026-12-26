#ifndef DWSO_BASE_UTF16_OFFSETS_H_
#define DWSO_BASE_UTF16_OFFSETS_H_

#include <cstddef>
#include <string_view>
#include <vector>

namespace dwso {

// Maps offsets between a UTF-8 text and the UTF-16 text that toUtf16 makes of it. An offset inside a character gives
// the start of the character, and an offset past the end gives the end.
class Utf16Offsets {
public:
    explicit Utf16Offsets(std::string_view text);

    size_t utf16Offset(size_t utf8_offset) const;
    size_t utf8Offset(size_t utf16_offset) const;

private:
    std::vector<size_t> utf16_;  // for each byte, and for the end
    std::vector<size_t> utf8_;   // for each UTF-16 unit, and for the end
};

}  // namespace dwso

#endif  // DWSO_BASE_UTF16_OFFSETS_H_
