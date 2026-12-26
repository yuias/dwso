#include "base/file.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "base/error.h"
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

// Others may read, write, rename and delete the file meanwhile. Empty
// when the file cannot be opened.
FileHandle openFile(const std::wstring& path, DWORD access, DWORD disposition, DWORD flags) {
    const HANDLE handle = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, disposition, flags, nullptr);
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

std::unexpected<Error> writeFailure(const std::filesystem::path& path, const std::error_code& code) {
    return std::unexpected(Error{std::format("write {}: {}", pathText(path), errorText(code))});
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

std::expected<std::string, FileError> readFile(const std::filesystem::path& path) {
    const auto failure = [&path](const std::error_code& code) {
        // The codes for a file or a part of its path that does not exist.
        const int value = code.value();
        const bool not_found = value == ERROR_FILE_NOT_FOUND || value == ERROR_PATH_NOT_FOUND ||
                               value == ERROR_INVALID_DRIVE || value == ERROR_BAD_NETPATH ||
                               value == ERROR_BAD_NET_NAME;
        return std::unexpected(FileError{not_found, std::format("read {}: {}", pathText(path), errorText(code))});
    };

    constexpr int kRetries = 5;
    constexpr std::chrono::milliseconds kRetryPause(2);
    const std::wstring name = longPath(path);
    FileHandle file(nullptr, &CloseHandle);
    for (int attempt = 0;; ++attempt) {
        file = openFile(name, GENERIC_READ, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL);
        if (file) break;
        const auto result = failure(lastError());
        if (!result.error().not_found || attempt == kRetries) return result;
        std::this_thread::sleep_for(kRetryPause);
    }

    std::string content;
    std::array<char, 16384> buffer{};
    while (true) {
        DWORD count = 0;
        if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) {
            return failure(lastError());
        }
        if (count == 0) return content;
        content.append(buffer.data(), count);
    }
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

}  // namespace dwso
