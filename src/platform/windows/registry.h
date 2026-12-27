#ifndef DWSO_PLATFORM_WINDOWS_REGISTRY_H_
#define DWSO_PLATFORM_WINDOWS_REGISTRY_H_

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "base/error.h"

// The registration of the bridge for Chrome: one key below HKEY_CURRENT_USER, whose default value is the path of the
// host manifest. Nothing else in the registry can be reached from here.

namespace dwso {

inline constexpr std::string_view kBridgeRegistryKey = R"(Software\Google\Chrome\NativeMessagingHosts\com.dwso.bridge)";

// The three calls on that key. A test gives its own, which keep the value in memory.
struct BridgeRegistry {
    // Nothing when there is no key, else its default value or why it has none that can be read.
    std::function<std::optional<std::expected<std::string, Error>>()> read;
    // Creates the key as needed and sets its default value.
    std::function<std::expected<void, Error>(const std::filesystem::path& manifest)> write;
    // Deletes the key and what is below it. False when there was none.
    std::function<std::expected<bool, Error>()> remove;
};

// The calls on the registry of the user.
BridgeRegistry userBridgeRegistry();

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_REGISTRY_H_
