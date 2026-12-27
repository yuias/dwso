#ifndef DWSO_ENGINE_ATTEMPT_H_
#define DWSO_ENGINE_ATTEMPT_H_

#include <asio/awaitable.hpp>
#include <filesystem>

#include "base/thread_check.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/requests.h"
#include "engine/worker_thread.h"

// One attempt of a download: the HEAD, the file, the GET.
//
// A file is written, emptied or deleted only while its record says that the task created it (`filename_settled`) and no
// other record has its name.

namespace dwso {

// Used on the engine thread.
class DownloadAttempts final : public Attempts {
public:
    // Both outlive this object and its coroutines. `files` is the thread on which files are created and deleted.
    DownloadAttempts(Requests& requests, WorkerThread& files) : requests_(requests), files_(files) {}

    asio::awaitable<AttemptResult> run(Uuid id, TaskAccess& access) override;

private:
    // Everything up to the answer of the GET. `directory` is where the file of this attempt is.
    asio::awaitable<AttemptResult> transfer(Uuid id, TaskAccess& access, const std::filesystem::path& directory);
    // After an attempt that did not complete: records the size of the file, and removes a file that stayed empty.
    asio::awaitable<void> leaveFile(Uuid id, TaskAccess& access, const std::filesystem::path& directory);

    Requests& requests_;
    WorkerThread& files_;
    ThreadCheck thread_;
};

}  // namespace dwso

#endif  // DWSO_ENGINE_ATTEMPT_H_
