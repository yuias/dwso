#ifndef DWSO_BASE_FILE_H_
#define DWSO_BASE_FILE_H_

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

#include "base/error.h"

namespace dwso {

// The path as UTF-8 for messages and keys. An unpaired surrogate becomes U+FFFD.
std::string pathText(const std::filesystem::path& path);

struct FileError {
    bool not_found = false;
    std::string message;
};

// The bytes of the file. Others may replace or delete the file while it is read. While another process replaces a
// file, it can be missing for a moment, so a missing file is looked for a few more times, some milliseconds apart.
std::expected<std::string, FileError> readFile(const std::filesystem::path& path);

// Replaces the content of the file so that a crash leaves either the old or the new content: the data goes to a
// temporary file in the same directory, which is flushed to the disk and renamed over the target. The directory must
// exist. A reader that runs at the same moment may find no file.
std::expected<void, Error> writeAtomic(const std::filesystem::path& path, std::string_view data);

// Like writeAtomic, but never replaces: false, with nothing changed, when `path` exists.
std::expected<bool, Error> createAtomic(const std::filesystem::path& path, std::string_view data);

}  // namespace dwso

#endif  // DWSO_BASE_FILE_H_
