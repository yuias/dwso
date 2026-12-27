#ifndef DWSO_SESSION_QUEUE_OPERATIONS_H_
#define DWSO_SESSION_QUEUE_OPERATIONS_H_

#include <asio/awaitable.hpp>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "base/thread_check.h"
#include "base/uuid.h"
#include "contract/intent.h"
#include "contract/notice.h"
#include "engine/downloads.h"
#include "model/task.h"
#include "session/stop_flag.h"
#include "session/url_source.h"

// What the user does to the downloads, with the deletes that can be undone. Each operation saves the queue when it has
// changed it and gives the one notice of the action, if it has one. A save that failed comes before anything else,
// because the change is not on disk then.

namespace dwso {

// Used on the engine thread, one operation at a time. After the flag is set, an operation that resumes throws Stopped.
class QueueOperations {
public:
    static constexpr size_t kMaxUndoBatches = 10;
    using Result = asio::awaitable<std::optional<Notice>>;

    // `downloads` and `stopped` outlive the object and its coroutines.
    QueueOperations(Downloads& downloads, const StopFlag& stopped, std::function<void(LogLevel, std::string)> log)
        : downloads_(downloads), stopped_(stopped), log_(std::move(log)) {}
    QueueOperations(const QueueOperations&) = delete;
    QueueOperations& operator=(const QueueOperations&) = delete;

    // Adds URLs to the folder with this key. A referrer is that of each of them.
    Result add(FoundUrls found, std::string folder, std::string referrer = {});
    // Moves the targets to the folder with this key, one after the other.
    Result changeFolder(std::vector<Uuid> targets, std::string folder);
    // Changes what is given, for each target the referrer, the save path and the name in this order. The first refusal
    // ends the changes of a target, which is counted once.
    Result edit(intent::EditItems items);
    // Pauses the targets when `reference`, the focused row, has a run; else starts them.
    Result toggle(std::optional<Uuid> reference, std::vector<Uuid> targets);
    Result retry(std::vector<Uuid> targets);
    Result deleteTasks(std::vector<Uuid> targets);
    Result deleteFolderTasks(std::string folder);

    struct FolderRemoval {
        bool removed = false;
        std::optional<Notice> notice{};
    };
    // Deletes the downloads of the folder as one batch of the undo, and takes the folder out of the configuration. The
    // folder stays when one of them is busy.
    asio::awaitable<FolderRemoval> deleteFolder(std::string folder);
    // Puts back the downloads of the last delete, each in front of the one that it stood in front of.
    Result undoDelete();
    // Moves the targets within their folders, which keep their order among themselves.
    Result reorder(std::vector<Uuid> targets, ReorderTo to);
    Result resumeAll();
    Result pauseAll();
    Result startFolder(std::string folder);
    Result stopFolder(std::string folder);
    Result setMaxConcurrent(uint32_t limit);
    void clearHistory();

    size_t undoBatches() const;

private:
    struct Deleted {
        DownloadTask task{};
        std::optional<Uuid> before{};  // the next one of its folder that stayed
    };

    struct Removal {
        std::vector<Deleted> deleted{};
        size_t busy = 0;
    };

    // Starts those of the targets that have one of the statuses.
    asio::awaitable<BatchCounts> startEach(std::vector<Uuid> targets, std::vector<DownloadStatus> statuses);
    // Deletes the targets as one batch of the undo.
    Result deleteBatch(std::vector<Uuid> targets);
    // Takes the targets out of the queue and puts them into History.
    asio::awaitable<Removal> removeEach(std::vector<Uuid> targets);
    // Makes a batch of the undo of what was deleted, if anything was.
    void keep(std::vector<Deleted> batch);
    std::vector<Uuid> idsOf(const std::string& folder) const;
    // Saves, and gives the notice unless the save failed.
    Result saved(std::optional<Notice> notice);

    Downloads& downloads_;
    const StopFlag& stopped_;
    const std::function<void(LogLevel, std::string)> log_;
    std::deque<std::vector<Deleted>> undo_{};  // newest last
    ThreadCheck thread_;
};

}  // namespace dwso

#endif  // DWSO_SESSION_QUEUE_OPERATIONS_H_
