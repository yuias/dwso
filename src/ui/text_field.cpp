#include "ui/text_field.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <utility>

#include "base/utf.h"

namespace dwso {
namespace {

constexpr float kSidePadding = 7;
constexpr float kCaretWidth = 1;
constexpr size_t kMaxUndoStates = 100;
constexpr float kUnderlineWidth = 1;
constexpr float kTargetUnderlineWidth = 2;
constexpr float kClauseGap = 1;

bool isTarget(const CompositionRun& run) {
    return run.kind == RunKind::TargetConverted || run.kind == RunKind::TargetNotConverted;
}

// Makes the text well-formed and removes control characters and line breaks. The field has one line.
std::string sanitize(std::string_view text) {
    std::u16string result = toUtf16(text);
    std::erase_if(result,
                  [](char16_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F) || c == 0x2028 || c == 0x2029; });
    return toUtf8(result);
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
    finishComposing(CompositionEnd::Cancel);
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
    placeholder_layout_.reset();
    host_.requestRedraw();
}

void TextField::setStyle(const TextStyle& style) {
    style_ = style;
    layout_.reset();
    placeholder_layout_.reset();
    revealCaret();
}

// A view may set these three while it draws, so an unchanged value must not request another redraw.
void TextField::setAlignRight(bool right) {
    if (right == align_right_) return;
    align_right_ = right;
    host_.requestRedraw();
}

void TextField::setInvalid(bool invalid) {
    if (invalid == invalid_) return;
    invalid_ = invalid;
    host_.requestRedraw();
}

void TextField::setInset(float inset) {
    if (inset == inset_) return;
    inset_ = inset;
    revealCaret();
}

void TextField::setEnabled(bool enabled) {
    if (enabled == enabled_) return;
    // Completing would change the text of a field that is being disabled.
    if (!enabled) finishComposing(CompositionEnd::Cancel);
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
    finishComposing(CompositionEnd::Complete);
    step_ = Step::None;
    anchor_ = snap(anchor);
    caret_ = snap(caret);
    revealCaret();
}

bool TextField::keyDown(const KeyEvent& event) {
    if (!enabled_) return false;
    // Ctrl with Alt is AltGr, which types characters.
    const bool command = event.ctrl && !event.alt;
    // The keys from A on are only shortcuts. Keys that are not handled leave the undo step and the composition
    // alone: a typed letter, and every key that the input method takes, arrives as a key too.
    if (event.key == Key::Other || event.key > Key::Z || (event.key >= Key::A && !command)) return false;
    finishComposing(CompositionEnd::Complete);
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
        case Key::A: select(0, text_.size()); return true;
        case Key::C:
        case Key::X: {
            step_ = Step::None;
            if (begin == end) return true;
            const bool written = host_.writeClipboard(std::string_view(text_).substr(begin, end - begin));
            // Deleting what did not reach the clipboard would lose it.
            if (written && event.key == Key::X) replace(begin, end, {}, Step::None);
            return true;
        }
        case Key::V: {
            step_ = Step::None;
            const std::optional<std::string> clipboard = host_.readClipboard();
            if (!clipboard) return true;
            const std::string clean = sanitize(*clipboard);
            if (!clean.empty()) replace(begin, end, clean, Step::None);
            return true;
        }
        case Key::Z: restore(undo_, redo_); return true;
        case Key::Y: restore(redo_, undo_); return true;
        default: break;
    }
    return false;
}

void TextField::insertText(std::string_view text) {
    if (!enabled_) return;
    const std::string clean = sanitize(text);
    // Keys such as Backspace and Ctrl+A also arrive as control characters, which must not touch the selection.
    if (clean.empty()) return;
    finishComposing(CompositionEnd::Complete);
    replace(std::min(anchor_, caret_), std::max(anchor_, caret_), clean, Step::Typing);
}

void TextField::pointerDown(const PointerEvent& event) {
    if (!enabled_) return;
    // The press refers to what is on the screen now, and completing moves the caret, which can scroll.
    const float scroll = scroll_;
    finishComposing(CompositionEnd::Complete);
    scroll_ = scroll;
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
    // The shell completes the composition before the focus leaves, so anything left here is discarded.
    if (!focused) endComposition();
    if (focused == focused_) return;
    focused_ = focused;
    drag_ = Drag::None;
    step_ = Step::None;
    blink_start_ = host_.now();
    host_.requestRedraw();
}

void TextField::startComposition() { updateComposition({}); }

void TextField::updateComposition(Composition composition) {
    if (!enabled_) return;
    std::string clean = sanitize(composition.text);
    if (clean != composition.text) {
        // The offsets refer to the text as it was given.
        composition.text = std::move(clean);
        composition.runs = {{.begin = 0, .end = composition.text.size(), .kind = RunKind::Input}};
        composition.caret = composition.text.size();
    }
    const size_t size = composition.text.size();
    composition.caret = std::min(composition.caret, size);
    for (CompositionRun& run : composition.runs) {
        run.end = std::min(run.end, size);
        run.begin = std::min(run.begin, run.end);
    }
    composition_ = std::move(composition);
    layout_.reset();
    drag_ = Drag::None;
    step_ = Step::None;
    revealCaret();
}

void TextField::commitComposition(std::string_view text) {
    if (!enabled_) return;
    const std::string clean = sanitize(text);
    // The composition stays active and empty, so that a following update comes after the committed text.
    if (composition_) composition_ = Composition{};
    // An empty result must not delete the selection that the composition only covered.
    if (clean.empty()) {
        layout_.reset();
        revealCaret();
        return;
    }
    replace(std::min(anchor_, caret_), std::max(anchor_, caret_), clean, Step::None);
}

void TextField::endComposition() {
    if (!composition_) return;
    composition_.reset();
    layout_.reset();
    revealCaret();
}

Rect TextField::caretRect() const {
    const TextLayout& shaped = layout();
    return Rect{.x = textLeft() + shaped.caretX(displayedCaret()),
                .y = bounds_.y + (bounds_.height - shaped.height()) / 2,
                .width = kCaretWidth,
                .height = shaped.height()};
}

Rect TextField::compositionRect() const {
    Rect rect = caretRect();
    if (!showsComposition()) return rect;
    size_t begin = 0;
    size_t end = composition_->text.size();
    const auto target = std::ranges::find_if(composition_->runs, isTarget);
    if (target != composition_->runs.end()) {
        begin = target->begin;
        end = target->end;
    }
    const size_t start = std::min(anchor_, caret_);
    const std::vector<TextSpan> spans = layout().spans(start + begin, start + end);
    if (spans.empty()) return rect;
    float left = spans.front().left;
    float right = spans.front().right;
    for (const TextSpan& span : spans) {
        left = std::min(left, span.left);
        right = std::max(right, span.right);
    }
    // A clause can be scrolled partly out of the field, and the candidate window belongs at the field.
    const float view_left = viewLeft();
    const float view_right = view_left + viewWidth();
    rect.x = std::clamp(textLeft() + left, view_left, view_right);
    rect.width = std::clamp(textLeft() + right, view_left, view_right) - rect.x;
    return rect;
}

std::optional<std::chrono::milliseconds> TextField::untilBlink() const {
    if (!focused_ || !enabled_) return std::nullopt;
    const std::optional<std::chrono::milliseconds> interval = blinkInterval();
    if (!interval) return std::nullopt;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(host_.now() - blink_start_);
    return *interval - elapsed % *interval;
}

void TextField::draw(Canvas& canvas, const Look& look) const {
    const tokens::Palette& palette = look.palette;
    const float radius = look.sizes.radius_md;
    const float hairline = look.sizes.hairline;
    if (enabled_) {
        canvas.fillRect(bounds_, palette.field, radius);
        if (hovered_) canvas.fillRect(bounds_, palette.hover, radius);
    }
    if (!enabled_) {
        canvas.strokeRect(bounds_, palette.line, hairline, radius);
    } else if (focused_) {
        // The ring of the focus also covers the border of an invalid field.
        canvas.strokeRect(bounds_, palette.accent, look.sizes.focus_ring, radius);
    } else if (invalid_) {
        canvas.strokeRect(bounds_, palette.error, hairline, radius);
    } else {
        canvas.strokeRect(bounds_, hovered_ ? palette.muted : palette.input_border, hairline, radius);
    }

    const TextLayout& shaped = layout();
    // The caret rectangle also gives the top and the height of the line.
    const Rect caret = caretRect();
    const float origin = textLeft();
    const size_t start = std::min(anchor_, caret_);
    canvas.pushClip({.x = viewLeft(), .y = bounds_.y, .width = viewWidth(), .height = bounds_.height});

    if (enabled_ && focused_ && anchor_ != caret_ && !showsComposition()) {
        for (const TextSpan& span : shaped.spans(start, std::max(anchor_, caret_))) {
            canvas.fillRect(
                    {.x = origin + span.left, .y = caret.y, .width = span.right - span.left, .height = caret.height},
                    palette.selected);
        }
    }

    if (text_.empty() && !showsComposition()) {
        if (!placeholder_.empty()) {
            if (!placeholder_layout_) placeholder_layout_ = host_.textSystem().createLayout(placeholder_, style_);
            const float x =
                    align_right_ ? viewLeft() + std::max(0.0F, viewWidth() - placeholder_layout_->width()) : viewLeft();
            canvas.drawText(*placeholder_layout_, {.x = x, .y = caret.y}, enabled_ ? palette.muted : palette.faint);
        }
    } else {
        const Color ink = muted_ ? palette.muted : palette.text;
        canvas.drawText(shaped, {.x = origin, .y = caret.y}, enabled_ ? ink : palette.faint);
    }

    if (showsComposition()) {
        for (const CompositionRun& run : composition_->runs) {
            if (run.begin == run.end) continue;
            const float thickness = isTarget(run) ? kTargetUnderlineWidth : kUnderlineWidth;
            // Shortened when another clause follows, so that the two lines do not join.
            const float gap = run.end < composition_->text.size() ? kClauseGap : 0;
            for (const TextSpan& span : shaped.spans(start + run.begin, start + run.end)) {
                canvas.fillRect({.x = origin + span.left,
                                 .y = caret.y + caret.height - thickness,
                                 .width = span.right - span.left - gap,
                                 .height = thickness},
                                palette.text);
            }
        }
    }

    if (enabled_ && focused_) {
        const std::optional<std::chrono::milliseconds> interval = blinkInterval();
        if (!interval || (host_.now() - blink_start_) / *interval % 2 == 0) canvas.fillRect(caret, palette.text);
    }
    canvas.popClip();
}

void TextField::finishComposing(CompositionEnd how) {
    if (!composition_) return;
    // The host usually calls commitComposition and endComposition before this returns.
    host_.finishComposition(how);
    // A composition that is left would attach itself to whatever is selected next.
    endComposition();
}

size_t TextField::displayedCaret() const {
    return showsComposition() ? std::min(anchor_, caret_) + composition_->caret : caret_;
}

std::optional<std::chrono::milliseconds> TextField::blinkInterval() const {
    // The caret stays visible while composing.
    if (showsComposition()) return std::nullopt;
    const std::optional<std::chrono::milliseconds> interval = host_.caretBlinkInterval();
    if (!interval || interval->count() <= 0) return std::nullopt;
    return interval;
}

float TextField::viewWidth() const { return std::max(0.0F, bounds_.width - 2 * kSidePadding - inset_); }

float TextField::viewLeft() const { return bounds_.x + kSidePadding + inset_; }

float TextField::textLeft() const {
    // A text that fits ends one caret before the right edge, where a scrolled text does.
    const float free = align_right_ ? std::max(0.0F, viewWidth() - (layout().width() + kCaretWidth)) : 0;
    return viewLeft() + free - scroll_;
}

const TextLayout& TextField::layout() const {
    if (!layout_) {
        std::string shown = text_;
        if (showsComposition()) {
            const size_t start = std::min(anchor_, caret_);
            shown.replace(start, std::max(anchor_, caret_) - start, composition_->text);
        }
        layout_ = host_.textSystem().createLayout(shown, style_);
    }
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

TextHit TextField::hitTest(Point position) const { return layout().hitTest(position.x - textLeft()); }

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
    const float view = viewWidth();
    const float x = shaped.caretX(displayedCaret());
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
