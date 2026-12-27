#ifndef DWSO_TUI_VIEW_TREE_H_
#define DWSO_TUI_VIEW_TREE_H_

#include <ftxui/dom/elements.hpp>
#include <vector>

#include "contract/snapshot.h"
#include "front/queue_view.h"
#include "tui/view/parts.h"

namespace dwso {

// The folders and then History, each with the number of its downloads, from the row `top` on. The cursor is on what
// is shown.
ftxui::Element treeView(const Snapshot& snapshot, const QueueView& view, bool keys, int top, const Area& area,
                        std::vector<Hit>& hits);

}  // namespace dwso

#endif  // DWSO_TUI_VIEW_TREE_H_
