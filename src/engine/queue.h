#ifndef DWSO_ENGINE_QUEUE_H_
#define DWSO_ENGINE_QUEUE_H_

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/thread_check.h"
#include "base/uuid.h"
#include "model/task.h"

// The records that the engine holds: those of queue.json, folder by folder, and the finished ones of the session.
//
// Both belong to one thread. A pointer to a record is good until the next call that adds, takes or moves one.

namespace dwso {

class Queue {
public:
    Queue() = default;
    // The order of the records of one folder is kept.
    explicit Queue(std::vector<DownloadTask> tasks);

    // Behind the others of its folder, `task.folder_id`.
    void add(DownloadTask task);
    DownloadTask* find(Uuid id);
    const DownloadTask* find(Uuid id) const;
    std::optional<DownloadTask> take(Uuid id);
    // Whether the folder has a record with this text as its URL.
    bool containsUrl(std::string_view folder_id, std::string_view url) const;

    // These change the place of a record within its folder. False when there is no such record.
    bool moveToTop(Uuid id);
    bool moveToBottom(Uuid id);
    // False, with nothing moved, also when the two are one record or are in different folders.
    bool moveBefore(Uuid id, Uuid before);

    // The ids of the folder in the order of its queue.
    std::vector<Uuid> order(std::string_view folder_id) const;
    // Folders by key, queue order within: the order of queue.json.
    std::vector<DownloadTask> all() const;
    // Every record in the order of all(), without a copy. `visit` changes no record of the queue.
    void visit(const std::function<void(const DownloadTask&)>& visit) const;

private:
    struct Place {
        std::vector<DownloadTask>* tasks;
        std::vector<DownloadTask>::iterator at;
    };

    std::optional<Place> placeOf(Uuid id);

    // A folder can be empty here.
    std::map<std::string, std::vector<DownloadTask>, std::less<>> folders_;
    ThreadCheck thread_;
};

// Kept in memory only. At most kCapacity records, the oldest go first, one for each id.
class History {
public:
    static constexpr size_t kCapacity = 1000;

    // False when a record of this id is there.
    bool add(DownloadTask task);
    // Like add, and counts the download as completed.
    void addCompleted(DownloadTask task);
    std::optional<DownloadTask> take(Uuid id);
    const DownloadTask* find(Uuid id) const;
    std::span<const DownloadTask> all() const;
    // The completed downloads of the session, also those that are no longer held.
    size_t completedCount() const;
    void clear();

private:
    std::vector<DownloadTask> items_;  // oldest first
    size_t completed_ = 0;
    ThreadCheck thread_;
};

}  // namespace dwso

#endif  // DWSO_ENGINE_QUEUE_H_
