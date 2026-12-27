#include "ui/look.h"

#include <catch2/catch_test_macros.hpp>

namespace dwso {
namespace {

// The sizes that hold a line of text.
struct Heights {
    float menu_bar, menu_bar_item, menu_item;
    float toolbar, icon_button, control, row, header, summary, status_bar, tab, dialog_control, dialog_button;
    float log_row;

    bool operator==(const Heights&) const = default;
};

Heights heightsOf(const tokens::Sizes& s) {
    return {s.menu_bar_height,      s.menu_bar_item_height, s.menu_item_height, s.toolbar_height,
            s.icon_btn_size,        s.control_height,       s.row_height,       s.header_height,
            s.summary_height,       s.status_bar_height,    s.tab_height,       s.dialog_control_height,
            s.dialog_button_height, s.log_row_height};
}

Gui guiWith(uint32_t font_size, const char* density) {
    Gui gui;
    gui.font_size = font_size;
    gui.density = density;
    return gui;
}

TEST_CASE("For text of 12 the heights are those of the tokens") {
    CHECK(heightsOf(makeLook(guiWith(12, "comfortable"), true).sizes) ==
          Heights{40, 28, 32, 48, 36, 28, 30, 32, 36, 32, 36, 32, 32, 18});
    CHECK(heightsOf(makeLook(guiWith(12, "compact"), true).sizes) ==
          Heights{40, 28, 32, 36, 28, 24, 22, 24, 24, 24, 28, 28, 28, 18});
}

TEST_CASE("The heights that hold a line grow with the font, those of the menus only above 13") {
    CHECK(heightsOf(makeLook(guiWith(14, "comfortable"), true).sizes) ==
          Heights{41, 29, 33, 50, 38, 30, 32, 34, 38, 34, 38, 34, 34, 18});
    CHECK(heightsOf(makeLook(guiWith(14, "compact"), true).sizes) ==
          Heights{41, 29, 33, 38, 30, 26, 24, 26, 26, 26, 30, 30, 30, 18});
}

TEST_CASE("Widths, paddings and the lower pane do not grow with the font") {
    const tokens::Sizes sizes = makeLook(guiWith(14, "compact"), true).sizes;
    CHECK(sizes.tree_width == 200);
    CHECK(sizes.lower_height == 200);
    CHECK(sizes.pane_padding == 6);
    CHECK(sizes.menu_width == 288);
    CHECK(sizes.col_downloaded == 88);
    CHECK(sizes.settings_height == 620);
}

TEST_CASE("The rows of the log grow with the log font alone") {
    Gui gui = guiWith(13, "comfortable");
    gui.log_font_size = 14;
    const Look look = makeLook(gui, true);
    CHECK(look.sizes.log_row_height == 20);
    CHECK(look.sizes.row_height == 31);
    CHECK(look.log == TextStyle{.font = FontRole::Log, .size = 14});
}

TEST_CASE("The styles of the interface follow the font size") {
    const Look look = makeLook(guiWith(14, "comfortable"), true);
    CHECK(look.body == TextStyle{.size = 14});
    CHECK(look.small_text == TextStyle{.size = 13});
    CHECK(look.strong == TextStyle{.size = 14, .strong = true});
    CHECK(look.title == TextStyle{.size = 16, .strong = true});
}

TEST_CASE("A theme of the settings counts before that of Windows") {
    Gui gui;
    gui.theme = "light";
    const Look light = makeLook(gui, true);
    CHECK_FALSE(light.dark);
    CHECK(light.palette.surface == tokens::kLight.surface);

    gui.theme = "system";
    CHECK(makeLook(gui, true).palette.surface == tokens::kDark.surface);
    CHECK(makeLook(gui, false).palette.surface == tokens::kLight.surface);
}

}  // namespace
}  // namespace dwso
