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

#include "ui/canvas.h"
#include "ui/event.h"
#include "ui/field_host.h"
#include "ui/geometry.h"
#include "ui/look.h"
#include "ui/text_layout.h"

namespace dwso {

// A single-line text field. Offsets are UTF-8 byte offsets.
class TextField {
public:
    explicit TextField(FieldHost& host);

    const std::string& text() const { return text_; }  // committed text only
    // Cancels a composition, also when the text does not change.
    // Forgets the undo history and does not call the change callback.
    void setText(std::string_view text);
    void setPlaceholder(std::string_view text);
    // Of the text and the placeholder. Also after a change of the fonts.
    void setStyle(const TextStyle& style);
    // The text ends at the right edge, as a number does.
    void setAlignRight(bool right);
    // A press or Tab that brings the focus to such a field selects all of its text, so that what is typed replaces it.
    void setSelectsOnEntry(bool selects) { selects_on_entry_ = selects; }
    bool selectsOnEntry() const { return selects_on_entry_; }
    // The text is not one of this field, such as a value that is taken from elsewhere.
    void setMuted(bool muted) { muted_ = muted; }
    // The border says that the text cannot be taken.
    void setInvalid(bool invalid);
    // Room at the left, for an icon that the caller draws.
    void setInset(float inset);
    void setEnabled(bool enabled);
    bool enabled() const { return enabled_; }
    void setBounds(const Rect& bounds);
    const Rect& bounds() const { return bounds_; }
    void setOnChange(std::function<void()> on_change) { on_change_ = std::move(on_change); }

    size_t anchor() const { return anchor_; }
    size_t caret() const { return caret_; }
    // Completes a composition first. Offsets inside a character move to its end.
    void select(size_t anchor, size_t caret);

    bool keyDown(const KeyEvent& event);  // true when handled
    // Text typed by the user. Consecutive calls are one undo step.
    void insertText(std::string_view text);
    void pointerDown(const PointerEvent& event);
    void pointerMove(const PointerEvent& event);
    void pointerUp() { drag_ = Drag::None; }
    void setHovered(bool hovered);
    void setFocused(bool focused);
    bool focused() const { return focused_; }
    CursorKind cursor() const { return enabled_ ? CursorKind::IBeam : CursorKind::Arrow; }

    // The input method's composition. It is shown in place of the selection and is not part of text().
    void startComposition();
    void updateComposition(Composition composition);
    void commitComposition(std::string_view text);
    void endComposition();
    bool composing() const { return composition_.has_value(); }

    Rect caretRect() const;  // window coordinates, after scrolling
    // Where the candidate window belongs: the target clause, else the whole composition, else the caret. In window
    // coordinates, after scrolling, and kept inside the area of the text.
    Rect compositionRect() const;
    std::optional<std::chrono::milliseconds> untilBlink() const;
    void draw(Canvas& canvas, const Look& look) const;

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

    // While this is true, the displayed text differs from text_. The functions that work with offsets in text_
    // (snap, adjacentBoundary, wordTarget, segmentAt, hitTest) must not run then.
    bool showsComposition() const { return composition_ && !composition_->text.empty(); }
    size_t displayedCaret() const;
    // Asks the host to end the composition before a call that would move it, and drops what is left.
    void finishComposing(CompositionEnd how);
    std::optional<std::chrono::milliseconds> blinkInterval() const;
    float viewWidth() const;
    // Where the area of the text begins, and where the text itself does.
    float viewLeft() const;
    float textLeft() const;
    // Of the displayed text.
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
    TextStyle style_{};
    bool align_right_ = false;
    bool selects_on_entry_ = false;
    bool invalid_ = false;
    bool muted_ = false;
    float inset_ = 0;
    std::optional<Composition> composition_;  // has a value while composing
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

    // Created on first use and dropped whenever the displayed text changes.
    mutable std::unique_ptr<TextLayout> layout_;
    mutable std::unique_ptr<TextLayout> placeholder_layout_;
};

}  // namespace dwso

#endif  // DWSO_UI_TEXT_FIELD_H_
