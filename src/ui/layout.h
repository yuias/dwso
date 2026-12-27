#ifndef DWSO_UI_LAYOUT_H_
#define DWSO_UI_LAYOUT_H_

#include <optional>

#include "ui/geometry.h"
#include "ui/look_tokens.h"

// Where the regions of the main window are, as window.css of the mock places them.

namespace dwso {

// The narrowest folder tree: its icon, a short name and a count of two digits still fit.
inline constexpr float kTreeMinWidth = 120;
// The narrowest pane of the lower area: a title, its close button and a few characters.
inline constexpr float kLowerPaneMinWidth = 160;

// What the user dragged, and which lower panes are shown.
struct Panes {
    std::optional<float> tree_width{};    // nothing: that of the density
    std::optional<float> lower_height{};  // nothing: that of the density
    float details_share = 0.5F;           // of the lower width, when both panes are shown
    bool details = true;
    bool log = true;

    bool operator==(const Panes&) const = default;
};

// A splitter is the line of one unit between its two neighbours.
struct Regions {
    Rect menu_bar{};  // the title bar of the window
    Rect toolbar{};
    Rect tree{};
    Rect tree_splitter{};
    Rect summary{};
    Rect list{};
    std::optional<Rect> lower_splitter{};  // above the lower area
    std::optional<Rect> lower{};           // nothing while both lower panes are hidden
    std::optional<Rect> details{};
    std::optional<Rect> details_splitter{};  // only while both panes are shown
    std::optional<Rect> log{};
    Rect status_bar{};
};

Regions regions(const Rect& window, const Panes& panes, const tokens::Sizes& sizes);

}  // namespace dwso

#endif  // DWSO_UI_LAYOUT_H_
