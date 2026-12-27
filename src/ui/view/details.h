#ifndef DWSO_UI_VIEW_DETAILS_H_
#define DWSO_UI_VIEW_DETAILS_H_

#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/scroll.h"
#include "ui/view_state.h"

namespace dwso {

// What is known of the focused download, under the title of the pane. It scrolls when its rows are taller than the
// pane.
void drawDetails(Frame& frame, const Rect& area, ViewState& state);
// A click on an element of the pane.
void onDetails(const ElementId& id, ViewState& state);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_DETAILS_H_
