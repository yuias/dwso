#ifndef DWSO_TUI_VIEW_STATUS_H_
#define DWSO_TUI_VIEW_STATUS_H_

#include <ftxui/dom/elements.hpp>
#include <string_view>
#include <vector>

#include "contract/snapshot.h"
#include "front/queue_view.h"
#include "tui/view/parts.h"

namespace dwso {

// The line at the bottom: the notice at the left, at the right what can be undone, what runs, and the key of Help.
ftxui::Element statusView(const Snapshot& snapshot, const QueueView& view, std::string_view help_key, const Area& area,
                          std::vector<Hit>& hits);

}  // namespace dwso

#endif  // DWSO_TUI_VIEW_STATUS_H_
