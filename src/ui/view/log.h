#ifndef DWSO_UI_VIEW_LOG_H_
#define DWSO_UI_VIEW_LOG_H_

#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/scroll.h"
#include "ui/view_state.h"

namespace dwso {

// The log of the focused download, one row for each line. Only the visible lines are laid out.
void drawLog(Frame& frame, const Rect& area, ViewState& state);
// A click on an element of the pane.
void onLog(const ElementId& id, ViewState& state);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_LOG_H_
