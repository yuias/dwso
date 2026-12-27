#ifndef DWSO_MODEL_SETTINGS_H_
#define DWSO_MODEL_SETTINGS_H_

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "model/config.h"
#include "model/task.h"

// The settings that apply to a folder or a task, where the task comes before the folder and the folder before the
// application.

namespace dwso {

// The key of the folder with this name; the smallest key when several have it.
std::optional<std::string> folderIdByName(const Config& config, std::string_view name);
// The argument as a key if there is such a folder, else as a name.
std::optional<std::string> resolveFolderId(const Config& config, std::string_view key_or_name);
// Where a task goes when no folder is named: the folder `default`, else the first by name, else the text `default`.
std::string defaultFolderId(const Config& config);

// How many downloads of the folder may run at the same time. An unknown folder has the limits of the application.
uint32_t folderLimit(const Config& config, std::string_view folder_id);

// File name to enabled. A script that is missing is enabled.
using ScriptSwitches = std::map<std::string, bool>;
// The switches of the application, with those of the folder in their place name by name. Nothing when the folder has
// scripts off; `[scripts] enabled` does not count here, which says whether scripts run at all.
std::optional<ScriptSwitches> scriptSwitches(const Config& config, std::string_view folder_id);

// The path of the task when it differs from that of its folder and from the default directory, which is what a change
// by a user or a script leaves. Else that of the folder, with the local date of the creation below it when the folder
// asks for one.
std::filesystem::path saveDirectory(const Config& config, const DownloadTask& task);

const std::string& userAgentFor(const Config& config, const DownloadTask& task);
const Referrer& referrerFor(const Config& config, const DownloadTask& task);

// Puts the task into the folder: what it had from its old folder is replaced by that of the new one, and what it has of
// its own is kept. The partial file is not handled here.
void adoptFolder(DownloadTask& task, const Config& config, const std::string& folder_id);

}  // namespace dwso

#endif  // DWSO_MODEL_SETTINGS_H_
