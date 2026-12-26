#include "base/lowercase.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>

#include "base/utf.h"

namespace dwso {
namespace {

// Characters `first`, `first + step`, up to `last`, which all map by the same offset.
struct CaseRange {
    uint32_t first;
    uint32_t last;
    uint32_t step;
    int32_t offset;
};

struct CodeRange {
    uint32_t first;
    uint32_t last;
};

#include "base/lowercase.inc"

constexpr char32_t kCapitalIWithDot = 0x130;
constexpr char32_t kCapitalSigma = 0x3A3;
constexpr char32_t kFinalSigma = 0x3C2;
constexpr char32_t kSmallSigma = 0x3C3;

// The range that `code` lies in, or nullptr. The ranges are sorted.
template <typename Range, size_t N>
const Range* findRange(const Range (&ranges)[N], char32_t code) {
    const Range* found = std::ranges::lower_bound(ranges, code, {}, &Range::last);
    return found != std::end(ranges) && found->first <= code ? found : nullptr;
}

bool isCaseIgnorable(char32_t code) { return findRange(kCaseIgnorable, code) != nullptr; }
bool isCased(char32_t code) { return findRange(kCased, code) != nullptr; }

// Whether the first character from `pos` on that is not case-ignorable is cased.
bool casedFollows(std::string_view text, size_t pos) {
    while (pos < text.size()) {
        const char32_t code = decodeUtf8(text, pos);
        if (!isCaseIgnorable(code)) return isCased(code);
    }
    return false;
}

// For a character outside ASCII other than the two that depend on more than the table.
char32_t mapped(char32_t code) {
    const CaseRange* range = findRange(kToLowercase, code);
    if (range == nullptr || (code - range->first) % range->step != 0) return code;
    return static_cast<char32_t>(static_cast<int32_t>(code) + range->offset);
}

}  // namespace

std::string toLowercase(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    // Whether the last character so far that is not case-ignorable is cased.
    bool after_cased = false;
    for (size_t pos = 0; pos < text.size();) {
        const char32_t code = decodeUtf8(text, pos);
        if (code < 0x80) {
            result.push_back(static_cast<char>(code >= 'A' && code <= 'Z' ? code - 'A' + 'a' : code));
        } else if (code == kCapitalSigma) {
            appendUtf8(result, after_cased && !casedFollows(text, pos) ? kFinalSigma : kSmallSigma);
        } else if (code == kCapitalIWithDot) {
            result += "i\u0307";
        } else {
            appendUtf8(result, mapped(code));
        }
        if (!isCaseIgnorable(code)) after_cased = isCased(code);
    }
    return result;
}

}  // namespace dwso
