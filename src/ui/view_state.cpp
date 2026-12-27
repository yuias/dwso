#include "ui/view_state.h"

#include <algorithm>

#include "base/lowercase.h"

namespace dwso {

void ViewState::showFolder(const std::string& id) {
    if (history || folder != id) selection.reset();
    history = false;
    folder = id;
}

void ViewState::showHistory() {
    if (!history) selection.reset();
    history = true;
}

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

const FocusedTask* shownTask(const Snapshot& snapshot, const ViewState& state) {
    if (!snapshot.focused || state.selection.focus() != snapshot.focused->task.id) return nullptr;
    return &*snapshot.focused;
}

}  // namespace dwso
