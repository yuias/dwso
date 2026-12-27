#include "base/graphemes.h"

#include <icu.h>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

namespace dwso {

// With the ICU of Windows, which the window also takes its boundaries from.
std::vector<size_t> graphemeBoundaries(std::string_view text) {
    std::vector<size_t> result{0};
    if (text.empty()) return result;

    UErrorCode status = U_ZERO_ERROR;
    // Over UTF-8, ICU reports byte offsets.
    const std::unique_ptr<UText, decltype(&::utext_close)> bytes(
            ::utext_openUTF8(nullptr, text.data(), static_cast<int64_t>(text.size()), &status), &::utext_close);
    const std::unique_ptr<UBreakIterator, decltype(&::ubrk_close)> breaks(
            ::ubrk_open(UBRK_CHARACTER, "", nullptr, 0, &status), &::ubrk_close);
    ::ubrk_setUText(breaks.get(), bytes.get(), &status);
    if (U_FAILURE(status)) throw std::runtime_error(std::string("ICU: ") + ::u_errorName(status));

    ::ubrk_first(breaks.get());
    for (int32_t pos = ::ubrk_next(breaks.get()); pos != UBRK_DONE; pos = ::ubrk_next(breaks.get())) {
        result.push_back(static_cast<size_t>(pos));
    }
    return result;
}

}  // namespace dwso
