#ifndef DWSO_CONTRACT_SNAPSHOT_H_
#define DWSO_CONTRACT_SNAPSHOT_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/uuid.h"
#include "contract/translator.h"
#include "model/config.h"
#include "model/task.h"

// A copy of everything that a front end draws, taken from the engine in one go, so that drawing never asks the engine.

namespace dwso {

// One download in a list.
struct Row {
    Uuid id{};
    std::string url{};
    std::string name{};
    DownloadStatus status = DownloadStatus::Pending;  // of the engine; see shownStatus()
    bool waiting = false;                             // Downloading without a start time: it has no slot yet
    bool in_flight = false;  // has a run, also between two attempts, where the status is Paused
    std::optional<uint64_t> size{};
    uint64_t downloaded = 0;
    std::optional<double> speed{};        // bytes per second
    std::optional<uint64_t> remaining{};  // seconds
    std::optional<uint64_t> elapsed{};    // seconds
    uint32_t retries = 0;                 // made, which for a failed download is one less than its failed attempts

    // A download that waits for a slot is Downloading for the engine, but the number of running downloads must not
    // look larger than the limit.
    DownloadStatus shownStatus() const;

    bool operator==(const Row&) const = default;
};

// A folder of the tree with its downloads in queue order.
struct FolderEntry {
    std::string id{};
    std::string name{};
    std::string save_path{};
    bool is_default = false;
    std::vector<Row> rows{};

    bool operator==(const FolderEntry&) const = default;
};

struct FocusedTask {
    DownloadTask task{};
    std::string directory{};  // where its file is, or will be

    bool operator==(const FocusedTask&) const = default;
};

struct Snapshot {
    std::vector<FolderEntry> folders{};  // by name, then key
    std::vector<Row> history{};
    uint32_t limit = 0;   // of downloads at the same time
    bool active = false;  // some download has live work
    size_t undo_batches = 0;
    bool skip_preview = false;
    std::optional<FocusedTask> focused{};  // the only one with its log
    Gui gui{};
    std::map<std::string, std::vector<std::string>> keybindings{};  // as config.toml has them
    std::shared_ptr<const Translator> translator{};                 // compared by pointer

    bool operator==(const Snapshot&) const = default;
};

}  // namespace dwso

#endif  // DWSO_CONTRACT_SNAPSHOT_H_
