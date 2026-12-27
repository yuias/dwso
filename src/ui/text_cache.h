#ifndef DWSO_UI_TEXT_CACHE_H_
#define DWSO_UI_TEXT_CACHE_H_

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>

#include "ui/text_layout.h"

namespace dwso {

// The layouts of the last frame, so that a text that stays is shaped once.
class TextCache {
public:
    explicit TextCache(TextSystem& text) : text_(text) {}

    // Valid until the first endFrame of a frame that did not ask for it, or clear().
    const TextLayout& get(std::string_view text, const TextStyle& style, const TextLimit& limit = {});
    // Drops what was not asked for since the last call.
    void endFrame();
    // For a change of the fonts.
    void clear() { entries_.clear(); }

private:
    using Key = std::tuple<std::string, FontRole, float, bool, size_t, TextLimit::Kind, float>;

    struct Entry {
        std::unique_ptr<TextLayout> layout;
        bool used = false;
    };

    TextSystem& text_;
    std::map<Key, Entry> entries_;
};

}  // namespace dwso

#endif  // DWSO_UI_TEXT_CACHE_H_
