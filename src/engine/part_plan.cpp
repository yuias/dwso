#include "engine/part_plan.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "engine/response.h"
#include "model/naming.h"
#include "model/task.h"

namespace dwso {

PartPlan planPart(const DownloadTask& task, const ServerInfo* head, std::optional<uint64_t> file_size) {
    // A name that sanitizing changes comes from a queue.json that was edited by hand. It is not opened.
    if (!task.filename_settled || sanitizeFilename(task.filename) != task.filename || !file_size) return {};
    const PartPlan restart{.action = PartAction::Restart};
    if (*file_size == 0 || (head && !head->resume_supported)) return restart;

    bool compared = false;
    if (head) {
        bool differs = false;
        // A value that one side leaves out is not a change: the stored ones come from a GET, and some servers send
        // fewer headers for a HEAD.
        const auto compare = [&](const auto& stored, const auto& current) {
            if (!stored || !current) return;
            compared = true;
            differs = differs || *stored != *current;
        };
        if (task.etag && head->etag) {
            compare(task.etag, head->etag);
        } else {
            compare(task.size, head->size);
            compare(task.last_modified, head->last_modified);
        }
        if (differs) return {.action = PartAction::Restart, .changed = true};
    }

    // A weak etag never matches an If-Range, and an empty value asks for nothing.
    std::optional<std::string> if_range;
    if (task.etag && !task.etag->empty() && !task.etag->starts_with("W/")) {
        if_range = task.etag;
    } else if (task.last_modified && !task.last_modified->empty()) {
        if_range = task.last_modified;
    }
    if (!compared && !if_range) return restart;
    return {.action = PartAction::Continue, .offset = *file_size, .if_range = std::move(if_range)};
}

BodyAction bodyAction(long status, const std::optional<ContentRange>& range, uint64_t offset) {
    if (offset == 0) return status >= 200 && status < 300 && status != 206 ? BodyAction::Rewrite : BodyAction::Refuse;
    // The answer is the whole file.
    if (status == 200) return BodyAction::Rewrite;
    if (status != 206 || !range || range->first != offset) return BodyAction::Refuse;
    // The part has to reach the end of the resource.
    if (range->total && (*range->total <= range->last || *range->total - range->last > 1)) return BodyAction::Refuse;
    return BodyAction::Append;
}

}  // namespace dwso
