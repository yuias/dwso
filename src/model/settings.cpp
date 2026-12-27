#include "model/settings.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/file.h"
#include "base/paths.h"
#include "base/time.h"
#include "model/config.h"
#include "model/task.h"

namespace dwso {
namespace {

const Folder* findFolder(const Config& config, std::string_view folder_id) {
    const auto found = config.folders.find(std::string(folder_id));
    return found == config.folders.end() ? nullptr : &found->second;
}

const std::string& savePathOf(const Config& config, const Folder* folder) {
    return folder ? folder->save_path : config.download.default_directory;
}

}  // namespace

std::optional<std::string> folderIdByName(const Config& config, std::string_view name) {
    const auto found =
            std::ranges::find_if(config.folders, [&](const auto& entry) { return entry.second.name == name; });
    if (found == config.folders.end()) return std::nullopt;
    return found->first;
}

std::optional<std::string> resolveFolderId(const Config& config, std::string_view key_or_name) {
    if (findFolder(config, key_or_name)) return std::string(key_or_name);
    return folderIdByName(config, key_or_name);
}

std::string defaultFolderId(const Config& config) {
    if (auto named = folderIdByName(config, kDefaultFolderName)) return std::move(*named);
    // A folder without a name is shown, and sorted, by its key.
    const auto first = std::ranges::min_element(config.folders, {}, [](const auto& entry) {
        const std::string& name = entry.second.name.empty() ? entry.first : entry.second.name;
        return std::pair<const std::string&, const std::string&>(name, entry.first);
    });
    return first == config.folders.end() ? std::string(kDefaultFolderName) : first->first;
}

uint32_t folderLimit(const Config& config, std::string_view folder_id) {
    const Folder* folder = findFolder(config, folder_id);
    if (folder && folder->max_concurrent) return *folder->max_concurrent;
    return config.download.max_concurrent_per_folder.value_or(config.download.max_concurrent);
}

std::optional<ScriptSwitches> scriptSwitches(const Config& config, std::string_view folder_id) {
    const Folder* folder = findFolder(config, folder_id);
    if (folder && folder->scripts_enabled == false) return std::nullopt;
    ScriptSwitches switches = config.scripts.files;
    if (folder && folder->script_files) {
        for (const auto& [name, enabled] : *folder->script_files) switches.insert_or_assign(name, enabled);
    }
    return switches;
}

std::filesystem::path saveDirectory(const Config& config, const DownloadTask& task) {
    const Folder* folder = findFolder(config, task.folder_id);
    const std::filesystem::path base = pathFromText(savePathOf(config, folder));
    std::filesystem::path own = pathFromText(task.save_path);
    if (!samePath(own, base) && !samePath(own, pathFromText(config.download.default_directory))) return own;
    if (!folder || !folder->auto_date_directory) return base;
    const std::chrono::year_month_day date = localDate(task.created_at);
    return base / std::format("{:04}{:02}{:02}", static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
                              static_cast<unsigned>(date.day()));
}

const std::string& userAgentFor(const Config& config, const DownloadTask& task) {
    if (task.user_agent) return *task.user_agent;
    const Folder* folder = findFolder(config, task.folder_id);
    return folder && folder->user_agent ? *folder->user_agent : config.download.user_agent;
}

const Referrer& referrerFor(const Config& config, const DownloadTask& task) {
    const Folder* folder = findFolder(config, task.folder_id);
    return folder && folder->referrer ? *folder->referrer : config.download.referrer;
}

void adoptFolder(DownloadTask& task, const Config& config, const std::string& folder_id) {
    const Folder* from = findFolder(config, task.folder_id);
    const Folder* to = findFolder(config, folder_id);
    task.folder_id = folder_id;

    const std::filesystem::path save_path = pathFromText(task.save_path);
    if (samePath(save_path, pathFromText(savePathOf(config, from))) ||
        samePath(save_path, pathFromText(config.download.default_directory))) {
        task.save_path = savePathOf(config, to);
    }
    if (from && from->user_agent && task.user_agent == from->user_agent) {
        task.user_agent = to ? to->user_agent : std::nullopt;
    }
    if (from) {
        for (const auto& [name, value] : from->default_headers) {
            const auto found = task.headers.find(name);
            if (found != task.headers.end() && found->second == value) task.headers.erase(found);
        }
    }
    if (to) task.headers.insert(to->default_headers.begin(), to->default_headers.end());
}

}  // namespace dwso
