#ifndef DWSO_TUI_LINE_EDIT_H_
#define DWSO_TUI_LINE_EDIT_H_

#include <cstddef>
#include <string>
#include <string_view>

#include "tui/keys.h"

namespace dwso {

// One line of text with a caret. The caret stands between two characters as a reader sees them, so that a character of
// several code points is moved over and removed as a whole.
class LineEdit {
public:
    // In code points.
    static constexpr size_t kMaxCharacters = 2048;

    struct View {
        std::string text{};
        int caret = 0;  // its column in the text
    };

    LineEdit() = default;
    // With the caret behind the text.
    explicit LineEdit(std::string text);

    const std::string& text() const { return text_; }
    size_t caret() const { return caret_; }  // a byte offset in text()

    // Characters, Backspace, Delete, Left, Right, Home, End and Ctrl+u. False for every other key, which changes
    // nothing and is for the owner of the line.
    bool onKey(const KeyPress& key);
    // At the caret, without line breaks and control characters. What would make the line longer than kMaxCharacters is
    // left out, from the first character that does not fit as a whole.
    void insert(std::string_view text);
    // What is seen of the line in `columns` columns, scrolled so that the caret is in them.
    View view(int columns);

private:
    std::string text_;
    size_t caret_ = 0;
    size_t first_ = 0;  // the byte offset of the first character that was seen
};

// Ctrl+v, which the owner of a line answers with the text of the clipboard.
constexpr bool isPasteKey(const KeyPress& key) {
    return key.code == KeyCode::Character && key.character == U'v' && key.ctrl && !key.alt;
}

}  // namespace dwso

#endif  // DWSO_TUI_LINE_EDIT_H_
