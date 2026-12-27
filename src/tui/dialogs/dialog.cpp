#include "tui/dialogs/dialog.h"

#include <algorithm>
#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "tui/fit.h"
#include "tui/look.h"

namespace dwso::tui {
namespace {

constexpr int kWidth = 76;
// Between the name of a fact and its value, and between two buttons.
constexpr int kGap = 2;
// A place behind the last line of any body, which the next frame brings back to the end.
constexpr int kToEnd = 1 << 24;

// The lines of the body that a field takes.
struct FieldLines {
    size_t field = 0;
    int label = 0;
    int input = 0;
    int last = 0;
    int caret = 0;  // the column of its caret
};

// A button as it is drawn, in the lines below the body.
struct PlacedButton {
    int line = 0;
    int x = 0;
    int width = 0;
    std::string text{};
};

}  // namespace

After Dialog::onKey(const KeyPress& key, const KeyBindings& bindings, DialogContext& context) {
    const size_t fields = fieldCount();
    if (fields == 0) {
        const std::optional<KeyAction> action = bindings.resolve(KeyContext::Dialog, key);
        if (!action) return After::Stay;
        const int page = std::max(1, seen_ - 1);
        // The next frame keeps the place within the lines.
        switch (*action) {
            case KeyAction::SelectItem:
            case KeyAction::ConfirmYes: return press(defaultButton(), context);
            case KeyAction::ConfirmNo:
            case KeyAction::Back: return After::Close;
            case KeyAction::MoveUp: top_ -= 1; break;
            case KeyAction::MoveDown: top_ += 1; break;
            case KeyAction::PageUp: top_ -= page; break;
            case KeyAction::PageDown: top_ += page; break;
            case KeyAction::MoveToTop: top_ = 0; break;
            case KeyAction::MoveToBottom: top_ = kToEnd; break;
            default: break;
        }
        return After::Stay;
    }

    // These keys are the same whatever the configuration says, because a field has to be able to take any character.
    if (!key.ctrl && !key.alt) {
        const size_t stops = fields + buttonCount();
        const bool back = key.code == KeyCode::BackTab || key.code == KeyCode::Up;
        if (back || key.code == KeyCode::Tab || key.code == KeyCode::Down) {
            focus_ = (focus_ + (back || key.shift ? stops - 1 : 1)) % stops;
            reveal_ = true;
            return After::Stay;
        }
        if (key.code == KeyCode::Escape) return After::Close;
        if (key.code == KeyCode::Enter) return press(focus_ < fields ? defaultButton() : focus_ - fields, context);
    }
    if (LineEdit* const line = focusedField()) {
        const std::string before = line->text();
        if (line->onKey(key)) reveal_ = true;
        if (line->text() != before) edited();
    }
    return After::Stay;
}

LineEdit* Dialog::focusedField() { return focus_ < fieldCount() ? &fields_[focus_] : nullptr; }

void Dialog::focusField(size_t field) {
    if (field >= fieldCount()) return;
    focus_ = field;
    reveal_ = true;
}

void Dialog::draw(ftxui::Screen& screen, const DialogContent& content, const Area& room, std::vector<Hit>& hits,
                  std::optional<Caret>& caret) {
    const int width = std::min(kWidth, room.width);
    const int inner = std::max(0, width - kCardFrame);

    int name_width = 0;
    for (const DialogPart& part : content.body) {
        if (const auto* fact = std::get_if<DialogFact>(&part)) {
            name_width = std::max(name_width, ftxui::string_width(fact->name));
        }
    }
    name_width = std::min(name_width, inner / 3);

    ftxui::Elements lines;
    std::vector<FieldLines> placed;
    const auto here = [&lines] { return static_cast<int>(lines.size()); };
    const auto wrapped = [&lines, inner](const std::string& text, DialogText::Tone tone) {
        for (const std::string& one : wrapText(text, inner)) {
            ftxui::Element line = cell(one, inner);
            if (tone == DialogText::Tone::Muted) line = look::muted(std::move(line));
            if (tone == DialogText::Tone::Error) line = look::error(std::move(line));
            lines.push_back(std::move(line));
        }
    };
    for (const DialogPart& part : content.body) {
        if (const auto* text = std::get_if<DialogText>(&part)) {
            wrapped(text->text, text->tone);
        } else if (const auto* name = std::get_if<DialogName>(&part)) {
            lines.push_back(cell(fitName(oneLine(name->name), inner), inner));
        } else if (const auto* fact = std::get_if<DialogFact>(&part)) {
            const int value_width = inner - name_width - kGap;
            std::string label = fact->name;
            for (const std::string& value : wrapText(oneLine(fact->value), value_width)) {
                lines.push_back(ftxui::hbox({look::muted(cell(std::exchange(label, {}), name_width)), cell("", kGap),
                                             cell(value, value_width)}));
            }
        } else if (const auto* field = std::get_if<DialogField>(&part)) {
            FieldLines at{.field = field->field, .label = here()};
            const bool keys = focus_ == field->field;
            ftxui::Element label = cell(field->label, inner);
            lines.push_back(keys ? ftxui::bold(std::move(label)) : std::move(label));
            at.input = here();
            LineEdit& line = fields_[field->field];
            const LineEdit::View view = line.view(inner);
            at.caret = view.caret;
            ftxui::Element input = cell(view.text, inner);
            if (line.text().empty() && !field->placeholder.empty()) {
                input = look::muted(cell(field->placeholder, inner));
            }
            // The line under it tells where text is typed.
            lines.push_back(ftxui::underlined(std::move(input)));
            if (!field->message.empty()) {
                wrapped(field->message, DialogText::Tone::Error);
            } else if (!field->hint.empty()) {
                wrapped(field->hint, DialogText::Tone::Muted);
            }
            at.last = here() - 1;
            placed.push_back(at);
        } else {
            lines.push_back(cell("", inner));
        }
    }

    // The buttons at the right, on as many lines as they need.
    std::vector<PlacedButton> buttons;
    int button_lines = content.buttons.empty() ? 0 : 1;
    for (const std::string& label : content.buttons) {
        const std::string text = fitText("[ " + label + " ]", inner);
        const int size = ftxui::string_width(text);
        int x = 0;
        if (!buttons.empty() && buttons.back().line == button_lines - 1) {
            x = buttons.back().x + buttons.back().width + kGap;
        }
        if (x + size > inner) {
            x = 0;
            ++button_lines;
        }
        buttons.push_back({.line = button_lines - 1, .x = x, .width = size, .text = text});
    }
    // A blank line stands between the body and the buttons.
    ftxui::Elements foot{cell("", inner)};
    const size_t with_keys = fieldCount() == 0 ? defaultButton() : focus_ - fieldCount();
    size_t next = 0;
    for (int line = 0; line < button_lines; ++line) {
        const size_t first = next;
        while (next < buttons.size() && buttons[next].line == line) ++next;
        const int shift = inner - (buttons[next - 1].x + buttons[next - 1].width);
        ftxui::Elements parts{cell("", shift)};
        for (size_t i = first; i < next; ++i) {
            buttons[i].x += shift;
            if (i > first) parts.push_back(cell("", kGap));
            ftxui::Element button = cell(buttons[i].text, buttons[i].width);
            if (i == with_keys) {
                button = look::cursor(std::move(button), true);
            } else if (i == defaultButton()) {
                button = ftxui::bold(std::move(button));
            }
            parts.push_back(std::move(button));
        }
        foot.push_back(ftxui::hbox(std::move(parts)));
    }

    const int total = here();
    const Area area = middleOf(room, width, total + static_cast<int>(foot.size()) + 2);
    seen_ = std::max(0, area.height - 2 - static_cast<int>(foot.size()));
    const auto focused = std::ranges::find(placed, focus_, &FieldLines::field);
    if (reveal_ && focused != placed.end() && seen_ > 0) {
        // The last of these wins where there is no room for all.
        for (const int line : {focused->last, focused->label, focused->input}) top_ = scrolledTo(top_, line, seen_);
    }
    reveal_ = false;
    top_ = std::clamp(top_, 0, std::max(0, total - seen_));

    drawCard(screen, area, content.title, lines, top_, foot);
    addCardHits(hits, screen, area);
    if (area.width <= kCardFrame || area.height < 3) return;
    const auto seen = [this](int line) { return line >= top_ && line < top_ + seen_; };
    for (const FieldLines& field : placed) {
        for (const int line : {field.label, field.input}) {
            if (!seen(line)) continue;
            hits.push_back({.box = boxOf({.x = area.x + 2, .y = area.y + 1 + line - top_, .width = inner, .height = 1}),
                            .what = hit::OfField{.index = field.field}});
        }
    }
    if (focused != placed.end() && seen(focused->input)) {
        caret = Caret{.x = area.x + 2 + focused->caret, .y = area.y + 1 + focused->input - top_};
    }
    for (size_t i = 0; i < buttons.size(); ++i) {
        // Behind the blank line.
        const int y = area.y + 1 + seen_ + 1 + buttons[i].line;
        if (y >= area.y + area.height - 1) break;
        hits.push_back({.box = boxOf({.x = area.x + 2 + buttons[i].x, .y = y, .width = buttons[i].width, .height = 1}),
                        .what = hit::OfButton{.index = i}});
    }
}

}  // namespace dwso::tui
