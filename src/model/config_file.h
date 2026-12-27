#ifndef DWSO_MODEL_CONFIG_FILE_H_
#define DWSO_MODEL_CONFIG_FILE_H_

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/error.h"
#include "model/config.h"

namespace dwso {

// Reads and validates the text of config.toml. Keys that are absent get their defaults, with `default_directory` as
// that of the key of the same name. `source` names the text in error messages.
std::expected<Config, Error> decodeConfig(std::string_view text, std::string_view source,
                                          std::string_view default_directory);

// The text of config.toml, always laid out in the same way. Comments and unknown keys of an earlier file are not kept.
// Does not validate.
std::expected<std::string, Error> encodeConfig(const Config& config);

// The word for the policy in config.toml.
std::string_view referrerPolicyName(ReferrerPolicy policy);

// config.toml of one config directory, which must exist. A file that did not load is never overwritten by `save`.
// Used by one owner; not thread-safe.
class ConfigFile {
public:
    ConfigFile(std::filesystem::path path, std::string default_directory)
        : path_(std::move(path)), default_directory_(std::move(default_directory)) {}

    // A missing file gives the defaults. When no folder is named `default`, one is added and the file is saved, so
    // that the folder keeps its key. A file that cannot be used gives the defaults with such a folder and sets
    // `error`.
    Config load(const std::function<void()>& before_create = {});

    // Reads the file again, for a configuration that is in use. Nothing stands in for a file that cannot be used, and a
    // missing file is an error and is not made. After a file that cannot be read or used, `save` is refused until a
    // load or reload succeeds, so that a file that is being edited is not overwritten. A missing file leaves `save`
    // allowed, because there is nothing to overwrite. A folder `default` is added and saved as by `load`.
    std::expected<Config, Error> reload();

    // Why the last load or reload could not use the file.
    const std::optional<std::string>& error() const { return error_; }
    // Why the last load or reload could not save the folder it added.
    const std::optional<std::string>& saveError() const { return save_error_; }

    // Validates and writes. Refuses before the first load and after a failed load or reload.
    std::expected<void, Error> save(const Config& config);
    // Like `save`, but also after a failed load, for a configuration that does not come from this file. Ends the
    // refusal of `save`.
    std::expected<void, Error> replace(const Config& config);

private:
    Config unusable(std::string cause);

    std::filesystem::path path_;
    std::string default_directory_;
    // Set from the start, because a file that was not read must not be overwritten either.
    std::optional<std::string> error_ = "it has not been read yet";
    std::optional<std::string> save_error_ = std::nullopt;
};

}  // namespace dwso

#endif  // DWSO_MODEL_CONFIG_FILE_H_
