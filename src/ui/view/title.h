#ifndef DWSO_UI_VIEW_TITLE_H_
#define DWSO_UI_VIEW_TITLE_H_

#include <span>

#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/look_tokens.h"
#include "ui/screen.h"

namespace dwso {

// The icon at one end of the title bar and the buttons of the window at the other. The items are those of the menu bar,
// one for each width of a label, from the icon on.
TitleZones titleZonesOf(const Rect& bar, const tokens::Sizes& sizes, std::span<const float> labels = {});

// The pointer never reaches the elements of a frame on these parts: the shell tells Windows what they are, and passes
// back what the pointer does there.
void drawTitle(Frame& frame, const TitleZones& zones, const ShellState& shell);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_TITLE_H_
