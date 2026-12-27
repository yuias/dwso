#ifndef DWSO_FRONT_QUEUE_VIEW_H_
#define DWSO_FRONT_QUEUE_VIEW_H_

#include <optional>
#include <string>
#include <vector>

#include "base/uuid.h"
#include "contract/notice.h"
#include "contract/snapshot.h"
#include "front/selection.h"

// What a front end shows of the queue.

namespace dwso {

struct QueueView {
    bool history = false;
    // The folder that is shown, and in History the one that was shown before, which is where links that come from
    // outside the list go.
    std::string folder{};
    std::string search{};  // of History
    Selection selection{};
    std::optional<Notice> notice{};
    // Edit was asked for this row before the snapshot had its values. The dialog opens with the one that has them,
    // unless a key, a press or another focus comes first.
    std::optional<Uuid> edit_when_ready{};

    // Shows a folder or History. The selection belongs to one list, so another one starts without.
    void showFolder(const std::string& id);
    void showHistory();
};

// The rows of the list that is shown: those of the folder, or those of History whose name has the searched text in it,
// without regard to case. Valid as long as the snapshot.
std::vector<const Row*> shownRows(const Snapshot& snapshot, const QueueView& view);
// The ids of those rows, in their order.
std::vector<Uuid> shownIds(const Snapshot& snapshot, const QueueView& view);

// The download whose details and log are shown: the focused one of the snapshot, as long as it is also the focus of the
// list. The snapshot follows a change of the focus a little later, and meanwhile the old one must not be shown.
const FocusedTask* shownTask(const Snapshot& snapshot, const QueueView& view);

// The folder that was shown is gone, or none was chosen yet: shows the default one. Gives it when it is another one,
// which the core is to be told.
std::optional<std::string> followFolders(QueueView& view, const Snapshot& snapshot);

}  // namespace dwso

#endif  // DWSO_FRONT_QUEUE_VIEW_H_
