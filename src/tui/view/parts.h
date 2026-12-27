#ifndef DWSO_TUI_VIEW_PARTS_H_
#define DWSO_TUI_VIEW_PARTS_H_

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>
#include <string>
#include <string_view>
#include <variant>

#include "base/uuid.h"

// What the views of the terminal interface share. Each view gives an element of exactly the size of its area: every
// line of it is made of texts that were cut and padded to their columns, so that FTXUI never cuts a character in half.

namespace dwso {

enum class Pane { Tree, List, Details };

// A part of the screen, in columns and lines from 0.
struct Area {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

// What a place of a frame stands for. It has ids, so that a click means the same when the lists have changed.
namespace hit {
struct OfPane {
    Pane pane{};
};
struct OfRow {
    Uuid id{};
};
struct OfFolder {
    std::string id{};
};
struct OfHistory {};
struct Undo {};
struct Help {};
}  // namespace hit

using Target = std::variant<hit::OfPane, hit::OfRow, hit::OfFolder, hit::OfHistory, hit::Undo, hit::Help>;

struct Hit {
    ftxui::Box box{};
    Target what{};
};

// The box of an area that is not empty.
ftxui::Box boxOf(const Area& area);

// A text of the data as one line: line breaks and tabs become blanks.
std::string oneLine(std::string_view text);
// The text cut to `columns`, with blanks up to them.
std::string padded(std::string_view text, int columns);
// The same with the blanks before it.
std::string rightAligned(std::string_view text, int columns);
// An element of exactly `columns` columns.
ftxui::Element cell(std::string_view text, int columns);

// The first row that is seen, moved from `top` as little as it takes to have `cursor` among the `seen` rows.
int scrolledTo(int top, int cursor, int seen);
// The last column of the line `line` of a text of `total` lines of which `seen` are seen from `top` on. It shows the
// thumb that tells where that is, when not all are seen.
ftxui::Element thumb(int line, int top, int seen, int total);

// A pane of the size of the area: the line of its title, then the lines, which are as wide as the area, then blank
// ones.
ftxui::Element paneOf(std::string_view title, bool keys, ftxui::Elements lines, const Area& area);

}  // namespace dwso

#endif  // DWSO_TUI_VIEW_PARTS_H_
