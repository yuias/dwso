#ifndef DWSO_SESSION_SNAPSHOT_BUILDER_H_
#define DWSO_SESSION_SNAPSHOT_BUILDER_H_

#include <cstddef>
#include <memory>
#include <optional>

#include "base/time.h"
#include "base/uuid.h"
#include "contract/snapshot.h"
#include "contract/translator.h"
#include "engine/downloads.h"

// The snapshot of the downloads as they are.

namespace dwso {

// What a snapshot holds that the downloads do not know.
struct SnapshotInput {
    std::optional<Uuid> focus{};  // the download whose record and log are wanted
    size_t undo_batches = 0;
    std::shared_ptr<const Translator> translator{};
    Timestamp now{};  // for the elapsed time of the running downloads
};

// What the builds have cost so far. A copy of a record includes its log, so only the focused one is copied.
struct BuildCounts {
    size_t builds = 0;
    size_t task_copies = 0;
};

// Used on the engine thread.
Snapshot buildSnapshot(const Downloads& downloads, const SnapshotInput& input, BuildCounts& counts);

}  // namespace dwso

#endif  // DWSO_SESSION_SNAPSHOT_BUILDER_H_
