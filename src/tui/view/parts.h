#ifndef DWSO_TUI_VIEW_PARTS_H_
#define DWSO_TUI_VIEW_PARTS_H_

#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "base/uuid.h"

// What the views of the terminal interface share. Each view gives an element of exactly the size of its area: every
// line of it is made of texts that were cut and padded to their columns, so that FTXUI never cuts a character in half.

namespace dwso {

enum class Pane { Tree, List, Details };

// The cell at which the terminal is to show its cursor.
struct Caret {
    int x = 0;
    int y = 0;
};

// The place that is shown of a list.
struct Scroll {
    int top = 0;
    int seen = 0;  // the rows of the frame drawn last
    // The next frame moves the place so that the cursor is seen.
    bool reveal = false;
    // The cursor was among the rows of the frame drawn last. A place that was scrolled away from it stays when a
    // snapshot arrives.
    bool cursor_seen = false;

    // For a frame with `rows` rows of a list of `total`, of which `cursor` has the cursor, or none when negative.
    void settle(int rows, int total, int cursor);
};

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
struct OfSearch {};
// The screen around a card that lies over the panes, and the card where there is nothing to click.
struct Beside {};
struct OfCard {};
struct OfEntry {
    size_t index = 0;  // of a menu
};
struct OfChoice {
    std::string id{};  // of a folder of a picker
};
struct OfField {
    size_t index = 0;  // of a dialog
};
struct OfButton {
    size_t index = 0;  // of a dialog
};
}  // namespace hit

using Target = std::variant<hit::OfPane, hit::OfRow, hit::OfFolder, hit::OfHistory, hit::Undo, hit::Help, hit::OfSearch,
                            hit::Beside, hit::OfCard, hit::OfEntry, hit::OfChoice, hit::OfField, hit::OfButton>;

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

// A card is a box with a frame that lies over the panes: a menu, a picker, the Help or a dialog. It has a blank column
// on each side of its lines, and the one on the right shows the thumb.
inline constexpr int kCardFrame = 4;  // the columns of a card that are not its lines

// A card of this size in the middle of the room, or as much of the room as there is.
Area middleOf(const Area& room, int width, int height);
// Draws a card over what is at `area`: the title in its upper edge, the lines from `top` on, and below them `foot`,
// which always shows. The lines are `area.width - kCardFrame` columns wide. A card of fewer than 5 columns or 3 lines
// is not drawn.
void drawCard(ftxui::Screen& screen, const Area& area, std::string_view title, std::span<const ftxui::Element> lines,
              int top, std::span<const ftxui::Element> foot = {});
// The hits of a card and of the screen around it, below those of what is on the card.
void addCardHits(std::vector<Hit>& hits, const ftxui::Screen& screen, const Area& card);

}  // namespace dwso

#endif  // DWSO_TUI_VIEW_PARTS_H_
