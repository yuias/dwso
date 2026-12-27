#include "ui/view/title.h"

#include <cstddef>

#include "ui/look_icons.h"
#include "ui/parts.h"

namespace dwso {
namespace {

Point centreOf(const Rect& rect) { return {.x = rect.x + rect.width / 2, .y = rect.y + rect.height / 2}; }

}  // namespace

TitleZones titleZonesOf(const Rect& bar, const tokens::Sizes& sizes, std::span<const float> labels) {
    TitleZones zones;
    zones.bar = bar;
    // The picture is above that of the first button of the toolbar.
    zones.icon = {.x = bar.x + sizes.bar_padding, .y = bar.y, .width = sizes.icon_btn_size, .height = bar.height};
    const float width = sizes.caption_button_width;
    for (size_t i = 0; i < zones.buttons.size(); ++i) {
        const auto from_right = static_cast<float>(zones.buttons.size() - i);
        zones.buttons[i] = {
                .x = bar.x + bar.width - from_right * width, .y = bar.y, .width = width, .height = bar.height};
    }
    float x = zones.icon.x + zones.icon.width + sizes.bar_gap;
    for (const float label : labels) {
        const Rect item{.x = x,
                        .y = bar.y + (bar.height - sizes.menu_bar_item_height) / 2,
                        .width = label + 2 * sizes.menu_bar_item_padding,
                        .height = sizes.menu_bar_item_height};
        zones.items.push_back(item);
        x += item.width + sizes.bar_gap;
    }
    return zones;
}

void drawTitle(Frame& frame, const TitleZones& zones, const ShellState& shell) {
    const tokens::Palette& p = frame.look.palette;
    frame.canvas.fillRect(zones.bar, p.chrome);
    parts::icon(frame, IconName::Downloading, centreOf(zones.icon), shell.active ? p.accent : p.faint);

    for (const CaptionButton button : {CaptionButton::Minimise, CaptionButton::Maximise, CaptionButton::Close}) {
        const Rect& rect = zones.buttons[static_cast<size_t>(button)];
        const bool hovered = shell.hovered == button;
        const bool close = button == CaptionButton::Close;
        Color tint = shell.active || hovered ? p.text : p.faint;
        if (hovered && close) {
            frame.canvas.fillRect(rect, p.caption_close);
            tint = p.on_caption_close;
        }
        if (shell.pressed == button) {
            frame.canvas.fillRect(rect, p.press);
        } else if (hovered && !close) {
            frame.canvas.fillRect(rect, p.hover);
        }
        IconName icon = IconName::Minimise;
        if (button == CaptionButton::Maximise) icon = shell.maximised ? IconName::Restore : IconName::Maximise;
        if (close) icon = IconName::CloseWindow;
        parts::icon(frame, icon, centreOf(rect), tint);
    }
}

}  // namespace dwso
