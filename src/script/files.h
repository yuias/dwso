#ifndef DWSO_SCRIPT_FILES_H_
#define DWSO_SCRIPT_FILES_H_

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

#include "base/error.h"

// The script files of the scripts directory.

namespace dwso {

// The names of the files with the extension `js` directly in the directory, in the order of their UTF-8 bytes, which is
// the order in which they are loaded. Links are left out, so that no link brings in a file from outside. A missing
// directory is created.
std::expected<std::vector<std::filesystem::path>, Error> scriptFiles(const std::filesystem::path& directory);

// The same files for a list of the scripts: nothing is created, and there are none when the directory cannot be read.
std::vector<std::filesystem::path> scanScriptFiles(const std::filesystem::path& directory);

// The text of a script file of at most 1 MiB, in UTF-8.
std::expected<std::string, Error> readScript(const std::filesystem::path& path);

}  // namespace dwso

#endif  // DWSO_SCRIPT_FILES_H_
