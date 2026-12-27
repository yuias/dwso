#include "ui/parts.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "ui/text_field.h"

namespace dwso::parts {

void icon(Frame& frame, IconName name, Point centre, const Color& color) {
    const float size = frame.look.sizes.icon_size;
    frame.canvas.drawIcon(iconOf(name),
                          {.x = centre.x - size / 2, .y = centre.y - size / 2, .width = size, .height = size}, color);
}

Rect text(Frame& frame, std::string_view shown, const TextStyle& style, const Color& color, const Rect& area,
          Align align) {
    if (area.width <= 0 || shown.empty()) return {.x = area.x, .y = area.y};
    const TextLayout& layout = frame.text.get(shown, style, {.kind = TextLimit::Kind::Ellipsis, .width = area.width});
    Rect taken{.x = area.x,
               .y = area.y + (area.height - layout.height()) / 2,
               .width = layout.width(),
               .height = layout.height()};
    if (align == Align::Center) taken.x += (area.width - taken.width) / 2;
    if (align == Align::End) taken.x += area.width - taken.width;
    frame.canvas.drawText(layout, {.x = taken.x, .y = taken.y}, color);
    return taken;
}

Rect tippedText(Frame& frame, ElementId id, std::string_view shown, const TextStyle& style, const Color& color,
                const Rect& area, Align align) {
    const Rect taken = text(frame, shown, style, color, area, align);
    if (taken.width > 0 &&
        frame.text.get(shown, style, {.kind = TextLimit::Kind::Ellipsis, .width = area.width}).elided()) {
        frame.add({.id = std::move(id),
                   .rect = taken,
                   .role = Role::Text,
                   .name = std::string(shown),
                   .tooltip = std::string(shown)});
    }
    return taken;
}

void iconButton(Frame& frame, ElementId id, const Rect& rect, IconName name_of_icon, std::string_view name,
                bool enabled) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    if (enabled && frame.pressed(id)) {
        frame.canvas.fillRect(rect, p.press, sizes.radius_md);
        frame.canvas.strokeRect(rect, p.muted, sizes.hairline, sizes.radius_md);
    } else if (enabled && frame.hovered(id)) {
        frame.canvas.fillRect(rect, p.hover, sizes.radius_md);
    }
    icon(frame, name_of_icon, {.x = rect.x + rect.width / 2, .y = rect.y + rect.height / 2},
         enabled ? p.text : p.faint);
    frame.add({.id = std::move(id),
               .rect = rect,
               .role = Role::Button,
               .name = std::string(name),
               .enabled = enabled,
               .tooltip = std::string(name)});
}

float textButtonWidth(Frame& frame, std::string_view label) {
    const tokens::Sizes& sizes = frame.look.sizes;
    // The padding and the border are both outside the text.
    return frame.text.get(label, frame.look.body).width() + 2 * (sizes.space_5 + sizes.hairline);
}

void textButton(Frame& frame, ElementId id, const Rect& rect, std::string_view label, bool primary, bool enabled,
                std::string tooltip) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const bool pressed = enabled && frame.pressed(id);
    const bool hovered = enabled && frame.hovered(id);
    const Color ink = !enabled ? p.faint : primary ? p.on_accent : p.text;
    Color border = !enabled ? p.line : primary ? p.accent : p.border;
    if (enabled) frame.canvas.fillRect(rect, primary ? p.accent : p.control, sizes.radius_md);
    const bool ringed = primary && (hovered || pressed);
    if (ringed) {
        // The accent fill is too close to its own hover and press layers to tell them apart, so a ring in the ink
        // colour shows the state.
        frame.canvas.strokeRect(rect, p.on_accent, pressed ? sizes.focus_ring : sizes.hairline, sizes.radius_md);
    } else {
        if (hovered || pressed) {
            frame.canvas.fillRect(rect, pressed ? p.press : p.hover, sizes.radius_md);
            border = pressed ? p.muted : p.input_border;
        }
        frame.canvas.strokeRect(rect, border, sizes.hairline, sizes.radius_md);
    }
    text(frame, label, frame.look.body, ink, rect, Align::Center);
    if (frame.ringed(id)) {
        if (primary) {
            // A ring inside the accent fill would have the colour of the fill, so it goes outside.
            const float out = sizes.hairline + sizes.focus_ring;
            frame.canvas.strokeRect({.x = rect.x - out,
                                     .y = rect.y - out,
                                     .width = rect.width + 2 * out,
                                     .height = rect.height + 2 * out},
                                    p.accent, sizes.focus_ring, sizes.radius_md + out);
        } else {
            frame.canvas.strokeRect(rect, p.accent, sizes.focus_ring, sizes.radius_md);
        }
    }
    frame.add({.id = std::move(id),
               .rect = rect,
               .role = Role::Button,
               .name = std::string(label),
               .enabled = enabled,
               .tooltip = std::move(tooltip),
               .tab_stop = enabled});
}

void checkBox(Frame& frame, ElementId id, const Rect& rect, bool checked, std::string_view name, bool enabled) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const float side = sizes.check_size;
    const Rect box{.x = rect.x + (rect.width - side) / 2,
                   .y = rect.y + (rect.height - side) / 2,
                   .width = side,
                   .height = side};
    const bool pressed = enabled && frame.pressed(id);
    const bool hovered = enabled && frame.hovered(id);
    Color border = checked ? p.accent : p.input_border;
    if (!enabled) border = checked ? p.faint : p.line;
    if (enabled) frame.canvas.fillRect(box, checked ? p.accent : p.field, sizes.radius_sm);
    if (pressed || hovered) {
        frame.canvas.fillRect(box, pressed ? p.press : p.hover, sizes.radius_sm);
        border = p.text;
    }
    frame.canvas.strokeRect(box, border, sizes.hairline, sizes.radius_sm);
    if (checked) {
        const float line = sizes.hairline;
        frame.canvas.drawIcon(
                iconOf(IconName::Check),
                {.x = box.x + line, .y = box.y + line, .width = side - 2 * line, .height = side - 2 * line},
                enabled ? p.on_accent : p.faint);
    }
    if (frame.ringed(id)) frame.canvas.strokeRect(box, p.accent, sizes.focus_ring, sizes.radius_sm);
    frame.add({.id = std::move(id),
               .rect = rect,
               .role = Role::CheckBox,
               .name = std::string(name),
               .enabled = enabled,
               .selected = checked,
               .tab_stop = enabled});
}

void field(Frame& frame, ElementId id, const Rect& rect, TextField& text_field, std::string_view name,
           std::string tooltip) {
    text_field.setBounds(rect);
    text_field.setHovered(frame.hovered(id));
    text_field.draw(frame.canvas, frame.look);
    frame.add({.id = std::move(id),
               .rect = rect,
               .role = Role::TextField,
               .name = std::string(name),
               .enabled = text_field.enabled(),
               .tooltip = std::move(tooltip),
               .cursor = text_field.cursor(),
               .field = &text_field,
               .tab_stop = text_field.enabled()});
}

void select(Frame& frame, ElementId id, const Rect& rect, std::string_view value, std::string_view name, bool open,
            bool enabled, bool invalid, bool muted) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const bool pressed = enabled && (open || frame.pressed(id));
    const bool hovered = enabled && frame.hovered(id);
    Color border = !enabled ? p.line : invalid ? p.error : p.input_border;
    if (enabled) frame.canvas.fillRect(rect, p.field, sizes.radius_md);
    if (pressed || hovered) {
        frame.canvas.fillRect(rect, pressed ? p.press : p.hover, sizes.radius_md);
        border = pressed ? p.accent : p.muted;
    }
    frame.canvas.strokeRect(rect, border, sizes.hairline, sizes.radius_md);
    const float inset = sizes.hairline + sizes.space_3;
    const float chevron = rect.x + rect.width - inset - sizes.icon_size;
    text(frame, value, frame.look.body,
         !enabled ? p.faint
         : muted  ? p.muted
                  : p.text,
         {.x = rect.x + inset, .y = rect.y, .width = chevron - sizes.space_3 - rect.x - inset, .height = rect.height});
    icon(frame, IconName::ChevronDown, {.x = chevron + sizes.icon_size / 2, .y = rect.y + rect.height / 2},
         enabled ? p.muted : p.faint);
    if (frame.ringed(id)) frame.canvas.strokeRect(rect, p.accent, sizes.focus_ring, sizes.radius_md);
    frame.add({.id = std::move(id),
               .rect = rect,
               .role = Role::ComboBox,
               .name = std::string(name),
               .enabled = enabled,
               .selected = open,
               .tab_stop = enabled});
}

float tabWidth(Frame& frame, std::string_view label, bool marked) {
    const tokens::Sizes& sizes = frame.look.sizes;
    // With the label in bold, so that no tab moves when another one is selected.
    const float width = frame.text.get(label, frame.look.strong).width() + 2 * sizes.space_5;
    return marked ? width + sizes.space_3 + sizes.icon_size : width;
}

void tab(Frame& frame, ElementId id, const Rect& rect, std::string_view label, bool selected, bool marked) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const bool pressed = frame.pressed(id);
    const bool hovered = frame.hovered(id);
    if (pressed || hovered) frame.canvas.fillRect(rect, pressed ? p.press : p.hover, sizes.radius_md);
    const TextStyle& style = selected ? frame.look.strong : frame.look.body;
    const Rect taken = text(
            frame, label, style, selected || pressed || hovered ? p.text : p.muted,
            {.x = rect.x + sizes.space_5, .y = rect.y, .width = rect.width - sizes.space_5, .height = rect.height});
    if (marked) {
        icon(frame, IconName::Error,
             {.x = taken.x + taken.width + sizes.space_3 + sizes.icon_size / 2, .y = rect.y + rect.height / 2},
             p.error);
    }
    if (selected) {
        frame.canvas.fillRect({.x = rect.x,
                               .y = rect.y + rect.height - sizes.selection_bar,
                               .width = rect.width,
                               .height = sizes.selection_bar},
                              p.accent);
    }
    if (frame.ringed(id)) frame.canvas.strokeRect(rect, p.accent, sizes.focus_ring, sizes.radius_md);
    frame.add({.id = std::move(id),
               .rect = rect,
               .role = Role::Tab,
               .name = std::string(label),
               .selected = selected,
               .tab_stop = selected});
}

namespace {

// Where the text of a note begins, after the room of its icon.
float noteInset(const tokens::Sizes& sizes) { return sizes.space_3 + sizes.icon_size + sizes.space_3; }

TextLimit noteLimit(const tokens::Sizes& sizes, float width) {
    return {.kind = TextLimit::Kind::Wrap, .width = width - noteInset(sizes) - sizes.space_3};
}

}  // namespace

float noteHeight(Frame& frame, float width, std::string_view shown) {
    const tokens::Sizes& sizes = frame.look.sizes;
    return frame.text.get(shown, frame.look.body, noteLimit(sizes, width)).height() + 2 * sizes.space_3;
}

void note(Frame& frame, const Rect& rect, std::string_view shown, bool error) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    frame.canvas.fillRect(rect, error ? p.error_soft : p.well, sizes.radius_md);
    if (error) {
        // The icon stands at the first line.
        const float line = std::ceil(frame.text.get(" ", frame.look.body).height());
        icon(frame, IconName::Error,
             {.x = rect.x + sizes.space_3 + sizes.icon_size / 2, .y = rect.y + sizes.space_3 + line / 2},
             p.status_error);
    }
    frame.canvas.drawText(frame.text.get(shown, frame.look.body, noteLimit(sizes, rect.width)),
                          {.x = rect.x + noteInset(sizes), .y = rect.y + sizes.space_3}, p.text);
}

void progressBar(Frame& frame, const Rect& rect, std::optional<float> share, bool on_selected) {
    const tokens::Palette& p = frame.look.palette;
    const float radius = frame.look.sizes.radius_sm;
    // The usual track is as light as the fill of a selected row.
    frame.canvas.fillRect(rect, on_selected ? p.press : p.progress_track, radius);
    if (share && *share > 0) {
        Rect done = rect;
        done.width *= std::min(*share, 1.0F);
        frame.canvas.fillRect(done, p.accent, radius);
    }
}

void scrollBars(Frame& frame, const ScrollArea& area) {
    const tokens::Sizes& sizes = frame.look.sizes;
    for (const ScrollAxis axis : {ScrollAxis::X, ScrollAxis::Y}) {
        const std::optional<ScrollBar> bar = scrollBar(area, axis, sizes.scrollbar_width);
        if (!bar) continue;
        frame.canvas.fillRect(bar->thumb, frame.look.palette.scrollbar, sizes.radius_sm);
        frame.add({.id = scrollBarId(area, axis), .rect = bar->track, .role = Role::ScrollBar, .name = "Scroll bar"});
    }
}

void rowBackground(Frame& frame, const Rect& rect, const ElementId& id, bool selected) {
    const tokens::Palette& p = frame.look.palette;
    if (selected) {
        frame.canvas.fillRect(rect, p.selected);
        frame.canvas.fillRect(
                {.x = rect.x, .y = rect.y, .width = frame.look.sizes.selection_bar, .height = rect.height}, p.accent);
    } else if (frame.pressed(id)) {
        frame.canvas.fillRect(rect, p.press);
    } else if (frame.hovered(id)) {
        frame.canvas.fillRect(rect, p.hover);
    }
}

IconName statusIcon(DownloadStatus status) {
    switch (status) {
        case DownloadStatus::Pending: return IconName::Pending;
        case DownloadStatus::Downloading: return IconName::Downloading;
        case DownloadStatus::Paused: return IconName::Paused;
        case DownloadStatus::Completed: return IconName::Completed;
        case DownloadStatus::Error: return IconName::Error;
        case DownloadStatus::Deleted: return IconName::Deleted;
    }
    return IconName::Pending;
}

Color statusColor(const Look& look, DownloadStatus status) {
    const tokens::Palette& p = look.palette;
    switch (status) {
        case DownloadStatus::Pending: return p.status_pending;
        case DownloadStatus::Downloading: return p.status_downloading;
        case DownloadStatus::Paused: return p.status_paused;
        case DownloadStatus::Completed: return p.status_completed;
        case DownloadStatus::Error: return p.status_error;
        case DownloadStatus::Deleted: return p.status_deleted;
    }
    return p.status_pending;
}

void focusRing(Frame& frame, const Rect& rect) {
    frame.canvas.strokeRect(rect, frame.look.palette.accent, frame.look.sizes.focus_ring);
}

void dropOutline(Frame& frame, const Rect& rect) {
    frame.canvas.dashRect(rect, frame.look.palette.accent, frame.look.sizes.focus_ring);
}

void paneTitle(Frame& frame, const Rect& rect, std::string_view title) {
    const tokens::Sizes& sizes = frame.look.sizes;
    text(frame, title, frame.look.strong, frame.look.palette.muted,
         {.x = rect.x + sizes.pane_padding,
          .y = rect.y,
          .width = rect.width - sizes.pane_padding - sizes.space_3,
          .height = rect.height});
    frame.canvas.fillRect(
            {.x = rect.x, .y = rect.y + rect.height - sizes.hairline, .width = rect.width, .height = sizes.hairline},
            frame.look.palette.line);
}

void closablePaneTitle(Frame& frame, const Rect& rect, std::string_view title, ElementId close,
                       std::string_view close_name) {
    const tokens::Sizes& sizes = frame.look.sizes;
    const float side = sizes.control_height;
    const Rect button{.x = rect.x + rect.width - sizes.space_3 - side,
                      .y = rect.y + (rect.height - side) / 2,
                      .width = side,
                      .height = side};
    paneTitle(frame, rect, title);
    iconButton(frame, std::move(close), button, IconName::Close, close_name);
}

void splitter(Frame& frame, ElementId id, const Rect& line, std::string_view name) {
    const tokens::Sizes& sizes = frame.look.sizes;
    const bool vertical = line.width < line.height;
    const float reach = (sizes.splitter_size - sizes.hairline) / 2;
    Rect area = line;
    Rect ring = line;
    if (vertical) {
        area.x -= reach;
        area.width += 2 * reach;
        ring.x += (line.width - sizes.focus_ring) / 2;
        ring.width = sizes.focus_ring;
    } else {
        area.y -= reach;
        area.height += 2 * reach;
        ring.y += (line.height - sizes.focus_ring) / 2;
        ring.height = sizes.focus_ring;
    }
    if (frame.pressed(id)) {
        frame.canvas.fillRect(ring, frame.look.palette.accent);
    } else if (frame.hovered(id)) {
        frame.canvas.fillRect(ring, frame.look.palette.scrollbar);
    }
    frame.add({.id = std::move(id),
               .rect = area,
               .role = Role::Splitter,
               .name = std::string(name),
               .cursor = vertical ? CursorKind::ResizeHorizontal : CursorKind::ResizeVertical});
}

}  // namespace dwso::parts
