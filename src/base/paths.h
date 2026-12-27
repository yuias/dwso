#ifndef DWSO_BASE_PATHS_H_
#define DWSO_BASE_PATHS_H_

#include <expected>
#include <filesystem>
#include <optional>
#include <utility>

#include "base/error.h"

namespace dwso {

struct ConfigDirLookup;

// The directory of the configuration, as an absolute path, and the files in it.
class ConfigDir {
public:
    const std::filesystem::path& path() const { return path_; }
    std::filesystem::path configFile() const { return path_ / "config.toml"; }
    std::filesystem::path queueFile() const { return path_ / "queue.json"; }
    std::filesystem::path logsDir() const { return path_ / "logs"; }

private:
    friend std::expected<ConfigDir, Error> resolveConfigDir(const ConfigDirLookup& lookup);
    explicit ConfigDir(std::filesystem::path path) : path_(std::move(path)) {}

    std::filesystem::path path_;
};

// What the search of the config directory starts from. The caller fills it, so that tests do not depend on the
// environment of the process.
struct ConfigDirLookup {
    std::optional<std::filesystem::path> override_dir = std::nullopt;  // --config
    std::optional<std::filesystem::path> environment = std::nullopt;   // DWSO_CONFIG_DIR
    std::optional<std::filesystem::path> program = std::nullopt;       // path of the running program
    std::optional<std::filesystem::path> home = std::nullopt;
    std::optional<std::filesystem::path> user_config = std::nullopt;
};

// Makes the path absolute and removes `.`, `..` and trailing separators. A path that begins with `\\?\` is not
// given to Windows: only its text is changed. `..` never removes the drive or the share, and the root of one keeps its
// separator.
std::expected<std::filesystem::path, Error> cleanAbsolutePath(const std::filesystem::path& path);

// Whether two paths have the same parts: `/` equals `\`, trailing and repeated separators do
// not count, and `.` counts only at the start of a relative path. Case counts, except that of a drive letter.
bool samePath(const std::filesystem::path& left, const std::filesystem::path& right);

// The first of: `override_dir`; `environment` if it is an existing directory; `config` beside the program;
// `.config/dwso` in the home; `dwso` in the user's configuration directory; and `.config/dwso` in the home, when there
// is none. The directory is created.
std::expected<ConfigDir, Error> resolveConfigDir(const ConfigDirLookup& lookup);

}  // namespace dwso

#endif  // DWSO_BASE_PATHS_H_
