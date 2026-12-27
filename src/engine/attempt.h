#ifndef DWSO_ENGINE_ATTEMPT_H_
#define DWSO_ENGINE_ATTEMPT_H_

#include <asio/awaitable.hpp>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "base/thread_check.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/hooks.h"
#include "engine/requests.h"
#include "engine/worker_thread.h"
#include "model/messages.h"

// One attempt of a download: the HEAD, the file, the GET.
//
// A file is written, emptied or deleted only while its record says that the task created it (`filename_settled`) and no
// other record has its name. A record whose file a script has renamed or moved says so no longer.

namespace dwso {

// Used on the engine thread.
class DownloadAttempts final : public Attempts {
public:
    // All outlive this object and its coroutines. `files` is the thread on which files are created, renamed and
    // deleted. `hooks` is null when no scripts run.
    DownloadAttempts(Requests& requests, WorkerThread& files, Hooks* hooks = nullptr)
        : requests_(requests), files_(files), hooks_(hooks) {}

    asio::awaitable<AttemptResult> run(Uuid id, TaskAccess& access) override;

private:
    // Everything up to the complete file. `directory` is where the file of this attempt is.
    asio::awaitable<AttemptResult> transfer(Uuid id, TaskAccess& access, const std::filesystem::path& directory);
    // After a HEAD that asked for a login: asks the scripts for one and repeats the HEAD with it. `head` and `headers`
    // are then those of the second one, which the GET uses too; the record does not get the login. Nothing when the
    // download goes on, else the result of the attempt.
    asio::awaitable<std::optional<AttemptResult>> logIn(Uuid id, TaskAccess& access, const std::string& url,
                                                        std::vector<Header>& headers, RequestResult& head);
    // Tells the scripts of the complete file, and renames and moves it as they ask.
    asio::awaitable<void> completed(Uuid id, TaskAccess& access, const std::string& url,
                                    const std::filesystem::path& directory, uint64_t size);
    // After an attempt that did not complete: records the size of the file, and removes a file that stayed empty.
    asio::awaitable<void> leaveFile(Uuid id, TaskAccess& access, const std::filesystem::path& directory);

    Requests& requests_;
    WorkerThread& files_;
    Hooks* const hooks_;
    ThreadCheck thread_;
};

}  // namespace dwso

#endif  // DWSO_ENGINE_ATTEMPT_H_
