#ifndef DWSO_UI_VIEW_BARS_H_
#define DWSO_UI_VIEW_BARS_H_

#include "contract/snapshot.h"
#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/scroll.h"
#include "ui/screen.h"
#include "ui/view_state.h"

namespace dwso {

// The counts above the list, with the search field of History.
void drawSummary(Frame& frame, const Rect& area, ViewState& state);
// The bar at the bottom: the notice of the last action or the target of a drag, then Undo and the figures.
void drawStatus(Frame& frame, const Rect& area, ViewState& state);
// A click on an element of the status bar.
void onStatus(const ElementId& id, ViewState& state, const Snapshot& snapshot, WindowHost& host);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_BARS_H_
