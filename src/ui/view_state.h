#ifndef DWSO_UI_VIEW_STATE_H_
#define DWSO_UI_VIEW_STATE_H_

#include <optional>
#include <string>
#include <vector>

#include "contract/notice.h"
#include "contract/snapshot.h"
#include "ui/field_host.h"
#include "ui/layout.h"
#include "ui/scroll.h"
#include "ui/text_field.h"

namespace dwso {

// Where a drag from another program would drop.
struct DropTarget {
    std::string folder{};
    // The pointer is on the row of that folder. Otherwise the list is outlined, also in History.
    bool on_row = false;

    bool operator==(const DropTarget&) const = default;
};

// What the window remembers between frames.
struct ViewState {
    explicit ViewState(FieldHost& host) : search(host) {}

    bool history = false;
    // The folder that is shown, and in History the one that was shown before, which is where links that come from
    // outside the list go.
    std::string folder{};
    Panes panes{};
    ScrollState tree_scroll{};
    TextField search;  // of History
    std::optional<Notice> notice{};
    std::optional<DropTarget> drop{};
};

// The rows of the list that is shown: those of the folder, or those of History whose name has the searched text in it,
// without regard to case. Valid as long as the snapshot.
std::vector<const Row*> shownRows(const Snapshot& snapshot, const ViewState& state);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_STATE_H_
