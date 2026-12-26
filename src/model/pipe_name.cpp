#include "model/pipe_name.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "base/error.h"
#include "base/file.h"
#include "base/lowercase.h"
#include "base/paths.h"
#include "base/utf.h"

namespace dwso {
namespace {

constexpr std::string_view kPipeNamespace = R"(\\.\pipe\)";
constexpr size_t kMaxPipeNameUnits = 256;  // the limit of CreateNamedPipe

// In quotes, with a backslash before the two characters that need one and that a path or a pipe name can hold.
std::string quoted(std::string_view text) {
    std::string result = "\"";
    for (const char c : text) {
        if (c == '\\' || c == '"') result += '\\';
        result += c;
    }
    result += '"';
    return result;
}

}  // namespace

uint64_t fnv1a64(std::string_view data) {
    uint64_t hash = 0xcbf29ce484222325;
    for (const char byte : data) {
        hash ^= static_cast<uint8_t>(byte);
        hash *= 0x100000001b3;
    }
    return hash;
}

std::expected<std::string, Error> pipeName(const ConfigDir& dir, std::optional<std::string_view> override_name) {
    if (override_name && !override_name->empty()) {
        const auto valid = validatePipeName(*override_name);
        if (!valid) return std::unexpected(Error{"DWSO_PIPE: " + valid.error().message});
        return std::string(*override_name);
    }

    // Made absolute once more, which is not without effect: a name that ends in a space loses it when no separator
    // follows any longer.
    const auto absolute = cleanAbsolutePath(dir.path());
    std::string key = toLowercase(pathText(absolute ? *absolute : dir.path()));
    while (key.ends_with('\\') || key.ends_with('/')) key.pop_back();
    return std::format("{}dwso-{:016x}", kPipeNamespace, fnv1a64(key));
}

std::expected<void, Error> validatePipeName(std::string_view name) {
    const auto to_lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    if (name.size() < kPipeNamespace.size() ||
        !std::ranges::equal(name.substr(0, kPipeNamespace.size()), kPipeNamespace, {}, to_lower)) {
        return std::unexpected(
                Error{std::format(R"(must start with \\.\pipe\ (case-insensitive), got {})", quoted(name))});
    }
    const std::string_view rest = name.substr(kPipeNamespace.size());
    if (rest.empty()) return std::unexpected(Error{"pipe name is empty after the prefix"});
    if (rest.contains('\\')) {
        return std::unexpected(
                Error{std::format(R"(pipe name must not contain \ after the prefix, got {})", quoted(name))});
    }
    const size_t units = toUtf16(name).size();
    if (units > kMaxPipeNameUnits) {
        return std::unexpected(Error{
                std::format("pipe name is {} UTF-16 units long, exceeds the limit of {}", units, kMaxPipeNameUnits)});
    }
    return {};
}

}  // namespace dwso
