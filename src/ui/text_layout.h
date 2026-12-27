#ifndef DWSO_UI_TEXT_LAYOUT_H_
#define DWSO_UI_TEXT_LAYOUT_H_

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dwso {

// Offsets are UTF-8 byte offsets.
enum class FontRole { Interface, Log };

struct TextStyle {
    FontRole font = FontRole::Interface;
    float size = 12;
    bool strong = false;       // weight 600
    size_t strong_prefix = 0;  // the first bytes of the text in weight 600

    bool operator==(const TextStyle&) const = default;
};

// What a text that is too wide does. Without a limit it is one line, however wide.
struct TextLimit {
    enum class Kind { None, Ellipsis, Wrap } kind = Kind::None;
    float width = 0;

    bool operator==(const TextLimit&) const = default;
};

// Family names as the fonts themselves give them. Empty: the interface font of Windows, and Consolas for the log.
struct FontChoice {
    std::string interface_family{};
    std::string log_family{};

    bool operator==(const FontChoice&) const = default;
};

struct TextHit {
    size_t caret;     // nearest boundary
    size_t grapheme;  // start of the character under x
};

struct TextSpan {
    float left;
    float right;
};

// A shaped text. It has one line unless it was wrapped.
class TextLayout {
public:
    virtual ~TextLayout() = default;
    virtual float width() const = 0;
    virtual float height() const = 0;
    // The end was replaced by an ellipsis.
    virtual bool elided() const = 0;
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
    virtual std::unique_ptr<TextLayout> createLayout(std::string_view text, const TextStyle& style,
                                                     const TextLimit& limit = {}) = 0;
    // For the layouts made from now on; until the first call, they are in Segoe UI and Consolas. A family that is not
    // installed is replaced by the default, and its name is returned.
    virtual std::vector<std::string> setFonts(const FontChoice& fonts) = 0;
    // The installed families, named in the language of the user and sorted without regard to case.
    virtual std::vector<std::string> families() = 0;
};

}  // namespace dwso

#endif  // DWSO_UI_TEXT_LAYOUT_H_
