#include "base/file.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <ratio>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/time.h"
#include "base/utf.h"
#include "base/uuid.h"

namespace dwso {
namespace {

std::error_code lastError() { return {static_cast<int>(GetLastError()), std::system_category()}; }

// The path in a form that the calls below accept however long it is. A long or relative path is made
// absolute and begins with `\\?\` then.
std::wstring longPath(const std::filesystem::path& path) {
    constexpr size_t kShortLimit = 248;
    const std::wstring& text = path.native();
    if (text.starts_with(LR"(\\?\)") || (text.size() < kShortLimit && path.is_absolute())) return text;
    std::error_code code;
    const std::wstring full = std::filesystem::absolute(path, code).native();
    if (code) return text;  // the call that follows reports the problem
    if (full.starts_with(LR"(\\?\)")) return full;
    if (full.starts_with(LR"(\\.\)")) return LR"(\\?\)" + full.substr(4);
    if (full.starts_with(LR"(\\)")) return LR"(\\?\UNC\)" + full.substr(2);
    return LR"(\\?\)" + full;
}

using FileHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

// Others may read, write, rename and delete it meanwhile.
constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// Empty when the file cannot be opened.
FileHandle openFile(const std::wstring& path, DWORD access, DWORD disposition, DWORD flags, DWORD sharing = kShareAll) {
    const HANDLE handle = CreateFileW(path.c_str(), access, sharing, nullptr, disposition, flags, nullptr);
    return {handle == INVALID_HANDLE_VALUE ? nullptr : handle, &CloseHandle};
}

bool writeAll(HANDLE file, std::string_view data) {
    while (!data.empty()) {
        const auto size = static_cast<DWORD>(std::min<size_t>(data.size(), MAXDWORD));
        DWORD written = 0;
        if (!WriteFile(file, data.data(), size, &written, nullptr)) return false;
        data.remove_prefix(written);
    }
    return true;
}

// Renames `source` over `target`. MoveFileExW reports access denied while another
// handle has the target open. A rename with POSIX semantics then only needs that handle to share deletion.
std::error_code replaceFile(const std::wstring& source, const std::wstring& target) {
    if (MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) return {};
    const std::error_code error = lastError();
    if (error.value() != ERROR_ACCESS_DENIED) return error;
    const FileHandle file =
            openFile(source, DELETE, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS);
    if (!file) return error;

    // The structure ends in the name, so it is made in a buffer of the size that both need. The zeros of the buffer
    // end the name.
    const size_t name_size = target.size() * sizeof(wchar_t);
    std::vector<std::byte> buffer(offsetof(FILE_RENAME_INFO, FileName) + name_size + sizeof(wchar_t));
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    info->FileNameLength = static_cast<DWORD>(name_size);
    std::memcpy(buffer.data() + offsetof(FILE_RENAME_INFO, FileName), target.data(), name_size);
    if (SetFileInformationByHandle(file.get(), FileRenameInfoEx, info, static_cast<DWORD>(buffer.size()))) return {};
    // The error of the first attempt says more, except for this one.
    return GetLastError() == ERROR_DIR_NOT_EMPTY ? lastError() : error;
}

// The codes for a file or a part of its path that does not exist.
bool isNotFound(const std::error_code& code) {
    const int value = code.value();
    return value == ERROR_FILE_NOT_FOUND || value == ERROR_PATH_NOT_FOUND || value == ERROR_INVALID_DRIVE ||
           value == ERROR_BAD_NETPATH || value == ERROR_BAD_NET_NAME;
}

std::unexpected<Error> failure(std::string_view action, const std::filesystem::path& path,
                               const std::error_code& code) {
    return std::unexpected(Error{std::format("{} {}: {}", action, pathText(path), errorText(code))});
}

std::unexpected<Error> failure(std::string_view action, const std::filesystem::path& from,
                               const std::filesystem::path& to, const std::error_code& code) {
    return std::unexpected(
            Error{std::format("{} {} to {}: {}", action, pathText(from), pathText(to), errorText(code))});
}

std::unexpected<Error> writeFailure(const std::filesystem::path& path, const std::error_code& code) {
    return failure("write", path, code);
}

// Writes `data` to a new file beside `path`, flushes it to the disk and returns its name.
std::expected<std::wstring, std::error_code> writeTemporary(const std::filesystem::path& path, std::string_view data) {
    // The name is unique, so a file left behind by a crash does not disturb a later write.
    std::string unique = Uuid::random().text();
    std::erase(unique, '-');
    std::filesystem::path temporary = path;
    temporary += std::format(".{}.tmp", unique);
    std::wstring name = longPath(temporary);

    std::error_code error;
    {
        const FileHandle file = openFile(name, GENERIC_WRITE, CREATE_NEW, FILE_ATTRIBUTE_NORMAL);
        if (!file || !writeAll(file.get(), data) || !FlushFileBuffers(file.get())) error = lastError();
    }
    if (!error) return name;
    DeleteFileW(name.c_str());  // does nothing when the file was not created
    return std::unexpected(error);
}

}  // namespace

std::string pathText(const std::filesystem::path& path) {
    const std::wstring& native = path.native();
    return toUtf8(std::u16string(native.begin(), native.end()));
}

std::filesystem::path pathFromText(std::string_view text) {
    const std::u16string wide = toUtf16(text);
    return std::wstring(wide.begin(), wide.end());
}

std::expected<std::string, FileError> readFile(const std::filesystem::path& path, uint64_t offset,
                                               const std::function<void()>& between_attempts) {
    const auto read_failure = [&path](const std::error_code& code) {
        return std::unexpected(
                FileError{isNotFound(code), std::format("read {}: {}", pathText(path), errorText(code))});
    };

    constexpr int kRetries = 5;
    constexpr std::chrono::milliseconds kRetryPause(2);
    const std::wstring name = longPath(path);
    FileHandle file(nullptr, &CloseHandle);
    for (int attempt = 0;; ++attempt) {
        file = openFile(name, GENERIC_READ, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL);
        if (file) break;
        const auto result = read_failure(lastError());
        if (!result.error().not_found || attempt == kRetries) return result;
        if (between_attempts) {
            between_attempts();
        } else {
            std::this_thread::sleep_for(kRetryPause);
        }
    }

    if (offset > 0) {
        const LARGE_INTEGER position{.QuadPart = static_cast<LONGLONG>(offset)};
        if (!SetFilePointerEx(file.get(), position, nullptr, FILE_BEGIN)) return read_failure(lastError());
    }

    std::string content;
    std::array<char, 16384> buffer{};
    while (true) {
        DWORD count = 0;
        if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) {
            return read_failure(lastError());
        }
        if (count == 0) return content;
        content.append(buffer.data(), count);
    }
}

std::expected<std::vector<std::filesystem::path>, FileError> fileNames(const std::filesystem::path& directory,
                                                                       Links links) {
    const auto list_failure = [&directory](const std::error_code& code) {
        return std::unexpected(
                FileError{isNotFound(code), std::format("list {}: {}", pathText(directory), errorText(code))});
    };

    WIN32_FIND_DATAW entry{};
    const HANDLE found = FindFirstFileW((longPath(directory) + LR"(\*)").c_str(), &entry);
    if (found == INVALID_HANDLE_VALUE) return list_failure(lastError());
    const std::unique_ptr<void, decltype(&FindClose)> search(found, &FindClose);

    std::vector<std::filesystem::path> names;
    do {
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        // dwReserved0 is the tag of a reparse point. Other tags, such as those of a file of OneDrive, are no links.
        if (links == Links::Skip && (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
            (entry.dwReserved0 == IO_REPARSE_TAG_SYMLINK || entry.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT)) {
            continue;
        }
        names.emplace_back(entry.cFileName);
    } while (FindNextFileW(search.get(), &entry));
    if (GetLastError() != ERROR_NO_MORE_FILES) return list_failure(lastError());
    return names;
}

std::expected<void, Error> writeAtomic(const std::filesystem::path& path, std::string_view data) {
    const auto temporary = writeTemporary(path, data);
    if (!temporary) return writeFailure(path, temporary.error());
    const std::error_code error = replaceFile(*temporary, longPath(path));
    if (!error) return {};
    DeleteFileW(temporary->c_str());
    return writeFailure(path, error);
}

std::expected<bool, Error> createAtomic(const std::filesystem::path& path, std::string_view data) {
    const auto temporary = writeTemporary(path, data);
    if (!temporary) return writeFailure(path, temporary.error());
    if (MoveFileExW(temporary->c_str(), longPath(path).c_str(), 0)) return true;
    const std::error_code error = lastError();
    DeleteFileW(temporary->c_str());
    if (error.value() == ERROR_ALREADY_EXISTS || error.value() == ERROR_FILE_EXISTS) return false;
    return writeFailure(path, error);
}

bool isDirectory(const std::filesystem::path& path) {
    if (path.empty()) return false;
    const std::wstring name = longPath(path);
    // Opening the path follows a link, which asking for the attributes of the name does not.
    const FileHandle file = openFile(name, 0, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS);
    if (file) {
        BY_HANDLE_FILE_INFORMATION info{};
        return GetFileInformationByHandle(file.get(), &info) != 0 &&
               (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    if (GetLastError() != ERROR_ACCESS_DENIED) return false;
    const DWORD attributes = GetFileAttributesW(name.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::expected<void, Error> createDirectories(const std::filesystem::path& path) {
    if (path.empty()) return {};
    const std::wstring name = longPath(path);
    if (CreateDirectoryW(name.c_str(), nullptr)) return {};
    std::error_code error = lastError();
    if (const std::filesystem::path parent = path.parent_path();
        error.value() == ERROR_PATH_NOT_FOUND && parent != path) {
        if (const auto made = createDirectories(parent); !made) return made;
        if (CreateDirectoryW(name.c_str(), nullptr)) return {};
        error = lastError();
    }
    // Also after another error: the root of a drive reports one although it is there.
    if (isDirectory(path)) return {};
    return std::unexpected(Error{errorText(error)});
}

bool nameTaken(const std::filesystem::path& path) {
    return !path.empty() && GetFileAttributesW(longPath(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::expected<bool, Error> createEmptyFile(const std::filesystem::path& path) {
    const std::wstring name = longPath(path);
    // Without the flag, a link at the name is followed, and the file that it points to is created.
    const FileHandle file =
            openFile(name, GENERIC_WRITE, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT);
    // The name of a device opens the device, whatever directory it is in.
    if (file) return GetFileType(file.get()) == FILE_TYPE_DISK;
    const std::error_code error = lastError();
    if (error.value() == ERROR_ALREADY_EXISTS || error.value() == ERROR_FILE_EXISTS ||
        GetFileAttributesW(name.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    return failure("create", path, error);
}

std::optional<uint64_t> fileSize(const std::filesystem::path& path) {
    if (path.empty()) return std::nullopt;
    const FileHandle file = openFile(longPath(path), 0, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return std::nullopt;
    }
    return (uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow;
}

std::expected<void, Error> removeFile(const std::filesystem::path& path) {
    if (DeleteFileW(longPath(path).c_str())) return {};
    const std::error_code error = lastError();
    if (isNotFound(error)) return {};
    return failure("delete", path, error);
}

std::expected<void, Error> renameFile(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (MoveFileExW(longPath(from).c_str(), longPath(to).c_str(), 0)) return {};
    return failure("rename", from, to, lastError());
}

std::expected<void, Error> copyFile(const std::filesystem::path& from, const std::filesystem::path& to) {
    // CopyFileW deletes what it has written when it fails.
    if (CopyFileW(longPath(from).c_str(), longPath(to).c_str(), TRUE)) return {};
    return failure("copy", from, to, lastError());
}

std::expected<void, Error> setModifiedTime(const std::filesystem::path& path, Timestamp time) {
    // FILETIME counts units of 100 ns from the year 1601.
    using Ticks = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;
    constexpr std::chrono::seconds kFrom1601To1970(11'644'473'600);
    const auto ticks = static_cast<uint64_t>(
            (std::chrono::floor<Ticks>(time.time_since_epoch()) + Ticks(kFrom1601To1970)).count());
    const FILETIME modified{.dwLowDateTime = static_cast<DWORD>(ticks),
                            .dwHighDateTime = static_cast<DWORD>(ticks >> 32)};

    const FileHandle file = openFile(longPath(path), FILE_WRITE_ATTRIBUTES, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL);
    if (!file || !SetFileTime(file.get(), nullptr, nullptr, &modified)) {
        return failure("set the time of", path, lastError());
    }
    return {};
}

std::expected<void, Error> appendLine(const std::filesystem::path& path, std::string_view line) {
    std::string text(line);
    text += '\n';
    const FileHandle file = openFile(longPath(path), FILE_APPEND_DATA, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL);
    if (!file || !writeAll(file.get(), text) || !FlushFileBuffers(file.get())) return writeFailure(path, lastError());
    return {};
}

void FileCloser::operator()(void* handle) const { CloseHandle(handle); }

std::expected<AppendFile, Error> AppendFile::open(const std::filesystem::path& path) {
    // Without the right to write anywhere but at the end.
    FileHandle opened = openFile(longPath(path), FILE_APPEND_DATA, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL);
    if (!opened) return failure("open", path, lastError());
    return AppendFile(Handle(opened.release()), path);
}

std::expected<void, Error> AppendFile::append(std::string_view data) {
    DWORD written = 0;
    if (!WriteFile(handle_.get(), data.data(), static_cast<DWORD>(data.size()), &written, nullptr)) {
        return writeFailure(path_, lastError());
    }
    if (written != data.size()) return writeFailure(path_, {ERROR_WRITE_FAULT, std::system_category()});
    return {};
}

std::expected<OutputFile, Error> OutputFile::open(const std::filesystem::path& path, uint64_t offset) {
    // Without write sharing, so that the system refuses a second writer. That happens before the file is emptied.
    FileHandle opened = openFile(longPath(path), GENERIC_WRITE, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ | FILE_SHARE_DELETE);
    if (!opened) return failure("open", path, lastError());
    Handle handle(opened.release());
    if (GetFileType(handle.get()) != FILE_TYPE_DISK) {
        return std::unexpected(Error{std::format("open {}: not a file", pathText(path))});
    }
    if (offset > 0) {
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(handle.get(), &size)) return failure("open", path, lastError());
        if (static_cast<uint64_t>(size.QuadPart) != offset) {
            return std::unexpected(Error{
                    std::format("open {}: the file has {} bytes, not {}", pathText(path), size.QuadPart, offset)});
        }
    }
    const LARGE_INTEGER position{.QuadPart = static_cast<LONGLONG>(offset)};
    if (!SetFilePointerEx(handle.get(), position, nullptr, FILE_BEGIN) ||
        (offset == 0 && !SetEndOfFile(handle.get()))) {
        return failure("open", path, lastError());
    }
    return OutputFile(std::move(handle), path);
}

std::expected<void, Error> OutputFile::write(std::string_view data) {
    if (!writeAll(handle_.get(), data)) return writeFailure(path_, lastError());
    return {};
}

std::expected<void, Error> OutputFile::close() {
    if (handle_ && !CloseHandle(handle_.release())) return writeFailure(path_, lastError());
    return {};
}

}  // namespace dwso
