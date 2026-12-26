#include "model/queue_file.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "base/utf.h"
#include "model/json.h"
#include "model/task.h"

namespace dwso {

// Not an unnamed namespace: glaze finds the names of the members through a declaration that needs a type with linkage.
namespace wire {

constexpr uint32_t kQueueVersion = 1;

struct Queue {
    uint32_t version = 0;
    std::vector<DownloadTask> tasks{};
};

struct QueueToWrite {
    uint32_t version = kQueueVersion;
    std::span<const DownloadTask> tasks{};
};

}  // namespace wire

std::expected<std::vector<DownloadTask>, Error> decodeQueue(std::string_view text, std::string_view source) {
    auto queue = json::read<wire::Queue>(text, source);
    if (!queue) return std::unexpected(queue.error());
    if (queue->version != wire::kQueueVersion) {
        return std::unexpected(Error{std::format("{} has version {}; this build supports version {}", source,
                                                 queue->version, wire::kQueueVersion)});
    }
    return std::move(queue->tasks);
}

std::string encodeQueue(std::span<const DownloadTask> tasks) {
    // Writing to a string has no error to report here.
    return glz::write<json::kPretty>(wire::QueueToWrite{.tasks = tasks}).value();
}

std::expected<std::vector<DownloadTask>, Error> QueueFile::load() {
    load_failed_ = true;  // until the load has succeeded
    const auto content = readFile(path_);
    if (!content) {
        if (!content.error().not_found) return std::unexpected(Error{content.error().message});
        load_failed_ = false;
        return std::vector<DownloadTask>{};
    }
    auto tasks = decodeQueue(*content, pathText(path_));
    load_failed_ = !tasks.has_value();
    return tasks;
}

std::expected<void, Error> QueueFile::save(std::span<const DownloadTask> tasks) {
    if (load_failed_) {
        return std::unexpected(Error{
                std::format("{} failed to load; refusing to overwrite it, fix or remove it first", pathText(path_))});
    }
    const std::string text = encodeQueue(tasks);
    // A file with such a text could not be loaded again.
    if (!isUtf8(text)) {
        return std::unexpected(Error{std::format("write {}: a text of a task is not UTF-8", pathText(path_))});
    }
    std::error_code code;
    std::filesystem::create_directories(path_.parent_path(), code);
    if (code) return std::unexpected(Error{std::format("create config directory: {}", errorText(code))});
    return writeAtomic(path_, text);
}

}  // namespace dwso
