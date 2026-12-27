#ifndef DWSO_UI_VIEW_TREE_H_
#define DWSO_UI_VIEW_TREE_H_

#include "contract/snapshot.h"
#include "front/selection.h"
#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/scroll.h"
#include "ui/screen.h"
#include "ui/view_state.h"

namespace dwso {

// The folder tree: a row for each folder, then History.
void drawTree(Frame& frame, const Rect& area, ViewState& state);
// A click on an element of the tree.
void onTree(const ElementId& id, ViewState& state, const Snapshot& snapshot, WindowHost& host);
// A key that moves in the tree: shows the folder or History that it moves to.
void stepTree(Step step, ViewState& state, const Snapshot& snapshot, WindowHost& host);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_TREE_H_
