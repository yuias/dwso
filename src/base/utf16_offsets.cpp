#include "base/utf16_offsets.h"

#include <algorithm>

#include "base/utf.h"

namespace dwso {

Utf16Offsets::Utf16Offsets(std::string_view text) {
    utf16_.reserve(text.size() + 1);
    utf8_.reserve(text.size() + 1);
    for (size_t pos = 0; pos < text.size();) {
        const size_t start = pos;
        const char32_t code = decodeUtf8(text, pos);
        utf16_.insert(utf16_.end(), pos - start, utf8_.size());
        utf8_.insert(utf8_.end(), code < 0x10000 ? 1U : 2U, start);
    }
    utf16_.push_back(utf8_.size());
    utf8_.push_back(text.size());
}

size_t Utf16Offsets::utf16Offset(size_t utf8_offset) const { return utf16_[std::min(utf8_offset, utf16_.size() - 1)]; }

size_t Utf16Offsets::utf8Offset(size_t utf16_offset) const { return utf8_[std::min(utf16_offset, utf8_.size() - 1)]; }

}  // namespace dwso
