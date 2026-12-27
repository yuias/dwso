#include "model/config_keys.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "model/config.h"

namespace dwso {
namespace {

struct Case {
    std::string_view key;
    std::string_view set;
    std::string_view read;
};

std::string value(const Config& config, std::string_view key) {
    const auto read = getConfigValue(config, key);
    REQUIRE(read);
    return *read;
}

TEST_CASE("Every configuration key is written and read back") {
    constexpr std::array<Case, kConfigKeys.size()> kCases = {{
            {"general.language", "ja", "ja"},
            {"general.theme", "midnight", "midnight"},
            {"general.skip_download_preview", "false", "false"},
            {"download.default_directory", "/data/dl", "/data/dl"},
            {"download.max_concurrent", "+9", "9"},
            {"download.max_concurrent_per_folder", "2", "2"},
            {"download.parallel_folder_count", "3", "3"},
            {"download.retry_count", "6", "6"},
            {"download.retry_delay_secs", "7", "7"},
            {"download.user_agent", "Test/1.0", "Test/1.0"},
            {"download.claim_wait_ms", "0", "0"},
            {"download.referrer.policy", "custom", "custom"},
            {"download.referrer.custom", "https://r.example/", "https://r.example/"},
            {"network.connect_timeout_secs", "0", "0"},
            {"network.request_timeout_secs", "45", "45"},
            {"scripts.enabled", "false", "false"},
            {"scripts.directory", "my_scripts", "my_scripts"},
            {"scripts.timeout_secs", "12", "12"},
            {"gui.theme", "dark", "dark"},
            {"gui.density", "compact", "compact"},
            {"gui.drawing", "gpu", "gpu"},
            {"gui.on_close", "tray", "tray"},
            {"gui.font_family", "Segoe UI", "Segoe UI"},
            {"gui.font_size", "14", "14"},
            {"gui.log_font_family", "Consolas", "Consolas"},
            {"gui.log_font_size", "32", "32"},
    }};

    Config config;
    for (size_t i = 0; i < kCases.size(); ++i) {
        const Case& each = kCases[i];
        INFO(each.key);
        CHECK(each.key == kConfigKeys[i]);  // the cases name each key
        REQUIRE(setConfigValue(config, each.key, each.set));
        CHECK(value(config, each.key) == each.read);
    }
    CHECK(config.download.max_concurrent_per_folder == 2);
    CHECK(config.download.referrer.policy == ReferrerPolicy::Custom);
    CHECK(config.scripts.directory == "my_scripts");
}

TEST_CASE("The defaults read in the printed form") {
    const Config config;
    CHECK(value(config, "general.skip_download_preview") == "true");
    CHECK(value(config, "download.referrer.policy") == "none");
    CHECK(value(config, "download.max_concurrent_per_folder").empty());
    CHECK(value(config, "download.claim_wait_ms") == "2000");
    CHECK(value(config, "scripts.directory") == "scripts");
}

TEST_CASE("The older names address the same settings") {
    Config config;
    REQUIRE(setConfigValue(config, "download.retry_delay", "8"));
    CHECK(config.download.retry_delay_secs == 8);
    CHECK(value(config, "download.retry_delay") == "8");
    REQUIRE(setConfigValue(config, "scripts.timeout", "12"));
    CHECK(config.scripts.timeout_secs == 12);
    CHECK(value(config, "scripts.timeout") == "12");
}

TEST_CASE("An empty value unsets an optional number") {
    Config config;
    REQUIRE(setConfigValue(config, "download.parallel_folder_count", "4"));
    REQUIRE(setConfigValue(config, "download.max_concurrent_per_folder", "2"));
    REQUIRE(setConfigValue(config, "download.parallel_folder_count", ""));
    REQUIRE(setConfigValue(config, "download.max_concurrent_per_folder", ""));
    CHECK_FALSE(config.download.parallel_folder_count);
    CHECK_FALSE(config.download.max_concurrent_per_folder);
    CHECK(value(config, "download.parallel_folder_count").empty());
}

TEST_CASE("A value that does not fit its key is refused and changes nothing") {
    constexpr std::array<std::pair<std::string_view, std::string_view>, 22> kCases = {{
            {"no.such.key", "1"},
            {"folders.x.name", "a"},
            {"download.max_concurrent", "many"},
            {"download.max_concurrent", "-1"},
            {"download.max_concurrent", "4294967296"},
            {"download.retry_count", ""},
            {"download.retry_count", "+"},
            {"download.retry_count", "3 "},
            {"download.max_concurrent_per_folder", "x"},
            {"download.referrer.policy", "sometimes"},
            {"scripts.enabled", "maybe"},
            {"scripts.enabled", "1"},
            {"scripts.enabled", "0"},
            {"scripts.enabled", "t"},
            {"scripts.enabled", "TRUE"},
            {"scripts.enabled", "False"},
            {"gui.theme", "blue"},
            {"gui.density", "3"},
            {"gui.on_close", "maybe"},
            {"gui.font_size", "7"},
            {"gui.font_size", "99"},
            {"gui.log_font_size", "-1"},
    }};
    Config config;
    const Config before = config;
    for (const auto& [key, text] : kCases) {
        INFO(key << " = " << text);
        CHECK_FALSE(setConfigValue(config, key, text));
        CHECK(config == before);
    }
}

TEST_CASE("A refused key or value is explained") {
    Config config;
    const auto error = [&config](std::string_view key, std::string_view text) {
        const auto set = setConfigValue(config, key, text);
        REQUIRE_FALSE(set);
        return set.error().message;
    };
    CHECK(getConfigValue(config, "no.such.key").error().message == "unknown configuration key: no.such.key");
    CHECK(error("no.such.key", "1") == "unknown configuration key: no.such.key");
    CHECK(error("scripts.enabled", "1") ==
          R"(invalid value for scripts.enabled: "1" is not a boolean (true or false))");
    CHECK(error("download.retry_delay", "a\"b") ==
          R"(invalid value for download.retry_delay_secs: "a\"b" is not a non-negative whole number)");
    CHECK(error("gui.font_size", "99") == "invalid value for gui.font_size: 99 is outside 8 to 32");
    CHECK(error("gui.theme", "blue") == R"(invalid value for gui.theme: unknown choice "blue" (system, light, dark))");
    CHECK(error("download.referrer.policy", "x") ==
          R"(invalid value for download.referrer.policy: unknown referrer policy "x" (none, same_as_url, url_path, url_origin, custom))");
}

}  // namespace
}  // namespace dwso
