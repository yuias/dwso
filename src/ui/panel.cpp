#include "ui/panel.h"

#include <algorithm>
#include <utility>

#include "ui/look_icons.h"
#include "ui/parts.h"

namespace dwso {
namespace {

float lineHeight(const PanelLine& line, const tokens::Sizes& sizes) {
    return line.separator ? sizes.hairline + 2 * sizes.menu_padding : sizes.menu_item_height;
}

}  // namespace

float panelHeight(std::span<const PanelLine> lines, const tokens::Sizes& sizes) {
    float height = 2 * (sizes.hairline + sizes.menu_padding);
    for (const PanelLine& line : lines) height += lineHeight(line, sizes);
    return height;
}

void drawPanel(Frame& frame, const Rect& rect, Panel& panel, std::string_view kind, std::optional<size_t> expanded) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    frame.canvas.dropShadow(rect, sizes.radius_lg, p.shadow_popup);
    frame.canvas.fillRect(rect, p.popup, sizes.radius_lg);
    frame.canvas.strokeRect(rect, p.border, sizes.hairline, sizes.radius_lg);

    const Rect view{.x = rect.x + sizes.hairline,
                    .y = rect.y + sizes.hairline,
                    .width = rect.width - 2 * sizes.hairline,
                    .height = std::max(0.0F, rect.height - 2 * sizes.hairline)};
    const ScrollArea scroll{.id = {.kind = "panel", .key = std::string(kind)},
                            .view = view,
                            .content_width = view.width,
                            .content_height = panelHeight(panel.lines, sizes) - 2 * sizes.hairline,
                            .state = &panel.scroll,
                            .row = sizes.menu_item_height};
    if (std::exchange(panel.reveal, false) && panel.highlight && *panel.highlight < panel.lines.size()) {
        float top = 0;
        for (size_t i = 0; i < *panel.highlight; ++i) top += lineHeight(panel.lines[i], sizes);
        const float bottom = top + sizes.menu_item_height + 2 * sizes.menu_padding;
        panel.scroll.y = std::min(std::max(panel.scroll.y, bottom - view.height), top);
    }
    frame.addScroll(scroll);
    // A bar lies over the content, so the lines make room for it where there is one.
    const float bar = scroll.content_height > view.height ? sizes.scrollbar_width : 0;

    const bool marks = std::ranges::any_of(panel.lines, [](const PanelLine& line) { return line.mark.has_value(); });
    float y = view.y - panel.scroll.y + sizes.menu_padding;
    frame.pushClip(view);
    for (size_t i = 0; i < panel.lines.size(); ++i) {
        const PanelLine& line = panel.lines[i];
        // A list of fonts has hundreds of lines: only those that are seen are laid out.
        if (const float height = lineHeight(line, sizes); y + height <= view.y || y >= view.y + view.height) {
            y += height;
            continue;
        }
        if (line.separator) {
            frame.canvas.fillRect({.x = view.x + sizes.menu_sep_inset,
                                   .y = y + sizes.menu_padding,
                                   .width = view.width - 2 * sizes.menu_sep_inset,
                                   .height = sizes.hairline},
                                  p.border);
            y += lineHeight(line, sizes);
            continue;
        }
        const Rect item{.x = view.x + sizes.menu_padding,
                        .y = y,
                        .width = view.width - 2 * sizes.menu_padding - bar,
                        .height = sizes.menu_item_height};
        y += item.height;
        const ElementId id{.kind = kind, .key = std::to_string(i)};
        if (line.enabled && (frame.pressed(id) || expanded == i)) {
            frame.canvas.fillRect(item, p.press, sizes.radius_md);
        } else if (line.enabled && panel.highlight == i) {
            frame.canvas.fillRect(item, p.hover, sizes.radius_md);
            if (panel.keyboard) frame.canvas.strokeRect(item, p.accent, sizes.focus_ring, sizes.radius_md);
        }

        const Color text = line.enabled ? p.text : p.faint;
        const Color quiet = line.enabled ? p.muted : p.faint;
        float start = item.x + sizes.menu_item_padding;
        if (marks) {
            if (line.mark == true) {
                parts::icon(frame, IconName::Check, {.x = start + sizes.icon_size / 2, .y = item.y + item.height / 2},
                            quiet);
            }
            start += sizes.icon_size + sizes.menu_item_gap;
        }
        float end = item.x + item.width - sizes.menu_item_padding;
        if (line.submenu) {
            parts::icon(frame, IconName::ChevronRight, {.x = end - sizes.icon_size / 2, .y = item.y + item.height / 2},
                        p.muted);
            end -= sizes.icon_size + sizes.menu_item_gap;
        }
        if (!line.key.empty()) {
            const Rect taken = parts::text(frame, line.key, frame.look.small_text, quiet,
                                           {.x = start, .y = item.y, .width = end - start, .height = item.height},
                                           parts::Align::End);
            end -= taken.width + sizes.menu_item_gap;
        }
        const Rect area{.x = start, .y = item.y, .width = end - start, .height = item.height};
        parts::text(frame, line.label, frame.look.body, text, area);
        // A name of a folder can be longer than the menu is wide.
        const bool cut =
                frame.text.get(line.label, frame.look.body, {.kind = TextLimit::Kind::Ellipsis, .width = area.width})
                        .elided();
        frame.add({.id = id,
                   .rect = item,
                   .role = Role::MenuItem,
                   .name = line.label,
                   .enabled = line.enabled,
                   .selected = line.mark == true,
                   .tooltip = cut ? line.label : std::string()});
    }
    frame.popClip();
    parts::scrollBars(frame, scroll);
}

bool stepPanel(Panel& panel, Key key) {
    if (key != Key::Up && key != Key::Down && key != Key::Home && key != Key::End) return false;
    const bool forward = key == Key::Down || key == Key::Home;
    const size_t count = panel.lines.size();
    // Home and End start before the first line and after the last one, as Down and Up without a highlight do.
    std::optional<size_t> at = key == Key::Home || key == Key::End ? std::nullopt : panel.highlight;
    panel.keyboard = true;
    panel.reveal = true;
    for (size_t i = 0; i < count; ++i) {
        if (!at) {
            at = forward ? 0 : count - 1;
        } else {
            at = (*at + (forward ? 1 : count - 1)) % count;
        }
        if (panel.lines[*at].enabled && !panel.lines[*at].separator) {
            panel.highlight = at;
            return true;
        }
    }
    panel.highlight.reset();
    return true;
}

}  // namespace dwso
