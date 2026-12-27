#include "model/config_keys.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "base/error.h"
#include "model/config.h"
#include "model/text.h"

namespace dwso {
namespace {

// In the order of ReferrerPolicy.
constexpr std::array<std::string_view, 5> kPolicies = {"none", "same_as_url", "url_path", "url_origin", "custom"};
constexpr std::array<std::string_view, 3> kThemes = {"system", "light", "dark"};
constexpr std::array<std::string_view, 2> kDensities = {"compact", "comfortable"};
constexpr std::array<std::string_view, 2> kDrawings = {"software", "gpu"};
constexpr std::array<std::string_view, 3> kCloseActions = {"exit", "ask", "tray"};

std::expected<std::string_view, Error> canonical(std::string_view key) {
    if (key == "download.retry_delay") return "download.retry_delay_secs";
    if (key == "scripts.timeout") return "scripts.timeout_secs";
    const auto found = std::ranges::find(kConfigKeys, key);
    if (found == kConfigKeys.end()) return std::unexpected(Error{std::format("unknown configuration key: {}", key)});
    return *found;
}

std::string boolText(bool value) { return value ? "true" : "false"; }

std::string optionalText(const std::optional<uint32_t>& value) {
    return value ? std::to_string(*value) : std::string();
}

std::string join(std::span<const std::string_view> names) {
    std::string text;
    for (const std::string_view name : names) {
        if (!text.empty()) text += ", ";
        text += name;
    }
    return text;
}

// The parsers below give the problem with the value as the error.

std::expected<void, Error> assignBool(bool& target, std::string_view value) {
    if (value != "true" && value != "false") {
        return std::unexpected(Error{std::format("{} is not a boolean (true or false)", quoted(value))});
    }
    target = value == "true";
    return {};
}

// A `+` may come first.
template <class T>
std::expected<void, Error> assignNumber(T& target, std::string_view value) {
    const std::string_view digits = value.starts_with('+') ? value.substr(1) : value;
    T number{};
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), number);
    if (error != std::errc{} || end != digits.data() + digits.size()) {
        return std::unexpected(Error{std::format("{} is not a non-negative whole number", quoted(value))});
    }
    target = number;
    return {};
}

std::expected<void, Error> assignOptionalNumber(std::optional<uint32_t>& target, std::string_view value) {
    if (value.empty()) {
        target.reset();
        return {};
    }
    uint32_t number = 0;
    if (auto parsed = assignNumber(number, value); !parsed) return parsed;
    target = number;
    return {};
}

// Unlike a size in the file, which is moved into the range when it is used, a typed one outside it is refused.
std::expected<void, Error> assignFontSize(uint32_t& target, std::string_view value) {
    uint32_t size = 0;
    if (auto parsed = assignNumber(size, value); !parsed) return parsed;
    if (size < 8 || size > 32) return std::unexpected(Error{std::format("{} is outside 8 to 32", size)});
    target = size;
    return {};
}

std::expected<void, Error> assignChoice(std::string& target, std::string_view value,
                                        std::span<const std::string_view> names) {
    if (std::ranges::find(names, value) == names.end()) {
        return std::unexpected(Error{std::format("unknown choice {} ({})", quoted(value), join(names))});
    }
    target = value;
    return {};
}

std::expected<void, Error> assignPolicy(ReferrerPolicy& target, std::string_view value) {
    const auto found = std::ranges::find(kPolicies, value);
    if (found == kPolicies.end()) {
        return std::unexpected(Error{std::format("unknown referrer policy {} ({})", quoted(value), join(kPolicies))});
    }
    target = static_cast<ReferrerPolicy>(found - kPolicies.begin());
    return {};
}

std::expected<void, Error> assignText(std::string& target, std::string_view value) {
    target = value;
    return {};
}

// `key` is one of kConfigKeys.
std::expected<void, Error> assign(Config& config, std::string_view key, std::string_view value) {
    General& general = config.general;
    Download& download = config.download;
    Network& network = config.network;
    Scripts& scripts = config.scripts;
    Gui& gui = config.gui;
    if (key == "general.language") return assignText(general.language, value);
    if (key == "general.theme") return assignText(general.theme, value);
    if (key == "general.skip_download_preview") return assignBool(general.skip_download_preview, value);
    if (key == "download.default_directory") return assignText(download.default_directory, value);
    if (key == "download.max_concurrent") return assignNumber(download.max_concurrent, value);
    if (key == "download.max_concurrent_per_folder") {
        return assignOptionalNumber(download.max_concurrent_per_folder, value);
    }
    if (key == "download.parallel_folder_count") return assignOptionalNumber(download.parallel_folder_count, value);
    if (key == "download.retry_count") return assignNumber(download.retry_count, value);
    if (key == "download.retry_delay_secs") return assignNumber(download.retry_delay_secs, value);
    if (key == "download.user_agent") return assignText(download.user_agent, value);
    if (key == "download.claim_wait_ms") return assignNumber(download.claim_wait_ms, value);
    if (key == "download.referrer.policy") return assignPolicy(download.referrer.policy, value);
    if (key == "download.referrer.custom") return assignText(download.referrer.custom, value);
    if (key == "network.connect_timeout_secs") return assignNumber(network.connect_timeout_secs, value);
    if (key == "network.request_timeout_secs") return assignNumber(network.request_timeout_secs, value);
    if (key == "scripts.enabled") return assignBool(scripts.enabled, value);
    if (key == "scripts.directory") return assignText(scripts.directory, value);
    if (key == "scripts.timeout_secs") return assignNumber(scripts.timeout_secs, value);
    if (key == "gui.theme") return assignChoice(gui.theme, value, kThemes);
    if (key == "gui.density") return assignChoice(gui.density, value, kDensities);
    if (key == "gui.drawing") return assignChoice(gui.drawing, value, kDrawings);
    if (key == "gui.on_close") return assignChoice(gui.on_close, value, kCloseActions);
    if (key == "gui.font_family") return assignText(gui.font_family, value);
    if (key == "gui.font_size") return assignFontSize(gui.font_size, value);
    if (key == "gui.log_font_family") return assignText(gui.log_font_family, value);
    return assignFontSize(gui.log_font_size, value);  // gui.log_font_size, the last one
}

}  // namespace

std::expected<std::string, Error> getConfigValue(const Config& config, std::string_view key) {
    const auto name = canonical(key);
    if (!name) return std::unexpected(name.error());
    const General& general = config.general;
    const Download& download = config.download;
    const Network& network = config.network;
    const Scripts& scripts = config.scripts;
    const Gui& gui = config.gui;
    if (*name == "general.language") return general.language;
    if (*name == "general.theme") return general.theme;
    if (*name == "general.skip_download_preview") return boolText(general.skip_download_preview);
    if (*name == "download.default_directory") return download.default_directory;
    if (*name == "download.max_concurrent") return std::to_string(download.max_concurrent);
    if (*name == "download.max_concurrent_per_folder") return optionalText(download.max_concurrent_per_folder);
    if (*name == "download.parallel_folder_count") return optionalText(download.parallel_folder_count);
    if (*name == "download.retry_count") return std::to_string(download.retry_count);
    if (*name == "download.retry_delay_secs") return std::to_string(download.retry_delay_secs);
    if (*name == "download.user_agent") return download.user_agent;
    if (*name == "download.claim_wait_ms") return std::to_string(download.claim_wait_ms);
    if (*name == "download.referrer.policy") {
        return std::string(kPolicies[static_cast<size_t>(download.referrer.policy)]);
    }
    if (*name == "download.referrer.custom") return download.referrer.custom;
    if (*name == "network.connect_timeout_secs") return std::to_string(network.connect_timeout_secs);
    if (*name == "network.request_timeout_secs") return std::to_string(network.request_timeout_secs);
    if (*name == "scripts.enabled") return boolText(scripts.enabled);
    if (*name == "scripts.directory") return scripts.directory;
    if (*name == "scripts.timeout_secs") return std::to_string(scripts.timeout_secs);
    if (*name == "gui.theme") return gui.theme;
    if (*name == "gui.density") return gui.density;
    if (*name == "gui.drawing") return gui.drawing;
    if (*name == "gui.on_close") return gui.on_close;
    if (*name == "gui.font_family") return gui.font_family;
    if (*name == "gui.font_size") return std::to_string(gui.font_size);
    if (*name == "gui.log_font_family") return gui.log_font_family;
    return std::to_string(gui.log_font_size);  // gui.log_font_size, the last one
}

std::expected<void, Error> setConfigValue(Config& config, std::string_view key, std::string_view value) {
    const auto name = canonical(key);
    if (!name) return std::unexpected(name.error());
    if (const auto assigned = assign(config, *name, value); !assigned) {
        return std::unexpected(Error{std::format("invalid value for {}: {}", *name, assigned.error().message)});
    }
    return {};
}

std::expected<void, Error> setFolderValue(Folder& folder, std::string_view key, std::string_view value) {
    const auto set_flag = [&](auto& target) {
        bool flag = false;
        return assignBool(flag, value).transform([&] { target = flag; });
    };
    if (key == "auto_date_directory") return set_flag(folder.auto_date_directory);
    if (key == "auto_start_downloads") return set_flag(folder.auto_start_downloads);
    if (key == "scripts_enabled") return set_flag(folder.scripts_enabled);
    if (key == "max_concurrent") {
        uint32_t number = 0;
        return assignNumber(number, value).transform([&] { folder.max_concurrent = number; });
    }
    if (key == "user_agent") {
        folder.user_agent = std::string(value);
        return {};
    }
    return std::unexpected(Error{std::format(
            "Unknown configuration key: {}. Valid keys: auto_date_directory, auto_start_downloads, max_concurrent, "
            "scripts_enabled, user_agent",
            key)});
}

}  // namespace dwso
