#ifndef DWSO_ENGINE_SLOTS_H_
#define DWSO_ENGINE_SLOTS_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "base/thread_check.h"
#include "base/time.h"
#include "base/uuid.h"
#include "model/config.h"

// The line that decides which download may run.
//
// Every started download enters one line, whatever its folder. A slot goes to the earliest waiting download that fits
// the limits: the count of the application, that of its folder, and the number of folders that run at the same time.
// One that does not fit is passed over, so that a full folder never holds back the others.

namespace dwso {

struct Limits {
    uint32_t total = 3;
    uint32_t per_folder = 3;  // of a folder that `folders` does not name
    std::map<std::string, uint32_t> folders{};
    std::optional<uint32_t> max_folders = std::nullopt;  // folders that run at the same time
};

Limits limitsOf(const Config& config);

class Slots {
public:
    // A limit of 0 would keep every download waiting for ever, so it counts as 1.
    explicit Slots(Limits limits);

    // Puts the download behind those that were created before it or at the same time. Among the waiting downloads of
    // the folder, `folder_order`, the order of its queue, decides who goes first. Returns the downloads that got a
    // slot, which need not include this one.
    std::vector<Uuid> enter(Uuid id, const std::string& folder, Timestamp created_at,
                            std::span<const Uuid> folder_order);
    // Takes a download out of the line, or gives its slot back. Returns the downloads that got a slot.
    std::vector<Uuid> leave(Uuid id);
    // Returns the downloads that got a slot. A lowered limit stops nothing.
    std::vector<Uuid> setLimits(Limits limits);
    // Puts the waiting downloads of the folder in this order, in the places that the folder has in the line. Those that
    // the order does not name go last.
    void reorder(const std::string& folder, std::span<const Uuid> folder_order);

    bool waits(Uuid id) const;
    const Limits& limits() const;

private:
    struct Waiter {
        Uuid id;
        std::string folder;
        Timestamp created_at;  // of the place: it stays when the downloads of the folder are reordered
    };

    bool fits(const std::string& folder) const;
    std::vector<Uuid> dispatch();

    Limits limits_;
    std::vector<Waiter> waiting_;                 // in the order in which the slots are given
    std::map<Uuid, std::string> running_;         // the folder of each download that has a slot
    std::map<std::string, uint32_t> running_in_;  // a folder without any has no entry
    ThreadCheck thread_;
};

struct LineEntry {
    std::string folder;
    Uuid id;
    Timestamp created_at;
};

// The order in which these downloads, given with those of each folder in the order of its queue, would stand in the
// line: by the time of creation across folders, and within a folder by its queue. A batch start enters them in this
// order, so that the first folder does not take every free slot.
std::vector<Uuid> lineOrder(std::span<const LineEntry> tasks);

}  // namespace dwso

#endif  // DWSO_ENGINE_SLOTS_H_
