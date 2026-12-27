#ifndef DWSO_ENGINE_DOWNLOAD_FILE_H_
#define DWSO_ENGINE_DOWNLOAD_FILE_H_

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

#include "base/error.h"
#include "base/time.h"

// What is done with the files of downloads. None of these functions replaces or deletes a file with content, except
// the file that it was asked to move. They wait for the disk, so they are not for the engine thread.

namespace dwso {

// Takes a name for a download by creating the empty file, so that no other download and no other program can take it
// too: `name`, or else the next free one of candidateName. Missing directories are created. Returns the name of the
// file that was created. A name that sanitizeFilename would change is refused.
std::expected<std::string, Error> settleName(const std::filesystem::path& directory, std::string_view name,
                                             Timestamp now);

// Deletes the file if it is empty. True when it did; false, with nothing changed, when the file has content or there
// is none.
std::expected<bool, Error> removeIfEmpty(const std::filesystem::path& file);

// Copies to `to`, which must not exist, keeping the modified time, and then deletes `from`. For a move to another
// drive, which a rename cannot do.
std::expected<void, Error> copyThenRemove(const std::filesystem::path& from, const std::filesystem::path& to);

// Moves the file into `target` and returns its new path. A
// relative target starts from the directory of the file; a missing one is created. A file of the same name there is
// kept, and the moved file gets another name. Refuses an empty target and one with `..`. Nothing happens when the
// target is the directory of the file.
std::expected<std::filesystem::path, Error> moveIntoDirectory(const std::filesystem::path& file,
                                                              std::string_view target);

}  // namespace dwso

#endif  // DWSO_ENGINE_DOWNLOAD_FILE_H_
