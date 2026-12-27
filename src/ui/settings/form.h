#ifndef DWSO_UI_SETTINGS_FORM_H_
#define DWSO_UI_SETTINGS_FORM_H_

#include <span>
#include <string>
#include <string_view>

#include "ui/frame.h"
#include "ui/geometry.h"

// The rows of a tab of the settings: a label column of one width, a control column, and the message of a refused value
// under its control.

namespace dwso::form {

struct Label {
    std::string text{};
    bool restart = false;  // has the mark of a change that counts after a restart
};

// The width of the column that holds the widest label and its mark, at least that of the mock.
float labelColumn(Frame& frame, std::span<const Label> labels);

// The height of a row whose control column is this wide; `message` is empty where nothing was refused.
float rowHeight(Frame& frame, float control_width, std::string_view message);

// Draws the label and the message of a row, and gives the room of its control. `key` tells the mark of this row from
// the others, and `restart_tooltip` says what the mark means.
Rect row(Frame& frame, const Rect& area, float label_width, const Label& label, std::string_view message,
         std::string_view key, std::string_view restart_tooltip);

}  // namespace dwso::form

#endif  // DWSO_UI_SETTINGS_FORM_H_
