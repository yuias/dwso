#ifndef DWSO_UI_TEXT_LAYOUT_H_
#define DWSO_UI_TEXT_LAYOUT_H_

#include <cstddef>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace dwso {

// Offsets are UTF-8 byte offsets.
struct TextStyle {
    bool monospace = false;
    float size = 12;
};

struct TextHit {
    size_t caret;     // nearest boundary
    size_t grapheme;  // start of the character under x
};

struct TextSpan {
    float left;
    float right;
};

// One shaped line of text.
class TextLayout {
public:
    virtual ~TextLayout() = default;
    virtual float width() const = 0;
    virtual float height() const = 0;
    virtual float caretX(size_t offset) const = 0;
    virtual TextHit hitTest(float x) const = 0;
    // Several spans when the range mixes text directions.
    virtual std::vector<TextSpan> spans(size_t begin, size_t end) const = 0;
    // Grapheme boundaries, ascending, with 0 and the size of the text.
    virtual std::span<const size_t> boundaries() const = 0;
    // The same for the boundaries of words, spaces and punctuation.
    virtual std::span<const size_t> wordBreaks() const = 0;
};

class TextSystem {
public:
    virtual ~TextSystem() = default;
    virtual std::unique_ptr<TextLayout> createLayout(std::string_view text, const TextStyle& style) = 0;
};

}  // namespace dwso

#endif  // DWSO_UI_TEXT_LAYOUT_H_
