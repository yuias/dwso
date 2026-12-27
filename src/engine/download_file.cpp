#include "engine/download_file.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "base/error.h"
#include "base/file.h"
#include "base/lowercase.h"
#include "base/paths.h"
#include "base/time.h"
#include "base/utf.h"
#include "model/naming.h"

namespace dwso {
namespace {

int64_t unixMilliseconds(Timestamp time) {
    return std::chrono::floor<std::chrono::milliseconds>(time.time_since_epoch()).count();
}

// Windows ends a path at its first NUL, so the call would be for another path.
bool hasNul(const std::filesystem::path& path) { return path.native().contains(L'\0'); }

}  // namespace

bool isReserved(std::span<const std::string> reserved, std::string_view name) {
    const std::string lower = toLowercase(name);
    return std::ranges::any_of(reserved, [&](const std::string& each) { return toLowercase(each) == lower; });
}

std::expected<std::string, Error> settleName(const std::filesystem::path& directory, std::string_view name,
                                             Timestamp now, std::span<const std::string> reserved) {
    if (sanitizeFilename(name) != name) return std::unexpected(Error{std::format("not a file name: {}", name)});
    if (hasNul(directory)) return std::unexpected(Error{"the path of the directory has a NUL character"});
    if (const auto created = createDirectories(directory); !created) {
        return std::unexpected(
                Error{std::format("create directory {}: {}", pathText(directory), created.error().message)});
    }

    const int64_t unix_ms = unixMilliseconds(now);
    for (uint32_t number = 0;; ++number) {
        auto candidate = candidateName(name, unix_ms, number);
        if (!candidate) {
            return std::unexpected(Error{std::format("no free name for {} in {}", name, pathText(directory))});
        }
        if (isReserved(reserved, *candidate)) continue;
        const auto taken = createEmptyFile(directory / pathFromText(*candidate));
        if (!taken) return std::unexpected(taken.error());
        if (*taken) return std::move(*candidate);
    }
}

std::expected<bool, Error> removeIfEmpty(const std::filesystem::path& file) {
    if (fileSize(file) != 0) return false;
    if (const auto removed = removeFile(file); !removed) return std::unexpected(removed.error());
    return true;
}

std::expected<void, Error> copyThenRemove(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (const auto copied = copyFile(from, to); !copied) return copied;
    return removeFile(from);
}

std::expected<std::filesystem::path, Error> renameDownload(const std::filesystem::path& file, std::string_view name,
                                                           Timestamp now, std::span<const std::string> reserved) {
    if (sanitizeFilename(name) != name) return std::unexpected(Error{std::format("not a file name: {}", name)});
    const auto failure = [&](std::string_view cause) {
        return std::unexpected(Error{std::format("cannot rename '{}' to '{}': {}", pathText(file), name, cause)});
    };
    if (!fileSize(file)) return failure("there is no such file");
    // The search for a free name would give the file another one.
    if (name == pathText(file.filename())) return file;

    const std::filesystem::path directory = file.parent_path();
    const int64_t unix_ms = unixMilliseconds(now);
    for (uint32_t number = 0;; ++number) {
        const auto candidate = candidateName(name, unix_ms, number);
        if (!candidate) return failure("no free name");
        if (isReserved(reserved, *candidate)) continue;
        std::filesystem::path destination = directory / pathFromText(*candidate);
        // Replaces no file. A name that differs only in case is that of the file itself, which then gets it.
        const auto renamed = renameFile(file, destination);
        if (renamed) return destination;
        if (!nameTaken(destination)) return failure(renamed.error().message);
    }
}

std::expected<std::filesystem::path, Error> moveTarget(const std::filesystem::path& file, std::string_view target) {
    if (trimWhiteSpace(target).empty()) return std::unexpected(Error{"empty path"});
    // A target comes from a script, which is not trusted to leave the place that it names.
    std::filesystem::path wanted;
    for (const std::filesystem::path& part : pathFromText(target)) {
        if (part == L"..") return std::unexpected(Error{"contains '..'"});
        if (part != L"." && !part.empty()) wanted /= part;
    }
    if (hasNul(wanted)) return std::unexpected(Error{"contains a NUL character"});

    const std::filesystem::path current = file.parent_path();
    std::filesystem::path directory = wanted.is_absolute() ? wanted : current / wanted;
    if (wanted.empty() || samePath(directory, current)) return current;
    return directory;
}

std::expected<std::filesystem::path, Error> moveIntoDirectory(const std::filesystem::path& file,
                                                              const std::filesystem::path& directory, Timestamp now,
                                                              std::span<const std::string> reserved) {
    // Moving a file onto itself must not rename it, which the search for a free name would do.
    if (samePath(directory, file.parent_path())) return file;

    const auto failure = [&](std::string_view cause) {
        return std::unexpected(
                Error{std::format("cannot move '{}' to '{}': {}", pathText(file), pathText(directory), cause)});
    };
    if (!fileSize(file)) return failure("there is no such file");
    if (const auto created = createDirectories(directory); !created) {
        return std::unexpected(
                Error{std::format("cannot create directory '{}': {}", pathText(directory), created.error().message)});
    }

    const std::string name = pathText(file.filename());
    const int64_t unix_ms = unixMilliseconds(now);
    for (uint32_t number = 0;; ++number) {
        const auto candidate = candidateName(name, unix_ms, number);
        if (!candidate) return failure("no free name");
        if (isReserved(reserved, *candidate)) continue;
        std::filesystem::path destination = directory / pathFromText(*candidate);
        // Neither call replaces a file, also one that appeared a moment ago.
        if (renameFile(file, destination)) return destination;
        // Also a link that leads nowhere: a copy to it would be written where it points.
        if (nameTaken(destination)) continue;
        // Also when the original cannot be deleted: the copy stays then, so another name would make another copy.
        if (const auto moved = copyThenRemove(file, destination); !moved) return failure(moved.error().message);
        return destination;
    }
}

}  // namespace dwso
