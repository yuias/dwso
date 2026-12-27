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
#include "front/queue_view.h"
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
struct ViewState : QueueView {
    explicit ViewState(FieldHost& host) : search_box(host), limit_box(host) {}

    Panes panes{};
    ScrollState tree_scroll{};
    TextField search_box;  // of History; its text is copied into `search`
    TextField limit_box;   // of the toolbar, with the number of simultaneous downloads
    std::optional<SentLimit> sent_limit{};
    Columns columns{};
    std::array<float, kColumnCount> column_widths{};     // of the last frame
    std::map<std::string, ScrollState> folder_scroll{};  // of the list, by folder
    ScrollState history_scroll{};
    ScrollState details_scroll{};
    std::map<Uuid, LogPlace> log_places{};
    size_t page_rows = 1;       // how many rows the list showed, for the page keys
    bool reveal_focus = false;  // the list is to scroll to the focused row, after a key moved it
    bool reveal_node = false;   // the tree is to scroll to what is shown, after a key moved it
    std::optional<DropTarget> drop{};
};

}  // namespace dwso

#endif  // DWSO_UI_VIEW_STATE_H_
