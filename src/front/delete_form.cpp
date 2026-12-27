#include "front/delete_form.h"

#include <algorithm>
#include <iterator>
#include <set>

namespace dwso {

std::vector<Uuid> stillQueued(std::span<const Uuid> ids, const Snapshot& snapshot) {
    const std::set<Uuid> wanted(ids.begin(), ids.end());
    std::set<Uuid> found;
    for (const FolderEntry& folder : snapshot.folders) {
        for (const Row& row : folder.rows) {
            if (wanted.contains(row.id)) found.insert(row.id);
        }
    }
    std::vector<Uuid> left;
    std::ranges::copy_if(ids, std::back_inserter(left), [&found](const Uuid& id) { return found.contains(id); });
    return left;
}

std::vector<DeleteEntry> deleteEntries(const QueueView& view, const Snapshot& snapshot) {
    std::vector<DeleteEntry> entries;
    for (const Row* row : shownRows(snapshot, view)) {
        if (!view.selection.contains(row->id)) continue;
        entries.push_back({.id = row->id, .name = row->name, .status = row->shownStatus()});
    }
    return entries;
}

std::vector<DeleteEntry> presentEntries(std::span<const DeleteEntry> entries, const Snapshot& snapshot) {
    std::vector<Uuid> ids;
    ids.reserve(entries.size());
    for (const DeleteEntry& entry : entries) ids.push_back(entry.id);
    const std::vector<Uuid> queued = stillQueued(ids, snapshot);
    std::vector<DeleteEntry> left;
    // The ids keep their order, so one pass finds their entries.
    auto next = queued.begin();
    for (const DeleteEntry& entry : entries) {
        if (next == queued.end() || entry.id != *next) continue;
        left.push_back(entry);
        ++next;
    }
    return left;
}

}  // namespace dwso
