#include "ui/settings/form.h"

#include <algorithm>

#include "ui/look.h"
#include "ui/parts.h"

namespace dwso::form {
namespace {

// `.setting`, the label column.
constexpr float kLabelWidth = 26 * kChWidth;

float markWidth(Frame& frame) { return frame.look.sizes.space_1 + frame.text.get("*", frame.look.strong).width(); }

}  // namespace

float labelColumn(Frame& frame, std::span<const Label> labels) {
    float widest = kLabelWidth;
    for (const Label& label : labels) {
        const float mark = label.restart ? markWidth(frame) : 0;
        widest = std::max(widest, frame.text.get(label.text, frame.look.body).width() + mark);
    }
    return widest;
}

float rowHeight(Frame& frame, float control_width, std::string_view message) {
    const float control = frame.look.sizes.control_height;
    if (message.empty()) return control;
    const TextLimit limit{.kind = TextLimit::Kind::Wrap, .width = control_width};
    return control + frame.look.sizes.space_1 + frame.text.get(message, frame.look.body, limit).height();
}

Rect row(Frame& frame, const Rect& area, float label_width, const Label& label, std::string_view message,
         std::string_view key, std::string_view restart_tooltip) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Rect line{.x = area.x, .y = area.y, .width = label_width, .height = sizes.control_height};
    // A little room, so that the rounding of the widths does not cut the widest label.
    const Rect taken = parts::text(frame, label.text, frame.look.body, p.text,
                                   {.x = line.x, .y = line.y, .width = line.width + 1, .height = line.height});
    if (label.restart) {
        const float x = taken.x + taken.width + sizes.space_1;
        const Rect mark =
                parts::text(frame, "*", frame.look.strong, p.muted,
                            {.x = x, .y = line.y, .width = line.x + line.width - x + 1, .height = line.height});
        frame.add({.id = {.kind = "restart", .key = std::string(key)},
                   .rect = mark,
                   .role = Role::Text,
                   .name = std::string(restart_tooltip),
                   .tooltip = std::string(restart_tooltip)});
    }
    const float x = area.x + label_width + sizes.space_5;
    const Rect control{.x = x, .y = area.y, .width = area.x + area.width - x, .height = sizes.control_height};
    if (!message.empty()) {
        const TextLimit limit{.kind = TextLimit::Kind::Wrap, .width = control.width};
        frame.canvas.drawText(frame.text.get(message, frame.look.body, limit),
                              {.x = control.x, .y = control.y + control.height + sizes.space_1}, p.error);
    }
    return control;
}

}  // namespace dwso::form
