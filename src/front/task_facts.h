#ifndef DWSO_FRONT_TASK_FACTS_H_
#define DWSO_FRONT_TASK_FACTS_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "contract/snapshot.h"
#include "model/task.h"

// What a front end says about a download, and about what runs.

namespace dwso {

struct TaskError {
    std::string text{};  // the title, if there is one, and what follows it
    size_t title = 0;    // bytes of the title at the start of the text
};
// Nothing for a download without an error.
std::optional<TaskError> errorOf(const DownloadTask& task);

// The headers of a task. Every text of a header comes from here, so that a secret value is in none.
struct ShownHeaders {
    std::string referrer{};  // empty: that of the policy
    // The other headers, by name without regard to case, each with what may be shown of its value.
    std::vector<std::pair<std::string, std::string>> others{};
};
ShownHeaders headersOf(const DownloadTask& task);

// The id of the word for the status of a download.
std::string_view statusTextId(const DownloadTask& task);
// The same for a status alone, such as Row::shownStatus() gives.
std::string_view statusTextId(DownloadStatus status);

// The downloads that download now; one that waits for a slot does not.
struct Running {
    size_t count = 0;
    double speed = 0;  // bytes per second, of all of them
};
Running running(const Snapshot& snapshot);

}  // namespace dwso

#endif  // DWSO_FRONT_TASK_FACTS_H_
