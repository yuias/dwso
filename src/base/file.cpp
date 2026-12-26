#include "base/file.h"

#include <errno.h>
#include <io.h>
#include <share.h>
#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>

#include "base/error.h"
#include "base/utf.h"
#include "base/uuid.h"

namespace dwso {
namespace {

void clearError() {
    _set_doserrno(0);
    errno = 0;
}

// The error of a failed call of the C runtime. The number of Windows is taken when there is one, because it says more.
std::error_code lastError() {
    unsigned long windows_error = 0;
    _get_doserrno(&windows_error);
    if (windows_error != 0) return {static_cast<int>(windows_error), std::system_category()};
    // A failure must not turn into the value that means success.
    return {errno != 0 ? errno : EIO, std::generic_category()};
}

}  // namespace

std::string pathText(const std::filesystem::path& path) {
    const std::wstring& native = path.native();
    return toUtf8(std::u16string(native.begin(), native.end()));
}

std::expected<std::string, FileError> readFile(const std::filesystem::path& path) {
    const auto failure = [&path](bool not_found, const std::error_code& code) {
        return std::unexpected(FileError{not_found, std::format("read {}: {}", pathText(path), errorText(code))});
    };

    clearError();
    FILE* file = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
    if (file == nullptr) return failure(errno == ENOENT, lastError());

    std::string content;
    std::array<char, 16384> buffer{};
    for (size_t count = 0; (count = fread(buffer.data(), 1, buffer.size(), file)) > 0;) {
        content.append(buffer.data(), count);
    }
    std::error_code error;
    if (ferror(file) != 0) error = lastError();
    fclose(file);
    if (error) return failure(false, error);
    return content;
}

std::expected<void, Error> writeAtomic(const std::filesystem::path& path, std::string_view data) {
    // The name is unique, so a file left behind by a crash does not disturb a later write.
    std::string unique = Uuid::random().text();
    std::erase(unique, '-');
    std::filesystem::path temporary = path;
    temporary += std::format(".{}.tmp", unique);

    std::error_code error;
    clearError();
    FILE* file = _wfsopen(temporary.c_str(), L"wb", _SH_DENYNO);
    if (file == nullptr) {
        error = lastError();
    } else {
        if (fwrite(data.data(), 1, data.size(), file) != data.size() || fflush(file) != 0 ||
            _commit(_fileno(file)) != 0) {
            error = lastError();
        }
        if (fclose(file) != 0 && !error) error = lastError();
        if (!error) std::filesystem::rename(temporary, path, error);
    }
    if (!error) return {};

    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    return std::unexpected(Error{std::format("write {}: {}", pathText(path), errorText(error))});
}

}  // namespace dwso
