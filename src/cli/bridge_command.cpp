#include "cli/bridge_command.h"

#include <expected>
#include <filesystem>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/utf.h"
#include "cli/error.h"
#include "cli/report_json.h"

namespace dwso {
namespace {

constexpr std::string_view kBridgeProgram = "dwso-bridge.exe";
constexpr std::string_view kManifestFile = "com.dwso.bridge.json";

// The text to print, or why the command failed.
using Outcome = std::expected<std::string, CliError>;

std::unexpected<CliError> refused(std::string message, int code = exit_code::kError) {
    return std::unexpected(CliError{.code = code, .message = std::move(message)});
}

bool isThere(const std::filesystem::path& path) { return isDirectory(path) || fileSize(path).has_value(); }

Outcome run(const command::BridgeInstall& command, const std::filesystem::path& manifest,
            const BridgeContext& context) {
    // Without an ID the host would take messages from any extension.
    std::vector<std::string> origins;
    for (const std::string& id : command.extension_ids) {
        const std::string_view trimmed = trimWhiteSpace(id);
        if (!trimmed.empty()) origins.push_back(std::format("chrome-extension://{}/", trimmed));
    }
    if (origins.empty() || origins.size() != command.extension_ids.size()) {
        return refused(
                "At least one --extension-id is required, and none may be blank.\n"
                "Load the unpacked extension first, copy the ID from chrome://extensions, then re-run.",
                exit_code::kInvalidInput);
    }

    std::filesystem::path given;
    if (command.bridge_path) {
        given = pathFromText(*command.bridge_path);
    } else {
        if (!context.program) return refused("locate dwso.exe: Windows does not tell the path of this program");
        given = context.program->parent_path() / kBridgeProgram;
    }
    // Chrome needs an absolute path in the manifest.
    const auto bridge = cleanAbsolutePath(given);
    if (!bridge) return refused(std::format("make {} absolute: {}", pathText(given), bridge.error().message));
    if (!isThere(*bridge)) return refused(std::format("{} not found at {}", kBridgeProgram, pathText(*bridge)));

    if (const auto made = createDirectories(manifest.parent_path()); !made) {
        return refused(std::format("create {}: {}", pathText(manifest.parent_path()), made.error().message));
    }
    if (const auto written = writeAtomic(manifest, bridgeManifestJson(pathText(*bridge), origins)); !written) {
        return refused(std::format("write {}: {}", pathText(manifest), written.error().message));
    }
    if (const auto set = context.registry.write(manifest); !set) {
        return refused(std::format("set registry value HKCU\\{}: {}", kBridgeRegistryKey, set.error().message));
    }

    std::string text = std::format(
            "Installed Chrome Native Messaging host:\n  manifest:  {}\n  bridge:    {}\n  registry:  HKCU\\{}\n",
            pathText(manifest), pathText(*bridge), kBridgeRegistryKey);
    for (const std::string& origin : origins) std::format_to(std::back_inserter(text), "  origin:    {}\n", origin);
    return text;
}

// A part that is gone already is said, and is no error.
Outcome run(const command::BridgeUninstall& /*command*/, const std::filesystem::path& manifest,
            const BridgeContext& context) {
    const auto removed = context.registry.remove();
    if (!removed) return refused("failed to delete registry key: " + removed.error().message);
    std::string text = std::format(
            "{} HKCU\\{}\n", *removed ? "Deleted registry key" : "Registry key already absent:", kBridgeRegistryKey);
    if (!isThere(manifest)) return text + std::format("Manifest already absent: {}\n", pathText(manifest));
    if (const auto deleted = removeFile(manifest); !deleted) {
        return refused(std::format("failed to delete {}: {}", pathText(manifest), deleted.error().message));
    }
    return text + std::format("Deleted manifest {}\n", pathText(manifest));
}

Outcome run(const command::BridgeStatus& /*command*/, const std::filesystem::path& manifest,
            const BridgeContext& context) {
    std::string text = std::format("Manifest path: {}\n", pathText(manifest));
    const auto out = std::back_inserter(text);
    const auto content = readFile(manifest);
    if (!content) {
        if (content.error().not_found) {
            text += "  (not installed)\n";
        } else {
            std::format_to(out, "  (failed to read: {})\n", content.error().message);
        }
    } else if (!isUtf8(*content)) {
        text += "  (failed to read: it is not UTF-8)\n";
    } else {
        std::format_to(out, "Manifest contents:\n{}\n", *content);
    }

    const auto value = context.registry.read();
    if (!value) {
        std::format_to(out, "Registry HKCU\\{} = (not installed)\n", kBridgeRegistryKey);
    } else if (!*value) {
        std::format_to(out, "Registry key exists but has no default value: {}\n", value->error().message);
    } else {
        std::format_to(out, "Registry HKCU\\{} = {}\n", kBridgeRegistryKey, **value);
    }
    return text;
}

}  // namespace

CommandResult runBridgeCommand(const Command& command, const BridgeContext& context) {
    const Outcome done = std::visit(
            [&context](const auto& body) -> Outcome {
                if constexpr (requires { run(body, std::filesystem::path(), context); }) {
                    if (!context.manifest_dir) return refused("could not resolve %LOCALAPPDATA%");
                    return run(body, *context.manifest_dir / kManifestFile, context);
                } else {
                    return refused("this command is not one of the bridge");
                }
            },
            command);
    if (!done) return {.code = done.error().code, .errors = std::format("Error: {}\n", done.error().message)};
    return {.output = *done};
}

}  // namespace dwso
