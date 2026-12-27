#include "engine/slots.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <numeric>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/uuid.h"
#include "model/config.h"
#include "model/settings.h"

namespace dwso {
namespace {

Limits atLeastOne(Limits limits) {
    limits.total = std::max(limits.total, 1U);
    limits.per_folder = std::max(limits.per_folder, 1U);
    for (auto& [folder, limit] : limits.folders) limit = std::max(limit, 1U);
    if (limits.max_folders) limits.max_folders = std::max(*limits.max_folders, 1U);
    return limits;
}

}  // namespace

Limits limitsOf(const Config& config) {
    const Download& download = config.download;
    Limits limits{.total = download.max_concurrent,
                  .per_folder = download.max_concurrent_per_folder.value_or(download.max_concurrent),
                  .max_folders = download.parallel_folder_count};
    for (const auto& [id, folder] : config.folders) limits.folders.emplace(id, folderLimit(config, id));
    return limits;
}

Slots::Slots(Limits limits) : limits_(atLeastOne(std::move(limits))) {}

std::vector<Uuid> Slots::enter(Uuid id, const std::string& folder, Timestamp created_at,
                               std::span<const Uuid> folder_order) {
    thread_.check();
    const auto at = std::ranges::upper_bound(waiting_, created_at, {}, &Waiter::created_at);
    waiting_.insert(at, {.id = id, .folder = folder, .created_at = created_at});
    reorder(folder, folder_order);
    return dispatch();
}

std::vector<Uuid> Slots::leave(Uuid id) {
    thread_.check();
    // Nothing waits for the place of a waiting download: those behind it did not fit for other reasons.
    if (std::erase_if(waiting_, [&](const Waiter& waiter) { return waiter.id == id; }) > 0) return {};
    const auto running = running_.find(id);
    if (running == running_.end()) return {};
    const auto count = running_in_.find(running->second);
    if (--count->second == 0) running_in_.erase(count);
    running_.erase(running);
    return dispatch();
}

std::vector<Uuid> Slots::setLimits(Limits limits) {
    thread_.check();
    limits_ = atLeastOne(std::move(limits));
    return dispatch();
}

void Slots::reorder(const std::string& folder, std::span<const Uuid> folder_order) {
    thread_.check();
    std::vector<size_t> places;
    for (size_t i = 0; i < waiting_.size(); ++i) {
        if (waiting_[i].folder == folder) places.push_back(i);
    }
    std::map<Uuid, size_t> ranks;
    for (size_t i = 0; i < folder_order.size(); ++i) ranks.emplace(folder_order[i], i);
    const auto rankOf = [&](const Uuid& id) {
        const auto rank = ranks.find(id);
        return rank == ranks.end() ? folder_order.size() : rank->second;
    };

    std::vector<Uuid> ids;
    for (const size_t place : places) ids.push_back(waiting_[place].id);
    std::ranges::stable_sort(ids, {}, rankOf);
    for (size_t i = 0; i < places.size(); ++i) waiting_[places[i]].id = ids[i];
}

bool Slots::waits(Uuid id) const {
    thread_.check();
    return std::ranges::contains(waiting_, id, &Waiter::id);
}

const Limits& Slots::limits() const {
    thread_.check();
    return limits_;
}

bool Slots::fits(const std::string& folder) const {
    const auto counted = running_in_.find(folder);
    const uint32_t running = counted == running_in_.end() ? 0 : counted->second;
    const auto own = limits_.folders.find(folder);
    // Compared, never subtracted: after a limit was lowered, more can run than it allows.
    if (running >= (own == limits_.folders.end() ? limits_.per_folder : own->second)) return false;
    return running > 0 || !limits_.max_folders || running_in_.size() < *limits_.max_folders;
}

std::vector<Uuid> Slots::dispatch() {
    std::vector<Uuid> granted;
    // One pass is enough: a slot that is given only makes the limits tighter for those behind.
    for (size_t i = 0; i < waiting_.size() && running_.size() < limits_.total;) {
        const Waiter& waiter = waiting_[i];
        if (!fits(waiter.folder)) {
            ++i;
            continue;
        }
        ++running_in_[waiter.folder];
        running_.emplace(waiter.id, waiter.folder);
        granted.push_back(waiter.id);
        waiting_.erase(waiting_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    return granted;
}

std::vector<Uuid> lineOrder(std::span<const LineEntry> tasks) {
    std::map<std::string, std::deque<Uuid>> queues;
    for (const LineEntry& task : tasks) queues[task.folder].push_back(task.id);
    std::vector<size_t> places(tasks.size());
    std::iota(places.begin(), places.end(), size_t{0});
    // Stable: downloads that were created at the same moment keep the order they came in.
    std::ranges::stable_sort(places, {}, [&](size_t i) { return tasks[i].created_at; });

    std::vector<Uuid> order;
    for (const size_t i : places) {
        std::deque<Uuid>& queue = queues[tasks[i].folder];
        order.push_back(queue.front());
        queue.pop_front();
    }
    return order;
}

}  // namespace dwso
