#ifndef DWSO_ENGINE_DOWNLOAD_FILE_H_
#define DWSO_ENGINE_DOWNLOAD_FILE_H_

#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "base/error.h"
#include "base/time.h"

// What is done with the files of downloads. None of these functions replaces or deletes a file with content, except
// the file that it was asked to move. They wait for the disk, so they are not for the engine thread.

namespace dwso {

// Whether the name is one of these, compared without case, as NTFS compares names.
bool isReserved(std::span<const std::string> reserved, std::string_view name);

// Takes a name for a download by creating the empty file, so that no other download and no other program can take it
// too: `name`, or else the next free one of candidateName. Missing directories are created. Returns the name of the
// file that was created. A name that sanitizeFilename would change is refused. A name in `reserved` is left out also
// when nothing has it: it is that of another download, whose file is missing.
std::expected<std::string, Error> settleName(const std::filesystem::path& directory, std::string_view name,
                                             Timestamp now, std::span<const std::string> reserved = {});

// Deletes the file if it is empty. True when it did; false, with nothing changed, when the file has content or there
// is none.
std::expected<bool, Error> removeIfEmpty(const std::filesystem::path& file);

// Copies to `to`, which must not exist, keeping the modified time, and then deletes `from`. For a move to another
// drive, which a rename cannot do.
std::expected<void, Error> copyThenRemove(const std::filesystem::path& from, const std::filesystem::path& to);

// Gives the file the name `name`, or else the next free one of candidateName, in its directory, and returns its new
// path. A name in `reserved` is left out, as by settleName: a later start of its download would take the file for its
// part. Nothing happens when the file has the name already; a name that differs only in case is given to it. A name
// that sanitizeFilename would change is refused.
std::expected<std::filesystem::path, Error> renameDownload(const std::filesystem::path& file, std::string_view name,
                                                           Timestamp now, std::span<const std::string> reserved);

// The directory that `target` names for the file, without a look at the disk. A relative target starts from the
// directory of the file. Refuses an empty target and one with `..`.
std::expected<std::filesystem::path, Error> moveTarget(const std::filesystem::path& file, std::string_view target);

// Moves the file into `directory` and returns its new path. A
// missing directory is created. A file of the same name there is kept, and the moved file gets another name, as it
// does when its name is in `reserved`: those of other downloads in that directory. Nothing happens when `directory`
// is that of the file.
std::expected<std::filesystem::path, Error> moveIntoDirectory(const std::filesystem::path& file,
                                                              const std::filesystem::path& directory, Timestamp now,
                                                              std::span<const std::string> reserved);

}  // namespace dwso

#endif  // DWSO_ENGINE_DOWNLOAD_FILE_H_
