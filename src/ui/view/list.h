#ifndef DWSO_UI_VIEW_LIST_H_
#define DWSO_UI_VIEW_LIST_H_

#include <array>
#include <cstddef>
#include <vector>

#include "base/uuid.h"
#include "contract/snapshot.h"
#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/look_tokens.h"
#include "ui/scroll.h"
#include "ui/view_state.h"

namespace dwso {

// The name column keeps this much, and the list scrolls sideways where the others do not leave it more.
inline constexpr float kNameMinWidth = 160;
// No other column is dragged narrower than this, the narrowest column of the compact density.
inline constexpr float kColumnMinWidth = 56;

// The widths of the columns, the name first, for a list that is `available` wide. Their sum is more than that only
// where the list scrolls sideways.
std::array<float, kColumnCount> columnWidths(const Columns& columns, float available, const tokens::Sizes& sizes);
// Gives a column the width that its edge was dragged to.
void dragColumn(ViewState& state, size_t column, float width);

// The ids of the rows that are shown, in their order.
std::vector<Uuid> shownIds(const Snapshot& snapshot, const ViewState& state);

// The header and the rows of the shown folder or of History. Only the visible rows are laid out.
void drawList(Frame& frame, const Rect& area, ViewState& state);
// A click of the left button on an element of the list, with the keys that were held.
void onList(const ElementId& id, ViewState& state, const Snapshot& snapshot, bool shift, bool ctrl);
// A click of the right button.
void onListRight(const ElementId& id, ViewState& state, const Snapshot& snapshot);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_LIST_H_
