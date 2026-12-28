#include "model/task_edit.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/time.h"
#include "base/uuid.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/naming.h"
#include "model/task.h"

namespace dwso {

DownloadTask newTask(std::string url, std::string folder_id, const Config& config, Timestamp now) {
    const auto found = config.folders.find(folder_id);
    const Folder* folder = found == config.folders.end() ? nullptr : &found->second;
    DownloadTask task{.id = Uuid::random(),
                      .url = std::move(url),
                      .save_path = folder ? folder->save_path : config.download.default_directory,
                      .folder_id = std::move(folder_id),
                      .created_at = now};
    task.filename = sanitizeFilename(filenameFromUrl(task.url));
    if (folder) {
        task.headers = folder->default_headers;
        task.user_agent = folder->user_agent;
    }
    // The name, because the id of a folder can be a UUID, which the user never sees elsewhere.
    const std::string& shown = folder && !folder->name.empty() ? folder->name : task.folder_id;
    addLog(task, LogLevel::Info, std::format("Download task created in folder '{}'", shown), now);
    return task;
}

void setHeader(DownloadTask& task, std::string_view name, std::string_view value) {
    removeHeader(task, name);
    task.headers.insert_or_assign(std::string(name), std::string(value));
}

bool removeHeader(DownloadTask& task, std::string_view name) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return std::erase_if(task.headers, [&](const auto& header) {
               return std::ranges::equal(header.first, name, {}, lower, lower);
           }) > 0;
}

void replaceHeaders(DownloadTask& task, const std::map<std::string, std::string>& wanted) {
    // What is new or changed is told before anything is set, which removes other spellings.
    const std::map<std::string, std::string> before = task.headers;
    std::erase_if(task.headers, [&](const auto& header) { return !wanted.contains(header.first); });
    for (const auto& [name, value] : wanted) {
        const auto found = before.find(name);
        if (found != before.end() && found->second == value) continue;
        setHeader(task, name, value);
    }
}

void applyHeaderEdit(DownloadTask& task, const HeaderEdit& edit) {
    for (const Header& header : edit.set_headers) setHeader(task, header.name, header.value);
    if (edit.clear_referrer) removeHeader(task, "Referer");
    if (edit.referrer) setHeader(task, "Referer", *edit.referrer);
    for (const std::string& name : edit.remove_headers) removeHeader(task, name);
}

void setUserFilename(DownloadTask& task, std::string_view name) {
    task.filename = sanitizeFilename(name);
    task.user_filename = task.filename;
}

bool neverStarted(const DownloadTask& task) {
    return task.status == DownloadStatus::Pending && task.downloaded == 0 && !task.filename_settled;
}

void addLog(DownloadTask& task, LogLevel level, std::string message, Timestamp now) {
    task.logs.push_back({.timestamp = now, .level = level, .message = std::move(message)});
}

uint32_t retriesMade(const DownloadTask& task) {
    if (task.status == DownloadStatus::Error && task.retry_count > 0) return task.retry_count - 1;
    return task.retry_count;
}

void forgetPart(DownloadTask& task) {
    task.filename_settled = false;
    task.downloaded = 0;
    task.size.reset();
    task.etag.reset();
    task.last_modified.reset();
}

}  // namespace dwso
