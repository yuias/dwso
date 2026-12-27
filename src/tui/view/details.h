#ifndef DWSO_TUI_VIEW_DETAILS_H_
#define DWSO_TUI_VIEW_DETAILS_H_

#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <optional>

#include "base/uuid.h"
#include "contract/snapshot.h"
#include "contract/translator.h"
#include "tui/view/parts.h"

namespace dwso {

// Where the text of the details is. The place is a line of the facts or of one entry of the log, so that entries that
// arrive do not move a text that shows older ones, and only the entries that are seen are wrapped.
struct DetailsScroll {
    std::optional<Uuid> task{};     // whose text this is the place of
    std::optional<size_t> entry{};  // in the log of the task, when the first line that is seen is of the log
    int line = 0;                   // the first line that is seen, of the facts or of that entry
    // What the next frame, which knows how the text is wrapped, does to the place: to the end first, then by lines.
    bool to_end = false;
    int move = 0;
};

// The facts of the download and then its log, the newest entry first. `shown` can be nothing. `laid_out` counts the
// entries of the log that were wrapped.
ftxui::Element detailsView(const Translator& translator, const FocusedTask* shown, DetailsScroll& scroll, bool keys,
                           const Area& area, size_t& laid_out);

}  // namespace dwso

#endif  // DWSO_TUI_VIEW_DETAILS_H_
