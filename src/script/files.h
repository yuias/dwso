#ifndef DWSO_SCRIPT_FILES_H_
#define DWSO_SCRIPT_FILES_H_

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/error.h"
#include "base/paths.h"
#include "model/config.h"

// The script files of the scripts directory.

namespace dwso {

// `[scripts] directory`, which is relative to the config directory unless it is absolute.
std::filesystem::path scriptsDirectory(const ConfigDir& config_dir, const Scripts& scripts);

// The names of the files with the extension `js` directly in the directory, in the order of their UTF-8 bytes, which is
// the order in which they are loaded. Links are left out, so that no link brings in a file from outside. A missing
// directory is created.
std::expected<std::vector<std::filesystem::path>, Error> scriptFiles(const std::filesystem::path& directory);

// The same files for a list of the scripts: nothing is created, and there are none when the directory cannot be read.
std::vector<std::filesystem::path> scanScriptFiles(const std::filesystem::path& directory);

// The name, as the file has it, of the script that Windows finds under `name`, whatever its case; one of exactly this
// spelling comes first. Nothing when there is none.
std::optional<std::string> findScript(const std::filesystem::path& directory, std::string_view name);

// The text of a script file of at most 1 MiB, in UTF-8.
std::expected<std::string, Error> readScript(const std::filesystem::path& path);

}  // namespace dwso

#endif  // DWSO_SCRIPT_FILES_H_
