// The bridge commands, with a registry that the test keeps in memory and a manifest in a temporary directory. Nothing
// here reads or writes the registry of the user.

#include "cli/bridge_command.h"

#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "cli/arguments.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

using testing::readFile;
namespace fs = std::filesystem;

constexpr std::string_view kKey = R"(HKCU\Software\Google\Chrome\NativeMessagingHosts\com.dwso.bridge)";

struct Home {
    Home() { std::ofstream(bridge) << ""; }

    CommandResult run(const Command& command) {
        const BridgeRegistry registry{
                .read = [this]() -> std::optional<std::expected<std::string, Error>> {
                    if (!key) return std::nullopt;
                    if (!value) return std::expected<std::string, Error>(std::unexpected(Error{"no value"}));
                    return std::expected<std::string, Error>(*value);
                },
                .write = [this](const fs::path& path) -> std::expected<void, Error> {
                    key = true;
                    value = pathText(path);
                    return {};
                },
                .remove = [this]() -> std::expected<bool, Error> {
                    value.reset();
                    const bool was_there = key;
                    key = false;
                    return was_there;
                }};
        return runBridgeCommand(
                command,
                {.manifest_dir = manifest.parent_path(), .program = temp.file(u8"dwso.exe"), .registry = registry});
    }

    testing::TempDir temp;
    const fs::path bridge = temp.file(u8"dwso-bridge.exe");
    const fs::path manifest = temp.path() / u8"登録" / "com.dwso.bridge.json";
    bool key = false;
    std::optional<std::string> value;
};

// As JSON writes a text that has nothing but backslashes to escape.
std::string escaped(std::string_view text) {
    std::string result;
    for (const char c : text) {
        if (c == '\\') result += '\\';
        result += c;
    }
    return result;
}

TEST_CASE("bridge install writes the manifest and registers it") {
    Home home;

    const CommandResult result = home.run(command::BridgeInstall{.extension_ids = {"abc", " def "}});

    CHECK(result.code == 0);
    CHECK(readFile(home.manifest) ==
          "{\n"
          "  \"name\": \"com.dwso.bridge\",\n"
          "  \"description\": \"dwso URL bridge\",\n"
          "  \"path\": \"" +
                  escaped(pathText(home.bridge)) +
                  "\",\n"
                  "  \"type\": \"stdio\",\n"
                  "  \"allowed_origins\": [\n"
                  "    \"chrome-extension://abc/\",\n"
                  "    \"chrome-extension://def/\"\n"
                  "  ]\n"
                  "}");
    CHECK(home.value == pathText(home.manifest));
    CHECK(result.output == "Installed Chrome Native Messaging host:\n  manifest:  " + pathText(home.manifest) +
                                   "\n  bridge:    " + pathText(home.bridge) + "\n  registry:  " + std::string(kKey) +
                                   "\n  origin:    chrome-extension://abc/\n"
                                   "  origin:    chrome-extension://def/\n");
}

TEST_CASE("bridge status shows the manifest and the registered path") {
    Home home;
    REQUIRE(home.run(command::BridgeInstall{.extension_ids = {"abc"}}).code == 0);

    const CommandResult result = home.run(command::BridgeStatus{});

    CHECK(result.code == 0);
    CHECK(result.output == "Manifest path: " + pathText(home.manifest) + "\nManifest contents:\n" +
                                   readFile(home.manifest) + "\nRegistry " + std::string(kKey) + " = " +
                                   pathText(home.manifest) + "\n");
}

TEST_CASE("bridge status tells a key without a value from no key") {
    Home home;

    CHECK(home.run(command::BridgeStatus{}).output == "Manifest path: " + pathText(home.manifest) +
                                                              "\n  (not installed)\nRegistry " + std::string(kKey) +
                                                              " = (not installed)\n");
    home.key = true;
    CHECK(home.run(command::BridgeStatus{})
                  .output.ends_with("Registry key exists but has no default value: no value\n"));
}

TEST_CASE("bridge uninstall removes the key and the manifest, and says so when they are gone") {
    Home home;
    REQUIRE(home.run(command::BridgeInstall{.extension_ids = {"abc"}}).code == 0);

    const CommandResult first = home.run(command::BridgeUninstall{});
    CHECK(first.code == 0);
    CHECK(first.output ==
          "Deleted registry key " + std::string(kKey) + "\nDeleted manifest " + pathText(home.manifest) + "\n");
    CHECK_FALSE(home.key);
    CHECK_FALSE(fs::exists(home.manifest));

    const CommandResult second = home.run(command::BridgeUninstall{});
    CHECK(second.code == 0);
    CHECK(second.output == "Registry key already absent: " + std::string(kKey) +
                                   "\nManifest already absent: " + pathText(home.manifest) + "\n");
}

TEST_CASE("bridge install without a usable ID or bridge writes nothing") {
    Home home;
    const std::string missing = pathText(home.temp.file(u8"missing.exe"));

    for (const std::vector<std::string>& ids : {std::vector<std::string>{}, {"abc", " "}, {""}}) {
        CHECK(home.run(command::BridgeInstall{.extension_ids = ids}).code == 3);
    }
    const CommandResult result = home.run(command::BridgeInstall{.extension_ids = {"abc"}, .bridge_path = missing});
    CHECK(result.code == 1);
    CHECK(result.errors == "Error: dwso-bridge.exe not found at " + missing + "\n");
    CHECK_FALSE(fs::exists(home.manifest.parent_path()));
    CHECK_FALSE(home.key);
}

}  // namespace
}  // namespace dwso
