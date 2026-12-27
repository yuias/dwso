#ifndef DWSO_MODEL_CONFIG_KEYS_H_
#define DWSO_MODEL_CONFIG_KEYS_H_

#include <array>
#include <expected>
#include <string>
#include <string_view>

#include "base/error.h"
#include "model/config.h"

// Settings addressed by a dotted key such as `download.max_concurrent`, for `config get`, `config set` and the control
// pipe. Folder settings are changed by the folder commands and keybindings by the settings screen, so neither has a
// key.

namespace dwso {

// Every key, without the two older names `download.retry_delay` and `scripts.timeout`, which are accepted too.
inline constexpr std::array<std::string_view, 26> kConfigKeys = {
        "general.language",
        "general.theme",
        "general.skip_download_preview",
        "download.default_directory",
        "download.max_concurrent",
        "download.max_concurrent_per_folder",
        "download.parallel_folder_count",
        "download.retry_count",
        "download.retry_delay_secs",
        "download.user_agent",
        "download.claim_wait_ms",
        "download.referrer.policy",
        "download.referrer.custom",
        "network.connect_timeout_secs",
        "network.request_timeout_secs",
        "scripts.enabled",
        "scripts.directory",
        "scripts.timeout_secs",
        "gui.theme",
        "gui.density",
        "gui.drawing",
        "gui.on_close",
        "gui.font_family",
        "gui.font_size",
        "gui.log_font_family",
        "gui.log_font_size",
};

// The value as `config get` prints it. An unset optional number reads as an empty text.
std::expected<std::string, Error> getConfigValue(const Config& config, std::string_view key);

// Leaves the configuration unchanged on an error. Only the type of the value is checked, and for the `gui` choices and
// sizes their range; the rules between settings are checked when the file is saved. An empty value unsets
// `download.max_concurrent_per_folder` and `download.parallel_folder_count`. The text of an error can contain the
// value.
std::expected<void, Error> setConfigValue(Config& config, std::string_view key, std::string_view value);

// The settings of a folder that `folder config` changes: `auto_date_directory`, `auto_start_downloads`,
// `scripts_enabled`, `max_concurrent` and `user_agent`. The values are read as those of setConfigValue. Leaves the
// folder unchanged on an error.
std::expected<void, Error> setFolderValue(Folder& folder, std::string_view key, std::string_view value);

}  // namespace dwso

#endif  // DWSO_MODEL_CONFIG_KEYS_H_
