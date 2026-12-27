#ifndef DWSO_TUI_VIEW_LIST_H_
#define DWSO_TUI_VIEW_LIST_H_

#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <optional>
#include <span>
#include <vector>

#include "contract/snapshot.h"
#include "front/queue_view.h"
#include "tui/line_edit.h"
#include "tui/view/parts.h"

namespace dwso {

// The downloads of what is shown from the row `top` on; `rows` are all of them. `laid_out` counts those that were
// drawn. In History the title has the searched text; `search` is the field while it is typed, whose caret `caret` gets.
ftxui::Element listView(const Snapshot& snapshot, const QueueView& view, std::span<const Row* const> rows, bool keys,
                        int top, const Area& area, std::vector<Hit>& hits, size_t& laid_out, LineEdit* search,
                        std::optional<Caret>& caret);

}  // namespace dwso

#endif  // DWSO_TUI_VIEW_LIST_H_
