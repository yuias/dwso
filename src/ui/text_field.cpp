#include "ui/text_field.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "base/utf.h"

namespace dwso {
namespace {

constexpr float kSidePadding = 6;
constexpr float kCaretWidth = 1;
constexpr size_t kMaxUndoStates = 100;

// Makes the text well-formed and removes control characters, which includes line breaks.
std::string sanitize(std::string_view text) {
    std::string result = toUtf8(toUtf16(text));
    std::erase_if(result, [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return byte < 0x20 || byte == 0x7F;
    });
    return result;
}

// Characters with the Unicode property White_Space. All of them are one UTF-16 unit.
bool isWhiteSpace(char16_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

bool isAsciiPunctuation(char16_t c) {
    return (c >= u'!' && c <= u'/') || (c >= u':' && c <= u'@') || (c >= u'[' && c <= u'`') || (c >= u'{' && c <= u'~');
}

}  // namespace

TextField::TextField(FieldHost& host) : host_(host), blink_start_(host.now()) {}

void TextField::setText(std::string_view text) {
    std::string clean = sanitize(text);
    if (clean == text_) return;
    text_ = std::move(clean);
    layout_.reset();
    drag_ = Drag::None;
    step_ = Step::None;
    undo_.clear();
    redo_.clear();
    select(anchor_, caret_);
}

void TextField::setPlaceholder(std::string_view text) {
    placeholder_ = sanitize(text);
    host_.requestRedraw();
}

void TextField::setEnabled(bool enabled) {
    if (enabled == enabled_) return;
    enabled_ = enabled;
    drag_ = Drag::None;
    step_ = Step::None;
    host_.requestRedraw();
}

void TextField::setBounds(const Rect& bounds) {
    // A window may set the bounds while it draws, so an unchanged value must not request another redraw.
    if (bounds == bounds_) return;
    bounds_ = bounds;
    revealCaret();
}

void TextField::select(size_t anchor, size_t caret) {
    step_ = Step::None;
    anchor_ = snap(anchor);
    caret_ = snap(caret);
    revealCaret();
}

bool TextField::keyDown(const KeyEvent& event) {
    if (!enabled_) return false;
    // Ctrl with Alt is AltGr, which types characters.
    const bool command = event.ctrl && !event.alt;
    const size_t begin = std::min(anchor_, caret_);
    const size_t end = std::max(anchor_, caret_);

    switch (event.key) {
        case Key::Left:
        case Key::Right: {
            const bool forward = event.key == Key::Right;
            size_t target = 0;
            if (command) {
                target = wordTarget(forward);
            } else if (!event.shift && begin != end) {
                target = forward ? end : begin;
            } else {
                target = adjacentBoundary(forward);
            }
            select(event.shift ? anchor_ : target, target);
            return true;
        }
        case Key::Home:
        case Key::End: {
            const size_t target = event.key == Key::Home ? 0 : text_.size();
            select(event.shift ? anchor_ : target, target);
            return true;
        }
        case Key::Backspace:
        case Key::Delete: {
            const bool forward = event.key == Key::Delete;
            size_t from = begin;
            size_t to = end;
            if (from == to) {
                const size_t other = command ? wordTarget(forward) : adjacentBoundary(forward);
                from = std::min(caret_, other);
                to = std::max(caret_, other);
            }
            replace(from, to, {}, !forward && !command ? Step::Backspace : Step::None);
            return true;
        }
        case Key::A:
            if (!command) return false;
            select(0, text_.size());
            return true;
        case Key::C:
        case Key::X: {
            if (!command) return false;
            step_ = Step::None;
            if (begin == end) return true;
            const bool written = host_.writeClipboard(std::string_view(text_).substr(begin, end - begin));
            // Deleting what did not reach the clipboard would lose it.
            if (written && event.key == Key::X) replace(begin, end, {}, Step::None);
            return true;
        }
        case Key::V: {
            if (!command) return false;
            step_ = Step::None;
            const std::optional<std::string> clipboard = host_.readClipboard();
            if (!clipboard) return true;
            const std::string clean = sanitize(*clipboard);
            if (!clean.empty()) replace(begin, end, clean, Step::None);
            return true;
        }
        case Key::Z:
            if (!command) return false;
            restore(undo_, redo_);
            return true;
        case Key::Y:
            if (!command) return false;
            restore(redo_, undo_);
            return true;
        case Key::Other: break;
    }
    // Keys that are not handled leave the undo step open: a typed letter arrives as a key first.
    return false;
}

void TextField::insertText(std::string_view text) {
    if (!enabled_) return;
    const std::string clean = sanitize(text);
    // Keys such as Backspace and Ctrl+A also arrive as control characters, which must not touch the selection.
    if (clean.empty()) return;
    replace(std::min(anchor_, caret_), std::max(anchor_, caret_), clean, Step::Typing);
}

void TextField::pointerDown(const PointerEvent& event) {
    if (!enabled_) return;
    const TextHit hit = hitTest(event.position);
    if (event.click_count >= 3) {
        drag_ = Drag::None;
        select(0, text_.size());
    } else if (event.click_count == 2) {
        drag_ = Drag::Word;
        drag_word_ = segmentAt(hit.grapheme);
        select(drag_word_.begin, drag_word_.end);
    } else {
        drag_ = Drag::Character;
        select(event.shift ? anchor_ : hit.caret, hit.caret);
    }
}

void TextField::pointerMove(const PointerEvent& event) {
    if (drag_ == Drag::None) return;
    const TextHit hit = hitTest(event.position);
    if (drag_ == Drag::Character) {
        select(anchor_, hit.caret);
        return;
    }
    const Segment segment = segmentAt(hit.grapheme);
    if (segment.begin < drag_word_.begin) {
        select(drag_word_.end, segment.begin);
    } else {
        select(drag_word_.begin, std::max(segment.end, drag_word_.end));
    }
}

void TextField::setHovered(bool hovered) {
    if (hovered == hovered_) return;
    hovered_ = hovered;
    host_.requestRedraw();
}

void TextField::setFocused(bool focused) {
    if (focused == focused_) return;
    focused_ = focused;
    drag_ = Drag::None;
    step_ = Step::None;
    blink_start_ = host_.now();
    host_.requestRedraw();
}

Rect TextField::caretRect() const {
    const TextLayout& shaped = layout();
    return Rect{.x = bounds_.x + kSidePadding - scroll_ + shaped.caretX(caret_),
                .y = bounds_.y + (bounds_.height - shaped.height()) / 2,
                .width = kCaretWidth,
                .height = shaped.height()};
}

std::optional<std::chrono::milliseconds> TextField::untilBlink() const {
    if (!focused_ || !enabled_) return std::nullopt;
    const std::optional<std::chrono::milliseconds> interval = host_.caretBlinkInterval();
    if (!interval || interval->count() <= 0) return std::nullopt;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(host_.now() - blink_start_);
    return *interval - elapsed % *interval;
}

const TextLayout& TextField::layout() const {
    if (!layout_) layout_ = host_.textSystem().createLayout(text_, TextStyle{});
    return *layout_;
}

size_t TextField::snap(size_t offset) const {
    const std::span<const size_t> boundaries = layout().boundaries();
    const auto it = std::ranges::lower_bound(boundaries, offset);
    return it == boundaries.end() ? text_.size() : *it;
}

size_t TextField::adjacentBoundary(bool forward) const {
    const std::span<const size_t> boundaries = layout().boundaries();
    if (forward) {
        const auto it = std::ranges::upper_bound(boundaries, caret_);
        return it == boundaries.end() ? text_.size() : *it;
    }
    const auto it = std::ranges::lower_bound(boundaries, caret_);
    return it == boundaries.begin() ? 0 : *std::prev(it);
}

size_t TextField::wordTarget(bool forward) const {
    const std::span<const size_t> breaks = layout().wordBreaks();
    const auto starts_word = [this](size_t offset) {
        if (offset >= text_.size()) return false;
        // Four bytes hold any first character.
        const char16_t first = toUtf16(std::string_view(text_).substr(offset, 4)).front();
        return !isWhiteSpace(first) && !isAsciiPunctuation(first);
    };
    if (forward) {
        const auto it = std::find_if(std::ranges::upper_bound(breaks, caret_), breaks.end(), starts_word);
        return it == breaks.end() ? text_.size() : *it;
    }
    const auto before = std::make_reverse_iterator(std::ranges::lower_bound(breaks, caret_));
    const auto it = std::find_if(before, breaks.rend(), starts_word);
    return it == breaks.rend() ? 0 : *it;
}

TextField::Segment TextField::segmentAt(size_t offset) const {
    const std::span<const size_t> breaks = layout().wordBreaks();
    if (text_.empty()) return {.begin = 0, .end = 0};
    // An offset at the end of the text belongs to the last segment.
    const auto it = std::ranges::upper_bound(breaks, std::min(offset, text_.size() - 1));
    return {.begin = *std::prev(it), .end = *it};
}

TextHit TextField::hitTest(Point position) const {
    return layout().hitTest(position.x - bounds_.x - kSidePadding + scroll_);
}

void TextField::replace(size_t begin, size_t end, std::string_view inserted, Step step) {
    if (begin == end && inserted.empty()) {
        step_ = Step::None;
        return;
    }
    if (step == Step::None || step != step_) {
        undo_.push_back({.text = text_, .anchor = anchor_, .caret = caret_});
        if (undo_.size() > kMaxUndoStates) undo_.erase(undo_.begin());
    }
    redo_.clear();
    step_ = step;

    text_.replace(begin, end - begin, inserted);
    layout_.reset();
    drag_ = Drag::None;
    // The inserted text can join the characters around it into one.
    anchor_ = caret_ = snap(begin + inserted.size());
    revealCaret();
    if (on_change_) on_change_();
}

void TextField::restore(std::vector<State>& from, std::vector<State>& to) {
    step_ = Step::None;
    if (from.empty()) return;
    to.push_back({.text = std::move(text_), .anchor = anchor_, .caret = caret_});
    State state = std::move(from.back());
    from.pop_back();
    text_ = std::move(state.text);
    anchor_ = state.anchor;
    caret_ = state.caret;
    layout_.reset();
    drag_ = Drag::None;
    revealCaret();
    if (on_change_) on_change_();
}

void TextField::revealCaret() {
    const TextLayout& shaped = layout();
    const float view = std::max(0.0F, bounds_.width - 2 * kSidePadding);
    const float x = shaped.caretX(caret_);
    if (x < scroll_) {
        scroll_ = x;
    } else if (x + kCaretWidth > scroll_ + view) {
        scroll_ = x + kCaretWidth - view;
    }
    // A shorter text or a wider field must not leave empty room at the right.
    scroll_ = std::clamp(scroll_, 0.0F, std::max(0.0F, shaped.width() + kCaretWidth - view));
    blink_start_ = host_.now();
    host_.requestRedraw();
}

}  // namespace dwso
