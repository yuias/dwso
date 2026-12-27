#include "tui/line_edit.h"

#include <algorithm>
#include <cstddef>
#include <ftxui/screen/string.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/graphemes.h"
#include "base/utf.h"
#include "tui/fit.h"

namespace dwso {
namespace {

size_t codePoints(std::string_view text) {
    // Every code point has one byte that is no continuation byte.
    return static_cast<size_t>(std::ranges::count_if(text, [](char byte) { return (byte & 0xC0) != 0x80; }));
}

// The first boundary at or behind the offset. An insert or a removal can join what were two characters.
size_t boundaryFrom(std::string_view text, size_t offset) {
    const std::vector<size_t> boundaries = graphemeBoundaries(text);
    return *std::ranges::lower_bound(boundaries, offset);
}

size_t before(std::string_view text, size_t offset) {
    const std::vector<size_t> boundaries = graphemeBoundaries(text);
    const auto at = std::ranges::lower_bound(boundaries, offset);
    return at == boundaries.begin() ? 0 : *(at - 1);
}

size_t after(std::string_view text, size_t offset) {
    const std::vector<size_t> boundaries = graphemeBoundaries(text);
    const auto at = std::ranges::upper_bound(boundaries, offset);
    return at == boundaries.end() ? text.size() : *at;
}

}  // namespace

LineEdit::LineEdit(std::string text) : text_(std::move(text)), caret_(text_.size()) {}

bool LineEdit::onKey(const KeyPress& key) {
    if (key.ctrl || key.alt) {
        if (key.alt || key.code != KeyCode::Character || key.character != U'u') return false;
        text_.clear();
        caret_ = 0;
        return true;
    }
    switch (key.code) {
        case KeyCode::Character: {
            std::string typed;
            appendUtf8(typed, key.character);
            insert(typed);
            return true;
        }
        case KeyCode::Backspace: {
            const size_t from = before(text_, caret_);
            text_.erase(from, caret_ - from);
            caret_ = boundaryFrom(text_, from);
            return true;
        }
        case KeyCode::Delete:
            text_.erase(caret_, after(text_, caret_) - caret_);
            caret_ = boundaryFrom(text_, caret_);
            return true;
        case KeyCode::Left: caret_ = before(text_, caret_); return true;
        case KeyCode::Right: caret_ = after(text_, caret_); return true;
        case KeyCode::Home: caret_ = 0; return true;
        case KeyCode::End: caret_ = text_.size(); return true;
        default: return false;
    }
}

void LineEdit::insert(std::string_view text) {
    const std::string added = drawable(text);
    const size_t length = codePoints(text_);
    size_t room = length < kMaxCharacters ? kMaxCharacters - length : 0;
    size_t end = 0;
    for (const size_t next : graphemeBoundaries(added)) {
        const size_t count = codePoints(std::string_view(added).substr(end, next - end));
        if (count > room) break;
        room -= count;
        end = next;
    }
    if (end == 0) return;
    text_.insert(caret_, added, 0, end);
    caret_ = boundaryFrom(text_, caret_ + end);
}

LineEdit::View LineEdit::view(int columns) {
    if (columns <= 0) return {};
    const std::vector<size_t> boundaries = graphemeBoundaries(text_);
    std::vector<int> column{0};  // of each boundary
    for (size_t i = 1; i < boundaries.size(); ++i) {
        const std::string_view character =
                std::string_view(text_).substr(boundaries[i - 1], boundaries[i] - boundaries[i - 1]);
        column.push_back(column.back() + ftxui::string_width(drawable(character)));
    }
    const auto indexFrom = [&boundaries](size_t offset) {
        return static_cast<size_t>(std::ranges::lower_bound(boundaries, offset) - boundaries.begin());
    };

    const size_t caret = indexFrom(caret_);
    size_t first = indexFrom(std::min(first_, caret_));
    // The caret needs a column of its own behind the text before it.
    while (column[caret] - column[first] > columns - 1) ++first;
    // Nothing stays scrolled out on the left while there is room for it.
    while (first > 0 && column.back() - column[first - 1] <= columns - 1) --first;
    first_ = boundaries[first];

    size_t end = first;
    while (end + 1 < boundaries.size() && column[end + 1] - column[first] <= columns) ++end;
    return {.text = drawable(std::string_view(text_).substr(first_, boundaries[end] - first_)),
            .caret = column[caret] - column[first]};
}

}  // namespace dwso
