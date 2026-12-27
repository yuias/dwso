#ifndef DWSO_UI_PARTS_H_
#define DWSO_UI_PARTS_H_

#include <optional>
#include <string>
#include <string_view>

#include "model/task.h"
#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/look.h"
#include "ui/look_icons.h"
#include "ui/text_layout.h"

// What several regions of the window share. Each draws with the look of the frame and registers what can be used.

namespace dwso {

class TextField;

namespace parts {

enum class Align { Start, Center, End };

// An icon in its square of icon_size around a point.
void icon(Frame& frame, IconName name, Point centre, const Color& color);
// One line in the middle of the height of the area, cut with an ellipsis where it is wider. Gives what it takes.
Rect text(Frame& frame, std::string_view shown, const TextStyle& style, const Color& color, const Rect& area,
          Align align = Align::Start);
// text() whose whole text is the tooltip when it was cut.
Rect tippedText(Frame& frame, ElementId id, std::string_view shown, const TextStyle& style, const Color& color,
                const Rect& area, Align align = Align::Start);

// The name is also the tooltip.
void iconButton(Frame& frame, ElementId id, const Rect& rect, IconName name_of_icon, std::string_view name,
                bool enabled = true);
// A button that holds text is this wide unless it is told otherwise.
float textButtonWidth(Frame& frame, std::string_view label);
// A primary button has the accent fill.
void textButton(Frame& frame, ElementId id, const Rect& rect, std::string_view label, bool primary = false,
                bool enabled = true, std::string tooltip = {});
// The box is in the middle of the rectangle. It has no text; the name is what its row calls it.
void checkBox(Frame& frame, ElementId id, const Rect& rect, bool checked, std::string_view name, bool enabled = true);
// Places a field, draws it and registers it. Its style is set by whoever makes the look.
void field(Frame& frame, ElementId id, const Rect& rect, TextField& text_field, std::string_view name,
           std::string tooltip = {});

// The box of a choice with its value; a click opens its list, which lies beside it while `open` is true. A `muted`
// value is one that is taken from elsewhere.
void select(Frame& frame, ElementId id, const Rect& rect, std::string_view value, std::string_view name, bool open,
            bool enabled = true, bool invalid = false, bool muted = false);
// A tab of a tab bar is this wide; `marked` says that it holds a value that was refused.
float tabWidth(Frame& frame, std::string_view label, bool marked);
// Only the selected tab is a stop of Tab.
void tab(Frame& frame, ElementId id, const Rect& rect, std::string_view label, bool selected, bool marked);
// A message in a box of the width, which is this high.
float noteHeight(Frame& frame, float width, std::string_view text);
// An error has a fill and an icon that say so.
void note(Frame& frame, const Rect& rect, std::string_view text, bool error);

// The share of a download that is done, from 0 to 1; only the track without one.
void progressBar(Frame& frame, const Rect& rect, std::optional<float> share, bool on_selected);
// The bars of the axes on which the content of the area does not fit. After the content, which they lie over.
void scrollBars(Frame& frame, const ScrollArea& area);
// The fill of a row of the tree or the list: selected with a bar at its start, else pressed or hovered.
void rowBackground(Frame& frame, const Rect& rect, const ElementId& id, bool selected);

// Each status has its own shape, so that colour is not the only cue.
IconName statusIcon(DownloadStatus status);
Color statusColor(const Look& look, DownloadStatus status);

// The ring of a part that has the keyboard focus, inside it.
void focusRing(Frame& frame, const Rect& rect);
// The outline of a drop target, inside it. The dashes tell it from the ring of the focus.
void dropOutline(Frame& frame, const Rect& rect);

// The title of a pane, with a line under it that takes the last row of the rectangle.
void paneTitle(Frame& frame, const Rect& rect, std::string_view title);
// paneTitle with a button at the end that closes the pane.
void closablePaneTitle(Frame& frame, const Rect& rect, std::string_view title, ElementId close,
                       std::string_view close_name);
// A splitter on a line of one unit, which is wider to the pointer than the line. So it is made after its neighbours.
void splitter(Frame& frame, ElementId id, const Rect& line, std::string_view name);

}  // namespace parts
}  // namespace dwso

#endif  // DWSO_UI_PARTS_H_
