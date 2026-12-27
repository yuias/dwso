#ifndef DWSO_PLATFORM_WINDOWS_FOLDERS_H_
#define DWSO_PLATFORM_WINDOWS_FOLDERS_H_

#include <filesystem>
#include <optional>
#include <string>

#include "base/paths.h"

// What this process gets from Windows: its environment, its own path, the known folders of its user and the file
// manager.

namespace dwso {

// Empty when there is no variable of that name. A variable with an empty value is one.
std::optional<std::wstring> environmentVariable(const wchar_t* name);

std::optional<std::filesystem::path> programPath();

std::optional<std::filesystem::path> homeFolder();
std::optional<std::filesystem::path> userConfigFolder();  // roaming application data
std::optional<std::filesystem::path> localDataFolder();   // local application data
std::optional<std::filesystem::path> downloadsFolder();

// Shows the folder in the file manager; false when Windows refuses. COM is initialised for the call and left again, so
// the thread must not have joined the multithreaded apartment.
bool openFolder(const std::filesystem::path& folder);

// Where downloads go when the configuration names no directory.
std::filesystem::path defaultDownloadDirectory();

// The value of DWSO_PIPE. A value that is not Unicode counts as none.
std::optional<std::string> pipeOverride();

// What the search of the config directory starts from in this process. `override_dir` is the value of --config.
ConfigDirLookup processConfigDirLookup(std::optional<std::filesystem::path> override_dir = std::nullopt);

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_FOLDERS_H_
