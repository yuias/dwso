#ifndef DWSO_UI_TEXT_FIELD_H_
#define DWSO_UI_TEXT_FIELD_H_

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/event.h"
#include "ui/field_host.h"
#include "ui/geometry.h"
#include "ui/text_layout.h"

namespace dwso {

// A single-line text field. Offsets are UTF-8 byte offsets.
class TextField {
public:
    explicit TextField(FieldHost& host);

    const std::string& text() const { return text_; }  // committed text only
    // Forgets the undo history and does not call the change callback.
    void setText(std::string_view text);
    void setPlaceholder(std::string_view text);
    void setEnabled(bool enabled);
    void setBounds(const Rect& bounds);
    void setOnChange(std::function<void()> on_change) { on_change_ = std::move(on_change); }

    size_t anchor() const { return anchor_; }
    size_t caret() const { return caret_; }
    // Offsets inside a character move to its end.
    void select(size_t anchor, size_t caret);

    bool keyDown(const KeyEvent& event);  // true when handled
    // Text typed by the user. Consecutive calls are one undo step.
    void insertText(std::string_view text);
    void pointerDown(const PointerEvent& event);
    void pointerMove(const PointerEvent& event);
    void pointerUp() { drag_ = Drag::None; }
    void setHovered(bool hovered);
    void setFocused(bool focused);
    CursorKind cursor() const { return enabled_ ? CursorKind::IBeam : CursorKind::Arrow; }

    Rect caretRect() const;  // window coordinates, after scrolling
    std::optional<std::chrono::milliseconds> untilBlink() const;

private:
    // Only consecutive edits of the same kind share an undo step. None is a step of its own.
    enum class Step { None, Typing, Backspace };
    enum class Drag { None, Character, Word };

    struct State {
        std::string text;
        size_t anchor;
        size_t caret;
    };

    struct Segment {
        size_t begin;
        size_t end;
    };

    const TextLayout& layout() const;
    // The first grapheme boundary at or after the offset.
    size_t snap(size_t offset) const;
    size_t adjacentBoundary(bool forward) const;
    size_t wordTarget(bool forward) const;
    Segment segmentAt(size_t offset) const;
    TextHit hitTest(Point position) const;
    void replace(size_t begin, size_t end, std::string_view inserted, Step step);
    // Undo and redo are the same move between the two histories.
    void restore(std::vector<State>& from, std::vector<State>& to);
    void revealCaret();

    FieldHost& host_;
    std::string text_;
    std::string placeholder_;
    size_t anchor_ = 0;
    size_t caret_ = 0;
    bool enabled_ = true;
    bool focused_ = false;
    bool hovered_ = false;
    Rect bounds_;
    float scroll_ = 0;
    std::chrono::steady_clock::time_point blink_start_;
    std::function<void()> on_change_;

    Drag drag_ = Drag::None;
    Segment drag_word_{};  // the segment that was double clicked

    std::vector<State> undo_;
    std::vector<State> redo_;
    Step step_ = Step::None;

    // Created on first use and dropped whenever the text changes.
    mutable std::unique_ptr<TextLayout> layout_;
};

}  // namespace dwso

#endif  // DWSO_UI_TEXT_FIELD_H_
