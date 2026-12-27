#include "support/fields_screen.h"

#include <algorithm>
#include <cstddef>

#include "ui/look.h"

namespace dwso {
namespace {

bool isAt(const TextField& field, Point at) { return field.enabled() && contains(field.bounds(), at); }

}  // namespace

TextField& FieldsScreen::add(const Rect& bounds) {
    TextField& field = fields_.emplace_back(host_);
    field.setBounds(bounds);
    return field;
}

void FieldsScreen::draw(Canvas& canvas, Rect /*window*/) {
    const Look look = makeLook(Gui{}, dark_);
    for (const TextField& field : fields_) field.draw(canvas, look);
}

void FieldsScreen::pointerMove(Point at) {
    const TextField* const under = fieldAt(at);
    for (TextField& field : fields_) field.setHovered(&field == under);
    if (focus_ != nullptr) focus_->pointerMove({.position = at, .shift = false, .click_count = 1});
}

void FieldsScreen::pointerLeave() {
    for (TextField& field : fields_) field.setHovered(false);
}

void FieldsScreen::pointerDown(Button button, const PointerEvent& event) {
    if (button != Button::Left) return;
    TextField* const field = fieldAt(event.position);
    focus(field);
    if (field != nullptr) field->pointerDown(event);
}

void FieldsScreen::pointerUp(Button button, Point /*at*/) {
    if (button == Button::Left && focus_ != nullptr) focus_->pointerUp();
}

void FieldsScreen::captureLost() {
    if (focus_ != nullptr) focus_->pointerUp();
}

bool FieldsScreen::keyDown(const KeyEvent& event) {
    if (event.key == Key::Tab && !event.ctrl && !event.alt) {
        moveFocus(event.shift);
        return true;
    }
    return focus_ != nullptr && focus_->keyDown(event);
}

CursorKind FieldsScreen::cursorAt(Point at) const {
    const auto found = std::ranges::find_if(fields_, [at](const TextField& field) { return isAt(field, at); });
    return found == fields_.end() ? CursorKind::Arrow : found->cursor();
}

void FieldsScreen::setShellState(const ShellState& state) {
    if (state.active == active_) return;
    active_ = state.active;
    if (focus_ == nullptr) return;
    if (active_) {
        focus_->setFocused(true);
    } else {
        blur();
    }
}

std::optional<std::chrono::milliseconds> FieldsScreen::untilNextFrame() const {
    return focus_ != nullptr ? focus_->untilBlink() : std::nullopt;
}

TextField* FieldsScreen::fieldAt(Point at) {
    const auto found = std::ranges::find_if(fields_, [at](const TextField& field) { return isAt(field, at); });
    return found == fields_.end() ? nullptr : &*found;
}

void FieldsScreen::blur() {
    if (focus_ == nullptr) return;
    if (focus_->composing()) host_.finishComposition(CompositionEnd::Complete);
    focus_->setFocused(false);
}

void FieldsScreen::focus(TextField* field) {
    if (field == focus_) return;
    blur();
    focus_ = field;
    if (focus_ != nullptr && active_) focus_->setFocused(true);
}

void FieldsScreen::moveFocus(bool backward) {
    const size_t count = fields_.size();
    if (count == 0) return;
    // Without a focused field, the first step goes to the first field, or backwards to the last one.
    size_t index = backward ? 0 : count - 1;
    for (size_t i = 0; i < count; ++i) {
        if (&fields_[i] == focus_) index = i;
    }
    for (size_t step = 0; step < count; ++step) {
        index = (index + (backward ? count - 1 : 1)) % count;
        if (fields_[index].enabled()) {
            focus(&fields_[index]);
            return;
        }
    }
}

}  // namespace dwso
