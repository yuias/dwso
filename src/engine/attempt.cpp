#include "engine/attempt.h"

#include <asio/awaitable.hpp>
#include <asio/this_coro.hpp>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "base/time.h"
#include "base/uuid.h"
#include "engine/download_file.h"
#include "engine/hooks.h"
#include "engine/http_thread.h"
#include "engine/part_plan.h"
#include "engine/response.h"
#include "model/messages.h"
#include "model/naming.h"
#include "model/settings.h"
#include "model/task.h"
#include "model/task_edit.h"
#include "script/events.h"

namespace dwso {
namespace {

// The file that the task has created, when it has one. A name that sanitizing changes comes from a queue.json that was
// edited by hand, and is not joined to the directory.
std::optional<std::filesystem::path> ownFile(const DownloadTask& task, const std::filesystem::path& directory) {
    if (!task.filename_settled || sanitizeFilename(task.filename) != task.filename) return std::nullopt;
    return directory / pathFromText(task.filename);
}

// The name for a new file. Each source passes sanitizeFilename, so that no name leaves
// the directory. `head` is empty when the answer to HEAD cannot be used.
std::string wantedName(DownloadTask& task, const ServerInfo& head, const RequestResult& asked) {
    if (task.user_filename) {
        std::string name = sanitizeFilename(*task.user_filename);
        addLog(task, LogLevel::Info, std::format("Filename chosen by user: {}", name), now());
        return name;
    }
    if (head.filename) {
        std::string name = sanitizeFilename(*head.filename);
        addLog(task, LogLevel::Info, std::format("Filename from server: {}", name), now());
        return name;
    }
    if (asked.redirected) {
        std::string_view segment = std::string_view(asked.url).substr(asked.url.rfind('/') + 1);
        segment = segment.substr(0, segment.find('?'));
        if (!segment.empty()) {
            std::string name = sanitizeFilename(segment);
            addLog(task, LogLevel::Info, std::format("Filename from redirect: {} -> {}", task.filename, name), now());
            return name;
        }
    }
    return sanitizeFilename(task.filename);
}

// A script that fails to rename or move leaves the download as completed as it was, so this is all that happens.
void reportScriptFailure(TaskAccess& access, Uuid id, LogLevel level, const std::string& message) {
    addLog(access.task(id), LogLevel::Warn, message, now());
    access.report(level, std::format("download {}: {}", id.text(), message));
}

// The record follows the file that a script has put elsewhere. That file is complete, and the task gives up its claim
// on it: an attempt that comes after a crash then takes a new file and does not write into this one.
void followFile(DownloadTask& task, const std::filesystem::path& file) {
    task.filename = pathText(file.filename());
    task.filename_settled = false;
}

// The record gets what describes the bytes that the file is about to hold.
void acceptBody(DownloadTask& task, const ServerInfo& answer, BodyAction action, uint64_t offset) {
    if (action == BodyAction::Rewrite) {
        task.size = answer.size;
        task.etag = answer.etag;
        task.last_modified = answer.last_modified;
        task.downloaded = 0;
        return;
    }
    // The validators stay those of the bytes that the file has already.
    task.downloaded = offset;
    const auto header = answer.headers.find("content-range");
    if (header == answer.headers.end()) return;
    if (const auto range = parseContentRange(header->second)) task.size = range->total.value_or(range->last + 1);
}

}  // namespace

asio::awaitable<AttemptResult> DownloadAttempts::run(Uuid id, TaskAccess& access) {
    thread_.check();
    // Computed once and before the first wait: a later change of the configuration makes the run forget the part.
    const std::filesystem::path directory = saveDirectory(access.config(), access.task(id));
    // A stop cancels this coroutine, which has to go on and leave the file in order.
    co_await asio::this_coro::throw_if_cancelled(false);
    // Windows ends a path at its first NUL, so every call would be for another path.
    if (pathText(directory).contains('\0')) {
        co_return AttemptResult{.error = "the path of the directory has a NUL character"};
    }
    // Only one download can have created a file, but a queue.json from elsewhere can have two with one name. This one
    // gives it up and takes a name of its own.
    if (DownloadTask& task = access.task(id);
        task.filename_settled && isReserved(access.reservedNames(id, directory), task.filename)) {
        addLog(task, LogLevel::Warn,
               std::format("Another download has the file {}; a new file is created", task.filename), now());
        forgetPart(task);
    }

    AttemptResult result = co_await transfer(id, access, directory);
    if (!result.complete) co_await leaveFile(id, access, directory);
    co_return result;
}

asio::awaitable<AttemptResult> DownloadAttempts::transfer(Uuid id, TaskAccess& access,
                                                          const std::filesystem::path& directory) {
    const std::string url = access.task(id).url;
    auto asked = requestHeaders(access.task(id), access.config());
    if (!asked) co_return AttemptResult{.error = asked.error().message};
    std::vector<Header> headers = std::move(*asked);

    // Always of the URL of the task, so that a redirect target that has expired since is not used again.
    RequestResult head = co_await requests_.head(url, headers);
    if (access.stopping(id)) co_return AttemptResult{};
    if (head.http.end != HttpEnd::Answered) co_return AttemptResult{.error = head.http.error};

    if (head.http.status == 401 || head.http.status == 407) {
        access.task(id).last_status_code = static_cast<uint16_t>(head.http.status);
        if (auto failed = co_await logIn(id, access, url, headers, head)) co_return std::move(*failed);
    }

    const long status = head.http.status;
    // A refused HEAD says nothing about the resource: its length and validators would be those of an error page.
    const bool usable = status >= 200 && status < 300;
    const ServerInfo info = usable ? readResponse(status, head.http.headers) : ServerInfo{};
    {
        DownloadTask& task = access.task(id);
        task.last_status_code = static_cast<uint16_t>(status);
        if (usable) task.resume_supported = info.resume_supported;
        const std::string size = info.size ? std::format("{} bytes", *info.size) : "unknown";
        addLog(task, LogLevel::Info, std::format("Server info: size={}, resume={}", size, info.resume_supported),
               now());
    }
    if (hooks_) {
        if (auto switches = scriptSwitches(access.config(), access.task(id).folder_id)) {
            // Also of a HEAD that was refused, whose length and validators are not used otherwise.
            ServerInfo answered = readResponse(status, head.http.headers);
            const auto answer = co_await hooks_->headersReceived({.url = url,
                                                                  .status = status,
                                                                  .headers = std::move(answered.headers),
                                                                  .content_length = answered.size,
                                                                  .etag = std::move(answered.etag),
                                                                  .last_modified = std::move(answered.last_modified),
                                                                  .content_type = std::move(answered.content_type)},
                                                                 std::move(*switches));
            if (!answer || access.stopping(id)) co_return AttemptResult{};
            if (answer->handlers > 0) {
                addLog(access.task(id), LogLevel::Info, "headersReceived hook executed", now());
            }
        }
    }

    std::optional<uint64_t> file_size;
    if (const auto file = ownFile(access.task(id), directory)) {
        file_size = co_await files_.run([path = *file] { return fileSize(path); });
        if (access.stopping(id)) co_return AttemptResult{};
    }
    const PartPlan plan = planPart(access.task(id), usable ? &info : nullptr, file_size);

    if (plan.action == PartAction::New) {
        const std::string wanted = wantedName(access.task(id), info, head);
        for (;;) {
            const auto name =
                    co_await files_.run([directory, wanted, reserved = access.reservedNames(id, directory),
                                         time = now()] { return settleName(directory, wanted, time, reserved); });
            if (!name) co_return AttemptResult{.error = name.error().message};
            // While the file was being created, a record can have come back that has this name, its file deleted by
            // hand.
            if (!isReserved(access.reservedNames(id, directory), *name)) {
                DownloadTask& task = access.task(id);
                if (*name != wanted) {
                    addLog(task, LogLevel::Info, std::format("Filename conflict resolved: {} -> {}", wanted, *name),
                           now());
                }
                // What was stored of an earlier file does not describe this one.
                forgetPart(task);
                task.filename = *name;
                task.filename_settled = true;
                break;
            }
            // It is the empty file that was just created. One that cannot be deleted stays, and its name is taken.
            static_cast<void>(
                    co_await files_.run([path = directory / pathFromText(*name)] { return removeIfEmpty(path); }));
            if (access.stopping(id)) co_return AttemptResult{};
        }
    }

    std::filesystem::path file;
    {
        DownloadTask& task = access.task(id);
        file = directory / pathFromText(task.filename);
        if (plan.changed) {
            addLog(task, LogLevel::Warn,
                   "Resource changed since the last attempt (etag/size/last-modified mismatch); restarting into the "
                   "same file",
                   now());
        }
        if (plan.action == PartAction::Continue) {
            task.downloaded = plan.offset;
            addLog(task, LogLevel::Info, std::format("Resuming download from {} bytes", plan.offset), now());
        } else {
            addLog(task, LogLevel::Info,
                   plan.action == PartAction::Restart ? "Starting fresh download (same file)"
                                                      : "Starting fresh download",
                   now());
        }
    }
    access.requestSave();
    // After a stop during the creation of the file, and after one that a listener of the save has asked for.
    if (access.stopping(id)) co_return AttemptResult{};

    HttpEvents events{.on_body =
                              [&access, id, offset = plan.offset](long code, const std::vector<Header>& response,
                                                                  BodyAction action) {
                                  acceptBody(access.task(id), readResponse(code, response), action, offset);
                              },
                      .on_progress = [&access, id](uint64_t size) { access.progress(id, size); }};
    const RequestResult got = co_await requests_.get(url, headers, file, plan, std::move(events));
    // The error is empty for a transfer that was cancelled.
    if (got.http.end != HttpEnd::Answered) {
        AttemptResult failed{.error = got.http.error};
        if (got.refused) failed.status = got.http.status;
        co_return failed;
    }

    // Nothing undoes a complete file, so a stop is not looked at any more.
    if (got.http.file_size != access.task(id).downloaded) access.progress(id, got.http.file_size);
    const ServerInfo sent = readResponse(got.http.status, got.http.headers);
    if (const auto modified = sent.last_modified ? parseHttpDate(*sent.last_modified) : std::nullopt) {
        // The download is complete also when the time cannot be set.
        static_cast<void>(co_await files_.run([file, time = *modified] { return setModifiedTime(file, time); }));
    }
    co_await completed(id, access, url, directory, got.http.file_size);
    co_return AttemptResult{.complete = true};
}

asio::awaitable<std::optional<AttemptResult>> DownloadAttempts::logIn(Uuid id, TaskAccess& access,
                                                                      const std::string& url,
                                                                      std::vector<Header>& headers,
                                                                      RequestResult& head) {
    const long status = head.http.status;
    const auto refused = [status](std::string error) {
        return AttemptResult{.error = std::move(error), .status = status};
    };
    std::optional<ScriptSwitches> switches;
    if (hooks_) switches = scriptSwitches(access.config(), access.task(id).folder_id);
    if (!switches) {
        co_return refused(std::format("Authentication required (HTTP {}) but scripting is disabled", status));
    }

    std::optional<std::string> realm = readResponse(status, head.http.headers).auth_realm;
    addLog(access.task(id), LogLevel::Info,
           std::format("Authentication required (HTTP {}): realm={}", status, realm.value_or("unknown")), now());
    // What the task or its URL has as a login is not shown to the script here.
    const auto answer = co_await hooks_->authRequired({.url = url, .realm = std::move(realm)}, std::move(*switches));
    if (!answer || access.stopping(id)) co_return AttemptResult{};
    const AuthRequiredEvent& login = answer->event;
    if (!login.username || !login.password) {
        co_return refused(std::format("Authentication required (HTTP {}) but no credentials provided", status));
    }
    addLog(access.task(id), LogLevel::Info, "Authentication credentials provided by script", now());

    auto with_login =
            requestHeaders(access.task(id), access.config(), basicAuthorization(*login.username, *login.password));
    if (!with_login) co_return AttemptResult{.error = with_login.error().message};
    headers = std::move(*with_login);
    head = co_await requests_.head(url, headers);
    if (access.stopping(id)) co_return AttemptResult{};
    if (head.http.end != HttpEnd::Answered) co_return AttemptResult{.error = head.http.error};
    if (head.http.status == 401 || head.http.status == 407) {
        access.task(id).last_status_code = static_cast<uint16_t>(head.http.status);
        co_return AttemptResult{.error = "Authentication failed: Invalid credentials", .status = head.http.status};
    }
    addLog(access.task(id), LogLevel::Info, "Authentication successful", now());
    co_return std::nullopt;
}

asio::awaitable<void> DownloadAttempts::completed(Uuid id, TaskAccess& access, const std::string& url,
                                                  const std::filesystem::path& directory, uint64_t size) {
    if (!hooks_) co_return;
    std::optional<ScriptSwitches> switches = scriptSwitches(access.config(), access.task(id).folder_id);
    if (!switches) co_return;

    std::filesystem::path file;
    CompletedEvent event{.url = url, .save_path = pathText(directory), .size = size};
    {
        const DownloadTask& task = access.task(id);
        file = directory / pathFromText(task.filename);
        event.filename = task.filename;
        if (task.started_at) {
            const auto took = std::chrono::floor<std::chrono::milliseconds>(now() - *task.started_at);
            event.duration = std::chrono::duration<double>(took).count();
        }
    }
    // Not given up for a stop, because the file is complete.
    const HookAnswer<CompletedEvent> answer = co_await hooks_->completed(std::move(event), std::move(*switches));

    if (const std::optional<std::string>& name = answer.event.new_filename) {
        if (access.task(id).user_filename) {
            addLog(access.task(id), LogLevel::Info,
                   std::format("Script newFilename '{}' ignored: file name chosen by user", *name), now());
        } else if (name->find_first_not_of(" .") == std::string::npos) {
            // sanitizeFilename would make `_` of it.
            addLog(access.task(id), LogLevel::Warn, std::format("Script newFilename '{}' rejected (empty)", *name),
                   now());
        } else {
            const auto renamed = co_await files_.run([file, wanted = sanitizeFilename(*name), time = now(),
                                                      reserved = access.reservedNames(id, directory)] {
                return renameDownload(file, wanted, time, reserved);
            });
            if (!renamed) {
                reportScriptFailure(access, id, LogLevel::Error,
                                    std::format("Script newFilename '{}' failed: {}", *name, renamed.error().message));
            } else if (renamed->native() != file.native()) {
                file = *renamed;
                DownloadTask& task = access.task(id);
                followFile(task, file);
                addLog(task, LogLevel::Info, "File renamed by script", now());
            }
        }
    }

    if (const std::optional<std::string>& target = answer.event.move_to_path) {
        const auto rejected = [&](const std::string& reason) {
            reportScriptFailure(access, id, LogLevel::Warn,
                                std::format("Script moveToPath '{}' rejected: {}", *target, reason));
        };
        const auto wanted = moveTarget(file, *target);
        if (!wanted) {
            rejected(wanted.error().message);
        } else {
            const auto moved = co_await files_.run(
                    [file, into = *wanted, time = now(), reserved = access.reservedNames(id, *wanted)] {
                        return moveIntoDirectory(file, into, time, reserved);
                    });
            if (!moved) {
                rejected(moved.error().message);
            } else if (moved->native() != file.native()) {
                file = *moved;
                DownloadTask& task = access.task(id);
                followFile(task, file);
                task.save_path = pathText(file.parent_path());
                addLog(task, LogLevel::Info, "File moved by script", now());
            }
        }
    }

    if (answer.handlers > 0) addLog(access.task(id), LogLevel::Info, "completed hook executed", now());
}

asio::awaitable<void> DownloadAttempts::leaveFile(Uuid id, TaskAccess& access, const std::filesystem::path& directory) {
    const auto file = ownFile(access.task(id), directory);
    if (!file) co_return;
    struct Left {
        std::expected<bool, Error> removed;
        std::optional<uint64_t> size;
    };
    const Left left = co_await files_.run([path = *file] {
        std::expected<bool, Error> removed = removeIfEmpty(path);
        return Left{.removed = std::move(removed), .size = fileSize(path)};
    });

    DownloadTask& task = access.task(id);
    if (!left.removed) {
        addLog(task, LogLevel::Warn, std::format("Cannot delete the empty file: {}", left.removed.error().message),
               now());
    }
    if (left.removed && *left.removed) {
        forgetPart(task);
    } else if (left.size) {
        task.downloaded = *left.size;
    }
}

}  // namespace dwso
