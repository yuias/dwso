#include "script/files.h"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "base/lowercase.h"
#include "base/utf.h"

namespace dwso {
namespace {

// A script is read into memory as a whole.
constexpr uint64_t kMaxScriptBytes = 1024 * 1024;

std::unexpected<Error> tooLarge(uint64_t bytes) {
    return std::unexpected(
            Error{std::format("Script exceeds the {} byte size limit ({} bytes)", kMaxScriptBytes, bytes)});
}

std::expected<std::vector<std::filesystem::path>, Error> listScripts(const std::filesystem::path& directory) {
    auto names = fileNames(directory, Links::Skip);
    if (!names) return std::unexpected(Error{std::move(names.error().message)});
    std::erase_if(*names, [](const std::filesystem::path& name) { return name.extension() != ".js"; });
    std::ranges::sort(*names, {}, [](const std::filesystem::path& name) { return pathText(name); });
    return std::move(*names);
}

}  // namespace

std::filesystem::path scriptsDirectory(const ConfigDir& config_dir, const Scripts& scripts) {
    // An absolute directory replaces that of the configuration.
    return config_dir.path() / pathFromText(scripts.directory);
}

std::expected<std::vector<std::filesystem::path>, Error> scriptFiles(const std::filesystem::path& directory) {
    if (!createDirectories(directory)) {
        return std::unexpected(Error{std::format("Invalid script directory: {}", pathText(directory))});
    }
    return listScripts(directory);
}

std::vector<std::filesystem::path> scanScriptFiles(const std::filesystem::path& directory) {
    return listScripts(directory).value_or(std::vector<std::filesystem::path>{});
}

std::optional<std::string> findScript(const std::filesystem::path& directory, std::string_view name) {
    const std::string wanted = toLowercase(name);
    std::optional<std::string> found;
    for (const std::filesystem::path& file : scanScriptFiles(directory)) {
        std::string text = pathText(file);
        if (text == name) return text;
        if (!found && toLowercase(text) == wanted) found = std::move(text);
    }
    return found;
}

std::expected<std::string, Error> readScript(const std::filesystem::path& path) {
    // Before the file is read, so that a large one is not taken into memory.
    if (const auto size = fileSize(path); size && *size > kMaxScriptBytes) return tooLarge(*size);
    auto text = readFile(path);
    if (!text) return std::unexpected(Error{std::move(text.error().message)});
    // It can have grown meanwhile.
    if (text->size() > kMaxScriptBytes) return tooLarge(text->size());
    if (!isUtf8(*text)) return std::unexpected(Error{"Script is not UTF-8"});
    return std::move(*text);
}

}  // namespace dwso
