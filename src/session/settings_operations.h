#ifndef DWSO_SESSION_SETTINGS_OPERATIONS_H_
#define DWSO_SESSION_SETTINGS_OPERATIONS_H_

#include <asio/awaitable.hpp>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "contract/refusal.h"
#include "engine/downloads.h"
#include "model/config.h"
#include "session/stop_flag.h"

// What the user does to the settings.

namespace dwso {

// Lays what `draft` changes of `original` over `current`, so that what was changed elsewhere meanwhile stays. Paths and
// names lose the white space around them. Gives the changed settings that count after a restart; after a refusal
// `current` is as it was.
std::expected<std::vector<AppSettingsField>, SettingsRefusal> applyDraft(Config& current, const Config& original,
                                                                         const Config& draft);

struct AppliedSettings {
    std::optional<SettingsRefusal> refusal{};  // nothing when the draft was saved
    std::vector<AppSettingsField> restart{};   // changed, and in effect after a restart
};

// The functions below are used on the engine thread. `downloads` and `stopped` outlive their coroutines, which throw
// Stopped when they resume after the flag was set.

// applyDraft on the configuration that is current where it is saved.
asio::awaitable<AppliedSettings> applySettings(Downloads& downloads, const StopFlag& stopped, Config original,
                                               Config draft);
// A new folder with the first free name `folder_<n>` and the default directory. Gives its key.
asio::awaitable<std::expected<std::string, Refusal>> createFolder(Downloads& downloads, const StopFlag& stopped);

// Why a change of the configuration was not taken, as the user is told.
Refusal refusalOf(const ConfigError& error);

}  // namespace dwso

#endif  // DWSO_SESSION_SETTINGS_OPERATIONS_H_
