#include "ui/layout.h"

#include <algorithm>
#include <cmath>

namespace dwso {
namespace {

// How many rows of the list stay visible at any size, and how many the lower area keeps under its title.
constexpr float kListMinRows = 5;
constexpr float kLowerMinRows = 2;

// Where the room is too small for the least, the least wins.
float between(float value, float least, float most) { return std::clamp(value, least, std::max(most, least)); }

}  // namespace

Regions regions(const Rect& window, const Panes& panes, const tokens::Sizes& sizes) {
    const float line = sizes.hairline;
    const float right = window.x + window.width;

    Regions out;
    out.menu_bar = {.x = window.x, .y = window.y, .width = window.width, .height = sizes.menu_bar_height};
    out.toolbar = {.x = window.x,
                   .y = window.y + sizes.menu_bar_height,
                   .width = window.width,
                   .height = sizes.toolbar_height};
    out.status_bar = {.x = window.x,
                      .y = window.y + window.height - sizes.status_bar_height,
                      .width = window.width,
                      .height = sizes.status_bar_height};
    const float top = out.toolbar.y + out.toolbar.height;
    const float bottom = out.status_bar.y;

    // The column beside the tree keeps room for two panes and the line between them. The list keeps its name column
    // and scrolls sideways, so it needs no more.
    const float main_min = 2 * kLowerPaneMinWidth + line;
    const float tree_width = between(std::round(panes.tree_width.value_or(sizes.tree_width)), kTreeMinWidth,
                                     window.width - line - main_min);
    out.tree = {.x = window.x, .y = top, .width = tree_width, .height = bottom - top};
    out.tree_splitter = {.x = window.x + tree_width, .y = top, .width = line, .height = bottom - top};
    const float left = out.tree_splitter.x + line;

    out.summary = {.x = left, .y = top, .width = right - left, .height = sizes.summary_height};
    const float below_summary = top + sizes.summary_height;
    out.list = {.x = left, .y = below_summary, .width = right - left, .height = bottom - below_summary};
    if (!panes.details && !panes.log) return out;

    const float list_min = sizes.header_height + kListMinRows * sizes.row_height;
    const float lower_min = sizes.header_height + kLowerMinRows * sizes.row_height;
    const float height = between(std::round(panes.lower_height.value_or(sizes.lower_height)), lower_min,
                                 bottom - below_summary - line - list_min);
    const Rect lower{.x = left, .y = bottom - height, .width = right - left, .height = height};
    out.lower = lower;
    out.lower_splitter = Rect{.x = left, .y = lower.y - line, .width = lower.width, .height = line};
    out.list.height = lower.y - line - below_summary;

    if (panes.details && panes.log) {
        const float room = lower.width - line;
        const float details_width =
                between(std::round(room * panes.details_share), kLowerPaneMinWidth, room - kLowerPaneMinWidth);
        const float split = lower.x + details_width;
        out.details = Rect{.x = lower.x, .y = lower.y, .width = details_width, .height = height};
        out.details_splitter = Rect{.x = split, .y = lower.y, .width = line, .height = height};
        out.log = Rect{.x = split + line, .y = lower.y, .width = right - split - line, .height = height};
    } else if (panes.details) {
        out.details = lower;
    } else {
        out.log = lower;
    }
    return out;
}

}  // namespace dwso
