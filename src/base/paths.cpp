#include "base/paths.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "base/error.h"
#include "base/file.h"

namespace dwso {
namespace {

constexpr std::wstring_view kVerbatimPrefix = LR"(\\?\)";

bool isDirectory(const std::filesystem::path& path) {
    std::error_code ignored;
    return std::filesystem::is_directory(path, ignored);
}

// The length of the part of an absolute path that `..` cannot remove: the drive, the share or the device, without the
// separator that follows it.
size_t prefixLength(std::wstring_view path) {
    const auto component_end = [path](size_t from) { return std::min(path.find(L'\\', from), path.size()); };
    if (path.starts_with(LR"(\\?\UNC\)")) return component_end(component_end(8) + 1);
    if (path.starts_with(kVerbatimPrefix) || path.starts_with(LR"(\\.\)")) return component_end(4);
    if (path.starts_with(LR"(\\)")) return component_end(component_end(2) + 1);
    return std::min<size_t>(2, path.size());  // the drive letter and its colon
}

}  // namespace

std::expected<std::filesystem::path, Error> cleanAbsolutePath(const std::filesystem::path& path) {
    if (path.empty()) return std::unexpected(Error{"cannot make an empty path absolute"});

    const bool verbatim = path.native().starts_with(kVerbatimPrefix);
    std::wstring full = path.native();
    if (!verbatim) {
        std::error_code code;
        full = std::filesystem::absolute(path, code).native();
        if (code) {
            return std::unexpected(Error{std::format("make {} absolute: {}", pathText(path), errorText(code))});
        }
    }

    const std::wstring_view view = full;
    const size_t prefix = prefixLength(view);
    std::vector<std::wstring_view> names;
    for (size_t start = prefix; start < view.size();) {
        const size_t end = std::min(view.find(L'\\', start), view.size());
        const std::wstring_view name = view.substr(start, end - start);
        if (name == L"..") {
            if (!names.empty()) names.pop_back();
        } else if (!name.empty() && name != L".") {
            names.push_back(name);
        }
        start = end + 1;
    }

    std::wstring result(view.substr(0, prefix));
    // Outside `\\?\`, a share or a device has a root even when no separator follows its name.
    if ((prefix < view.size() && view[prefix] == L'\\') || (!verbatim && view.starts_with(LR"(\\)"))) result += L'\\';
    for (size_t i = 0; i < names.size(); ++i) {
        if (i > 0) result += L'\\';
        result += names[i];
    }
    return std::filesystem::path(result);
}

std::expected<ConfigDir, Error> resolveConfigDir(const ConfigDirLookup& lookup) {
    std::optional<std::filesystem::path> home_config;
    if (lookup.home) home_config = *lookup.home / ".config" / "dwso";

    std::optional<std::filesystem::path> chosen;
    if (lookup.override_dir) {
        chosen = lookup.override_dir;
    } else if (lookup.environment && !lookup.environment->empty() && isDirectory(*lookup.environment)) {
        chosen = lookup.environment;
    } else if (lookup.program && isDirectory(lookup.program->parent_path() / "config")) {
        chosen = lookup.program->parent_path() / "config";
    } else if (home_config && isDirectory(*home_config)) {
        chosen = home_config;
    } else if (lookup.user_config && isDirectory(*lookup.user_config / "dwso")) {
        chosen = *lookup.user_config / "dwso";
    } else {
        chosen = home_config;
    }
    if (!chosen) return std::unexpected(Error{"determine home directory: not available"});

    const auto directory = cleanAbsolutePath(*chosen);
    if (!directory) return std::unexpected(directory.error());
    std::error_code code;
    std::filesystem::create_directories(*directory, code);
    // After `\\?\`, the root of a drive reports an error although it is there.
    if (code && !isDirectory(*directory)) {
        return std::unexpected(
                Error{std::format("create config directory {}: {}", pathText(*directory), errorText(code))});
    }
    return ConfigDir(*directory);
}

}  // namespace dwso
