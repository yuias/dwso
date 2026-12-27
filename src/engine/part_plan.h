#ifndef DWSO_ENGINE_PART_PLAN_H_
#define DWSO_ENGINE_PART_PLAN_H_

#include <cstdint>
#include <optional>
#include <string>

#include "engine/response.h"
#include "model/task.h"

// Whether a partial file is continued, which is the question of whether bytes may be appended to it.

namespace dwso {

enum class PartAction {
    New,      // the task has no file: a name has to be chosen
    Restart,  // the file of the task is emptied
    Continue  // the rest is asked for
};

struct PartPlan {
    PartAction action = PartAction::New;
    uint64_t offset = 0;                                 // of Continue
    std::optional<std::string> if_range = std::nullopt;  // of Continue
    bool changed = false;                                // the resource is not the one of the file
};

// Before the GET. `head` is null when the answer to HEAD cannot be used. `file_size` is that of the file of the task,
// and is empty when there is none.
PartPlan planPart(const DownloadTask& task, const ServerInfo* head, std::optional<uint64_t> file_size);

enum class BodyAction { Append, Rewrite, Refuse };

// What is done with the body of the answer to a GET. `offset` is that of the request: 0 for one without `Range`.
BodyAction bodyAction(long status, const std::optional<ContentRange>& range, uint64_t offset);

}  // namespace dwso

#endif  // DWSO_ENGINE_PART_PLAN_H_
