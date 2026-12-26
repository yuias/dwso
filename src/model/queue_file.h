#ifndef DWSO_MODEL_QUEUE_FILE_H_
#define DWSO_MODEL_QUEUE_FILE_H_

#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "model/task.h"

namespace dwso {

// The text of queue.json, `{"version":1,"tasks":[...]}`. `source` names the text in error messages. Anything that does
// not fit, also one unknown status, is an error for the whole text, so that no task is dropped at the next save.
std::expected<std::vector<DownloadTask>, Error> decodeQueue(std::string_view text, std::string_view source);
std::string encodeQueue(std::span<const DownloadTask> tasks);

// queue.json of one config directory. Used by one owner; not thread-safe.
class QueueFile {
public:
    explicit QueueFile(std::filesystem::path path) : path_(std::move(path)) {}

    // A missing file gives no tasks.
    std::expected<std::vector<DownloadTask>, Error> load();
    // Creates a missing directory. Refuses after a failed load until a load succeeds, so that a file which could not
    // be read is not overwritten.
    std::expected<void, Error> save(std::span<const DownloadTask> tasks);

private:
    std::filesystem::path path_;
    bool load_failed_ = false;
};

}  // namespace dwso

#endif  // DWSO_MODEL_QUEUE_FILE_H_
