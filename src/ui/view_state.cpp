#include "ui/view_state.h"

#include <algorithm>

#include "base/lowercase.h"

namespace dwso {

std::vector<const Row*> shownRows(const Snapshot& snapshot, const ViewState& state) {
    const std::vector<Row>* rows = nullptr;
    if (state.history) {
        rows = &snapshot.history;
    } else {
        const auto folder = std::ranges::find(snapshot.folders, state.folder, &FolderEntry::id);
        if (folder != snapshot.folders.end()) rows = &folder->rows;
    }
    std::vector<const Row*> shown;
    if (rows == nullptr) return shown;

    const std::string search = state.history ? toLowercase(state.search.text()) : std::string();
    shown.reserve(rows->size());
    for (const Row& row : *rows) {
        if (search.empty() || toLowercase(row.name).contains(search)) shown.push_back(&row);
    }
    return shown;
}

}  // namespace dwso
