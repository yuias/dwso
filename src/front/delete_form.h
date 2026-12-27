#ifndef DWSO_FRONT_DELETE_FORM_H_
#define DWSO_FRONT_DELETE_FORM_H_

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "base/uuid.h"
#include "contract/snapshot.h"
#include "front/queue_view.h"
#include "model/task.h"

// The rules of the question before a delete of the selected downloads.

namespace dwso {

// A download as the list of the question shows it.
struct DeleteEntry {
    Uuid id{};
    std::string name{};
    DownloadStatus status = DownloadStatus::Pending;
};

// At most this many names are listed; the rest is counted.
inline constexpr size_t kNamesShown = 8;

// Those of the ids that a folder still has, in their order.
std::vector<Uuid> stillQueued(std::span<const Uuid> ids, const Snapshot& snapshot);

// The selected downloads of the list that is shown, in its order, which the question is about from then on.
std::vector<DeleteEntry> deleteEntries(const QueueView& view, const Snapshot& snapshot);
// Those of the entries that a folder still has.
std::vector<DeleteEntry> presentEntries(std::span<const DeleteEntry> entries, const Snapshot& snapshot);

}  // namespace dwso

#endif  // DWSO_FRONT_DELETE_FORM_H_
