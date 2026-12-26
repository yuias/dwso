#include "model/config.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dwso {
namespace {

constexpr uint32_t kSmallestFont = 8;
constexpr uint32_t kLargestFont = 32;

std::optional<ThemeChoice> parseTheme(std::string_view text) {
    if (text == "system") return ThemeChoice::System;
    if (text == "light") return ThemeChoice::Light;
    if (text == "dark") return ThemeChoice::Dark;
    return std::nullopt;
}

std::optional<Density> parseDensity(std::string_view text) {
    if (text == "compact") return Density::Compact;
    if (text == "comfortable") return Density::Comfortable;
    return std::nullopt;
}

std::optional<OnClose> parseOnClose(std::string_view text) {
    if (text == "exit") return OnClose::Exit;
    if (text == "ask") return OnClose::Ask;
    if (text == "tray") return OnClose::Tray;
    return std::nullopt;
}

// In quotes, with escapes for the characters of ASCII that need one.
std::string quoted(std::string_view text) {
    std::string result = "\"";
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '\\' || c == '"') {
            result += '\\';
            result += c;
        } else if (c == '\n') {
            result += "\\n";
        } else if (c == '\r') {
            result += "\\r";
        } else if (c == '\t') {
            result += "\\t";
        } else if (c == '\0') {
            result += "\\0";
        } else if (byte < 0x20 || byte == 0x7F) {
            std::format_to(std::back_inserter(result), "\\u{{{:x}}}", byte);
        } else {
            result += c;
        }
    }
    result += '"';
    return result;
}

}  // namespace

ThemeChoice Gui::themeChoice() const { return parseTheme(theme).value_or(ThemeChoice::System); }
Density Gui::densityChoice() const { return parseDensity(density).value_or(Density::Comfortable); }
OnClose Gui::onCloseChoice() const { return parseOnClose(on_close).value_or(OnClose::Exit); }
uint32_t Gui::fontSize() const { return std::clamp(font_size, kSmallestFont, kLargestFont); }
uint32_t Gui::logFontSize() const { return std::clamp(log_font_size, kSmallestFont, kLargestFont); }

std::vector<std::string> lookProblems(const Gui& gui) {
    std::vector<std::string> found;
    const auto unknown = [&found](std::string_view key, std::string_view value) {
        found.push_back(std::format("gui.{} = {} is unknown; the default is used", key, quoted(value)));
    };
    if (!parseTheme(gui.theme)) unknown("theme", gui.theme);
    if (!parseDensity(gui.density)) unknown("density", gui.density);
    if (!parseOnClose(gui.on_close)) unknown("on_close", gui.on_close);
    for (const auto& [key, size] :
         {std::pair("font_size", gui.font_size), std::pair("log_font_size", gui.log_font_size)}) {
        if (size < kSmallestFont || size > kLargestFont) {
            found.push_back(std::format("gui.{} = {} is outside {} to {}; the nearest size is used", key, size,
                                        kSmallestFont, kLargestFont));
        }
    }
    return found;
}

Config defaultConfig(std::string default_directory) {
    Config config;
    config.download.default_directory = std::move(default_directory);
    return config;
}

std::vector<std::string> validateConfig(const Config& config) {
    std::vector<std::string> problems;
    const Download& download = config.download;
    if (download.max_concurrent_per_folder && download.parallel_folder_count) {
        const uint32_t per_folder = *download.max_concurrent_per_folder;
        const uint32_t parallel = *download.parallel_folder_count;
        // Saturating: both values are entered by the user and have no limit of their own.
        const auto calculated = static_cast<uint32_t>(std::min<uint64_t>(uint64_t{per_folder} * parallel, UINT32_MAX));
        if (calculated > download.max_concurrent) {
            problems.push_back(std::format(
                    "concurrent download constraint violated: (max per folder: {} x max active folders: {}) = {} > max concurrent downloads: {}",
                    per_folder, parallel, calculated, download.max_concurrent));
        }
    }
    // The rounded value is the one in use, so it is the one checked. The negated range also refuses NaN.
    if (config.scripts.heap_limit_factor) {
        const double factor = std::round(*config.scripts.heap_limit_factor * 100.0) / 100.0;
        if (!(factor > 1.0 && factor <= 8.0)) {
            problems.emplace_back("scripts.heap_limit_factor must be greater than 1.0 and at most 8.0");
        }
    }
    for (const auto& [id, folder] : config.folders) {
        if (folder.scripts_enabled == true && !config.scripts.enabled) {
            problems.push_back(std::format(
                    "folder {}: cannot enable scripts when application-level scripts are disabled", quoted(id)));
        }
        if (folder.max_concurrent && *folder.max_concurrent > download.max_concurrent) {
            problems.push_back(
                    std::format("folder {}: folder max concurrent downloads exceed the application limit ({} > {})",
                                quoted(id), *folder.max_concurrent, download.max_concurrent));
        }
    }
    return problems;
}

}  // namespace dwso
