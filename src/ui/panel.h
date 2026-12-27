#ifndef DWSO_UI_PANEL_H_
#define DWSO_UI_PANEL_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ui/event.h"
#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/look_tokens.h"
#include "ui/scroll.h"

// The floating list of lines that a menu and its submenu are.

namespace dwso {

struct PanelLine {
    std::string label{};
    std::string key{};           // the shortcut, at the end of the line
    std::optional<bool> mark{};  // a slot for a check mark, checked or not
    bool enabled = true;
    bool separator = false;
    bool submenu = false;  // opens another panel beside this one
};

struct Panel {
    std::vector<PanelLine> lines{};
    std::optional<size_t> highlight{};  // the line that a key would run
    bool keyboard = false;              // the highlight comes from a key, so it shows a ring
    bool reveal = false;                // the next frame scrolls to the highlight
    ScrollState scroll{};
};

// The height of a panel with room for all of its lines.
float panelHeight(std::span<const PanelLine> lines, const tokens::Sizes& sizes);
// Each line that is no separator is an element {kind, "<index>"}. The lines scroll where the rectangle is lower than
// panelHeight. `expanded` is the line whose submenu is open.
void drawPanel(Frame& frame, const Rect& rect, Panel& panel, std::string_view kind,
               std::optional<size_t> expanded = {});
// Up, Down, Home and End move the highlight, past what is off. False for another key.
bool stepPanel(Panel& panel, Key key);

}  // namespace dwso

#endif  // DWSO_UI_PANEL_H_
