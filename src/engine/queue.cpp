#include "engine/queue.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/uuid.h"
#include "model/task.h"

namespace dwso {

Queue::Queue(std::vector<DownloadTask> tasks) {
    for (DownloadTask& task : tasks) add(std::move(task));
}

void Queue::add(DownloadTask task) {
    thread_.check();
    std::vector<DownloadTask>& tasks = folders_[task.folder_id];
    tasks.push_back(std::move(task));
}

DownloadTask* Queue::find(Uuid id) {
    thread_.check();
    const auto place = placeOf(id);
    return place ? &*place->at : nullptr;
}

const DownloadTask* Queue::find(Uuid id) const {
    thread_.check();
    for (const auto& [folder, tasks] : folders_) {
        const auto at = std::ranges::find(tasks, id, &DownloadTask::id);
        if (at != tasks.end()) return &*at;
    }
    return nullptr;
}

std::optional<DownloadTask> Queue::take(Uuid id) {
    thread_.check();
    const auto place = placeOf(id);
    if (!place) return std::nullopt;
    DownloadTask task = std::move(*place->at);
    place->tasks->erase(place->at);
    return task;
}

bool Queue::containsUrl(std::string_view folder_id, std::string_view url) const {
    thread_.check();
    const auto folder = folders_.find(folder_id);
    return folder != folders_.end() && std::ranges::contains(folder->second, url, &DownloadTask::url);
}

bool Queue::moveToTop(Uuid id) {
    thread_.check();
    const auto place = placeOf(id);
    if (!place) return false;
    std::rotate(place->tasks->begin(), place->at, std::next(place->at));
    return true;
}

bool Queue::moveToBottom(Uuid id) {
    thread_.check();
    const auto place = placeOf(id);
    if (!place) return false;
    std::rotate(place->at, std::next(place->at), place->tasks->end());
    return true;
}

bool Queue::moveBefore(Uuid id, Uuid before) {
    thread_.check();
    const auto place = placeOf(id);
    if (!place || id == before) return false;
    const auto target = std::ranges::find(*place->tasks, before, &DownloadTask::id);
    if (target == place->tasks->end()) return false;
    if (place->at < target) {
        std::rotate(place->at, std::next(place->at), target);
    } else {
        std::rotate(target, place->at, std::next(place->at));
    }
    return true;
}

std::vector<Uuid> Queue::order(std::string_view folder_id) const {
    thread_.check();
    std::vector<Uuid> ids;
    if (const auto folder = folders_.find(folder_id); folder != folders_.end()) {
        std::ranges::transform(folder->second, std::back_inserter(ids), &DownloadTask::id);
    }
    return ids;
}

std::vector<DownloadTask> Queue::all() const {
    thread_.check();
    std::vector<DownloadTask> all;
    for (const auto& [folder, tasks] : folders_) all.insert(all.end(), tasks.begin(), tasks.end());
    return all;
}

void Queue::visit(const std::function<void(const DownloadTask&)>& visit) const {
    thread_.check();
    for (const auto& [folder, tasks] : folders_) std::ranges::for_each(tasks, visit);
}

std::optional<Queue::Place> Queue::placeOf(Uuid id) {
    for (auto& [folder, tasks] : folders_) {
        const auto at = std::ranges::find(tasks, id, &DownloadTask::id);
        if (at != tasks.end()) return Place{.tasks = &tasks, .at = at};
    }
    return std::nullopt;
}

bool History::add(DownloadTask task) {
    thread_.check();
    if (std::ranges::contains(items_, task.id, &DownloadTask::id)) return false;
    items_.push_back(std::move(task));
    if (items_.size() > kCapacity) {
        items_.erase(items_.begin(), items_.end() - static_cast<std::ptrdiff_t>(kCapacity));
    }
    return true;
}

void History::addCompleted(DownloadTask task) {
    thread_.check();
    if (add(std::move(task))) ++completed_;
}

std::optional<DownloadTask> History::take(Uuid id) {
    thread_.check();
    const auto at = std::ranges::find(items_, id, &DownloadTask::id);
    if (at == items_.end()) return std::nullopt;
    DownloadTask task = std::move(*at);
    items_.erase(at);
    return task;
}

const DownloadTask* History::find(Uuid id) const {
    thread_.check();
    const auto at = std::ranges::find(items_, id, &DownloadTask::id);
    return at == items_.end() ? nullptr : &*at;
}

std::span<const DownloadTask> History::all() const {
    thread_.check();
    return items_;
}

size_t History::completedCount() const {
    thread_.check();
    return completed_;
}

void History::clear() {
    thread_.check();
    items_.clear();
}

}  // namespace dwso
