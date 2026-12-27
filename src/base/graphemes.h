#ifndef DWSO_BASE_GRAPHEMES_H_
#define DWSO_BASE_GRAPHEMES_H_

#include <cstddef>
#include <string_view>
#include <vector>

namespace dwso {

// The byte offsets between the characters of a UTF-8 text as a reader sees them, each of which can be made of several
// code points: ascending, with 0 and the size of the text.
std::vector<size_t> graphemeBoundaries(std::string_view text);

}  // namespace dwso

#endif  // DWSO_BASE_GRAPHEMES_H_
