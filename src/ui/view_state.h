#ifndef DWSO_UI_VIEW_STATE_H_
#define DWSO_UI_VIEW_STATE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "base/uuid.h"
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

    bool operator==(const Columns&) const = default;
};

// Where the log of one download is scrolled to.
struct LogPlace {
    ScrollState scroll{};
    bool follows = true;  // its end, until it is scrolled up
    // Of the last frame: where it was, where its end was, and the height that the lines had.
    float drawn_y = 0;
    float drawn_end = 0;
    float drawn_height = 0;
};

// A limit that was sent and that no snapshot has shown yet.
struct SentLimit {
    uint32_t value = 0;
    uint32_t from = 0;  // the limit of the snapshot when it was sent
};

// What the window remembers between frames.
struct ViewState {
    explicit ViewState(FieldHost& host) : search(host), limit_box(host) {}

    bool history = false;
    // The folder that is shown, and in History the one that was shown before, which is where links that come from
    // outside the list go.
    std::string folder{};
    Panes panes{};
    ScrollState tree_scroll{};
    TextField search;     // of History
    TextField limit_box;  // of the toolbar, with the number of simultaneous downloads
    std::optional<SentLimit> sent_limit{};
    Selection selection{};
    Columns columns{};
    std::array<float, kColumnCount> column_widths{};     // of the last frame
    std::map<std::string, ScrollState> folder_scroll{};  // of the list, by folder
    ScrollState history_scroll{};
    ScrollState details_scroll{};
    std::map<Uuid, LogPlace> log_places{};
    size_t page_rows = 1;       // how many rows the list showed, for the page keys
    bool reveal_focus = false;  // the list is to scroll to the focused row, after a key moved it
    bool reveal_node = false;   // the tree is to scroll to what is shown, after a key moved it
    std::optional<Notice> notice{};
    std::optional<DropTarget> drop{};
    // Edit was asked for this row before the snapshot had its values. The dialog opens with the one that has them,
    // unless a key, a press or another focus comes first.
    std::optional<Uuid> edit_when_ready{};

    // Shows a folder or History. The selection belongs to one list, so another one starts without.
    void showFolder(const std::string& id);
    void showHistory();
};

// The rows of the list that is shown: those of the folder, or those of History whose name has the searched text in it,
// without regard to case. Valid as long as the snapshot.
std::vector<const Row*> shownRows(const Snapshot& snapshot, const ViewState& state);

// The download whose details and log are shown: the focused one of the snapshot, as long as it is also the focus of the
// list. The snapshot follows a change of the focus a little later, and meanwhile the old one must not be shown.
const FocusedTask* shownTask(const Snapshot& snapshot, const ViewState& state);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_STATE_H_
