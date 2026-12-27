#ifndef DWSO_BASE_FILE_H_
#define DWSO_BASE_FILE_H_

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/time.h"

namespace dwso {

// The path as UTF-8 for messages and keys. An unpaired surrogate becomes U+FFFD.
std::string pathText(const std::filesystem::path& path);

// The path of a UTF-8 text. An ill-formed part becomes U+FFFD.
std::filesystem::path pathFromText(std::string_view text);

struct FileError {
    bool not_found = false;
    std::string message;
};

// The bytes of the file from `offset` on, none when it is not longer than that. Others may replace or delete the file
// while it is read. While another process replaces a file, it can be missing for a moment, so a missing file is looked
// for a few more times, some milliseconds apart. `between_attempts`, when given, is run in place of that pause.
std::expected<std::string, FileError> readFile(const std::filesystem::path& path, uint64_t offset = 0,
                                               const std::function<void()>& between_attempts = {});

// Whether the names of links are listed. A link is a symbolic link or a junction; a file of OneDrive is none.
enum class Links { Include, Skip };

// The names of the files in the directory, without those of its directories, in no particular order.
std::expected<std::vector<std::filesystem::path>, FileError> fileNames(const std::filesystem::path& directory,
                                                                       Links links = Links::Include);

// Replaces the content of the file so that a crash leaves either the old or the new content: the data goes to a
// temporary file in the same directory, which is flushed to the disk and renamed over the target. The directory must
// exist. A reader that runs at the same moment may find no file.
std::expected<void, Error> writeAtomic(const std::filesystem::path& path, std::string_view data);

// Like writeAtomic, but never replaces: false, with nothing changed, when `path` exists.
std::expected<bool, Error> createAtomic(const std::filesystem::path& path, std::string_view data);

// The calls below, like those above, take a path however long it is. A single name stays limited to 255 UTF-16 units.

// Whether there is a directory, or a link to one.
bool isDirectory(const std::filesystem::path& path);

// Creates the directory and its missing parents. An empty path is the working directory, which exists. The message of
// the error is that of the system alone, for the caller to say what the directory was for.
std::expected<void, Error> createDirectories(const std::filesystem::path& path);

// Whether anything has the name: a file, a directory, a link, also one that leads nowhere.
bool nameTaken(const std::filesystem::path& path);

// Creates an empty file. False, with nothing changed, when the name is taken by anything: a file, a directory, a link,
// also one that leads nowhere, or a device.
std::expected<bool, Error> createEmptyFile(const std::filesystem::path& path);

// The size of the file. Nothing when there is no file, also when there is a directory of this name.
std::optional<uint64_t> fileSize(const std::filesystem::path& path);

// A missing file is not an error.
std::expected<void, Error> removeFile(const std::filesystem::path& path);

// Never replaces what is at `to`. Fails when `to` is on another drive.
std::expected<void, Error> renameFile(const std::filesystem::path& from, const std::filesystem::path& to);

// Never replaces what is at `to`, and keeps the modified time. A copy that fails leaves no file.
std::expected<void, Error> copyFile(const std::filesystem::path& from, const std::filesystem::path& to);

std::expected<void, Error> setModifiedTime(const std::filesystem::path& path, Timestamp time);

// Appends the line and a line feed with one write, creating the file if it is missing, and flushes it to the disk.
std::expected<void, Error> appendLine(const std::filesystem::path& path, std::string_view line);

// Closes the handle of a file, which the classes below own.
struct FileCloser {
    void operator()(void* handle) const;
};

// A file that data is added to at its end, by several processes at once. It stays open, and others may read, write,
// rename and delete it meanwhile.
class AppendFile {
public:
    // The file is created if it is missing. Its directory must exist.
    static std::expected<AppendFile, Error> open(const std::filesystem::path& path);

    // One write, so that it is not mixed with that of another writer. What it does not write is not written again. The
    // data is not flushed to the disk.
    std::expected<void, Error> append(std::string_view data);

private:
    using Handle = std::unique_ptr<void, FileCloser>;

    AppendFile(Handle handle, std::filesystem::path path) : handle_(std::move(handle)), path_(std::move(path)) {}

    Handle handle_;
    std::filesystem::path path_;
};

// A file that is being written, without a buffer of its own. It has one writer: while it is open, the system refuses
// to open the file for writing again, here and in another program, and open() fails when another has it open for
// writing. Others may read, rename and delete it meanwhile.
class OutputFile {
public:
    // Opens a file that exists; none is created. At offset 0 the file is emptied. Else its size must be `offset`, and
    // a file of another size is left unchanged.
    static std::expected<OutputFile, Error> open(const std::filesystem::path& path, uint64_t offset);

    std::expected<void, Error> write(std::string_view data);
    std::expected<void, Error> close();

private:
    using Handle = std::unique_ptr<void, FileCloser>;

    OutputFile(Handle handle, std::filesystem::path path) : handle_(std::move(handle)), path_(std::move(path)) {}

    Handle handle_;
    std::filesystem::path path_;
};

}  // namespace dwso

#endif  // DWSO_BASE_FILE_H_
