#include "ui/look.h"

#include <algorithm>

namespace dwso {

Look makeLook(const Gui& gui, bool system_dark) {
    const ThemeChoice theme = gui.themeChoice();
    Look look;
    look.dark = theme == ThemeChoice::System ? system_dark : theme == ThemeChoice::Dark;
    look.palette = look.dark ? tokens::kDark : tokens::kLight;
    look.sizes = gui.densityChoice() == Density::Compact ? tokens::kCompact : tokens::kComfortable;

    // The tokens are for text of text_md. A larger font adds the difference to the heights that hold a line. The menus
    // have room to spare, so they grow only above the default font size.
    tokens::Sizes& sizes = look.sizes;
    const auto font = static_cast<float>(gui.fontSize());
    const float grown = font - sizes.text_md;
    const float menu_grown = grown - std::clamp(grown, 0.0F, static_cast<float>(Gui{}.font_size) - sizes.text_md);
    for (float* height : {&sizes.toolbar_height, &sizes.icon_btn_size, &sizes.control_height, &sizes.row_height,
                          &sizes.header_height, &sizes.summary_height, &sizes.status_bar_height, &sizes.tab_height,
                          &sizes.dialog_control_height, &sizes.dialog_button_height}) {
        *height += grown;
    }
    for (float* height : {&sizes.menu_bar_height, &sizes.menu_bar_item_height, &sizes.menu_item_height}) {
        *height += menu_grown;
    }
    const auto log_font = static_cast<float>(gui.logFontSize());
    sizes.log_row_height += log_font - sizes.text_md;

    look.body = {.size = font};
    look.small_text = {.size = sizes.text_sm + grown};
    look.strong = {.size = font, .strong = true};
    look.title = {.size = sizes.text_lg + grown, .strong = true};
    look.log = {.font = FontRole::Log, .size = log_font};
    return look;
}

}  // namespace dwso
