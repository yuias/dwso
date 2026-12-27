#ifndef DWSO_UI_VIEW_STATE_H_
#define DWSO_UI_VIEW_STATE_H_

#include <array>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "contract/notice.h"
#include "contract/snapshot.h"
#include "ui/field_host.h"
#include "ui/layout.h"
#include "ui/scroll.h"
#include "ui/selection.h"
#include "ui/text_field.h"

namespace dwso {

// Where a drag from another program would drop.
struct DropTarget {
    std::string folder{};
    // The pointer is on the row of that folder. Otherwise the list is outlined, also in History.
    bool on_row = false;

    bool operator==(const DropTarget&) const = default;
};

// The columns of the list: Name, Size, Downloaded, Progress, Elapsed, Remaining, Speed and Retries.
inline constexpr size_t kColumnCount = 8;

// What the user dragged. A column that was not dragged has the width of the density, and the name takes what the others
// leave.
struct Columns {
    std::optional<float> name{};
    std::array<std::optional<float>, kColumnCount - 1> widths{};  // of those after the name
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
    Selection selection{};
    Columns columns{};
    std::array<float, kColumnCount> column_widths{};     // of the last frame
    std::map<std::string, ScrollState> folder_scroll{};  // of the list, by folder
    ScrollState history_scroll{};
    size_t page_rows = 1;       // how many rows the list showed, for the page keys
    bool reveal_focus = false;  // the list is to scroll to the focused row, after a key moved it
    std::optional<Notice> notice{};
    std::optional<DropTarget> drop{};

    // Shows a folder or History. The selection belongs to one list, so another one starts without.
    void showFolder(const std::string& id);
    void showHistory();
};

// The rows of the list that is shown: those of the folder, or those of History whose name has the searched text in it,
// without regard to case. Valid as long as the snapshot.
std::vector<const Row*> shownRows(const Snapshot& snapshot, const ViewState& state);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_STATE_H_
