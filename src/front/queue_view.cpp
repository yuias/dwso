#include "front/queue_view.h"

#include <algorithm>

#include "base/lowercase.h"

namespace dwso {

void QueueView::showFolder(const std::string& id) {
    if (history || folder != id) selection.reset();
    history = false;
    folder = id;
}

void QueueView::showHistory() {
    if (!history) selection.reset();
    history = true;
}

std::vector<const Row*> shownRows(const Snapshot& snapshot, const QueueView& view) {
    const std::vector<Row>* rows = nullptr;
    if (view.history) {
        rows = &snapshot.history;
    } else {
        const auto folder = std::ranges::find(snapshot.folders, view.folder, &FolderEntry::id);
        if (folder != snapshot.folders.end()) rows = &folder->rows;
    }
    std::vector<const Row*> shown;
    if (rows == nullptr) return shown;

    const std::string search = view.history ? toLowercase(view.search) : std::string();
    shown.reserve(rows->size());
    for (const Row& row : *rows) {
        if (search.empty() || toLowercase(row.name).contains(search)) shown.push_back(&row);
    }
    return shown;
}

std::vector<Uuid> shownIds(const Snapshot& snapshot, const QueueView& view) {
    const std::vector<const Row*> rows = shownRows(snapshot, view);
    std::vector<Uuid> ids;
    ids.reserve(rows.size());
    for (const Row* row : rows) ids.push_back(row->id);
    return ids;
}

const FocusedTask* shownTask(const Snapshot& snapshot, const QueueView& view) {
    if (!snapshot.focused || view.selection.focus() != snapshot.focused->task.id) return nullptr;
    return &*snapshot.focused;
}

std::optional<std::string> followFolders(QueueView& view, const Snapshot& snapshot) {
    const std::vector<FolderEntry>& folders = snapshot.folders;
    if (folders.empty() || std::ranges::find(folders, view.folder, &FolderEntry::id) != folders.end()) {
        return std::nullopt;
    }
    const auto preferred = std::ranges::find_if(folders, &FolderEntry::is_default);
    const std::string& next = preferred == folders.end() ? folders.front().id : preferred->id;
    // History stays; only what is added from outside goes elsewhere.
    if (view.history) {
        view.folder = next;
    } else {
        view.showFolder(next);
    }
    return next;
}

}  // namespace dwso
