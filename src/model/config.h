#ifndef DWSO_MODEL_CONFIG_H_
#define DWSO_MODEL_CONFIG_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The settings of config.toml. The names and the order of the members are those of the keys in the file.

namespace dwso {

// The User-Agent that is sent unless a task or a folder sets another.
inline constexpr std::string_view kDefaultUserAgent =
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36";

// A folder with this name is added whenever there is none.
inline constexpr std::string_view kDefaultFolderName = "default";

enum class ReferrerPolicy { None, SameAsUrl, UrlPath, UrlOrigin, Custom };

struct Referrer {
    ReferrerPolicy policy = ReferrerPolicy::None;
    std::string custom{};

    bool operator==(const Referrer&) const = default;
};

struct General {
    std::string language = "en";
    std::string theme = "classic";
    bool skip_download_preview = true;

    bool operator==(const General&) const = default;
};

struct Download {
    std::string default_directory{};
    uint32_t max_concurrent = 3;
    std::optional<uint32_t> max_concurrent_per_folder = std::nullopt;
    std::optional<uint32_t> parallel_folder_count = std::nullopt;
    uint32_t retry_count = 3;
    uint64_t retry_delay_secs = 5;
    std::string user_agent{kDefaultUserAgent};
    Referrer referrer{};
    uint64_t claim_wait_ms = 2000;  // 0 means 2000

    bool operator==(const Download&) const = default;
};

// 0 means no limit.
struct Network {
    uint64_t connect_timeout_secs = 30;
    uint64_t request_timeout_secs = 300;

    bool operator==(const Network&) const = default;
};

struct Scripts {
    bool enabled = true;
    std::string directory = "scripts";
    uint64_t timeout_secs = 30;  // 0 means no limit
    std::optional<double> heap_limit_factor = std::nullopt;
    std::map<std::string, bool> files{};

    bool operator==(const Scripts&) const = default;
};

enum class ThemeChoice { System, Light, Dark };
enum class Density { Compact, Comfortable };
// Whether the window is drawn by software or by the graphics card.
enum class Drawing { Software, Gpu };
enum class OnClose { Exit, Ask, Tray };

// The values are kept as the file has them, so that a typo does not stop the start. They are corrected by the
// accessors, which give the default for an unknown choice and limit a font size to 8 to 32.
struct Gui {
    std::string theme = "system";
    std::string density = "comfortable";
    std::string drawing = "software";
    std::string on_close = "exit";
    std::string font_family{};
    uint32_t font_size = 13;
    std::string log_font_family{};
    uint32_t log_font_size = 12;

    bool operator==(const Gui&) const = default;

    ThemeChoice themeChoice() const;
    Density densityChoice() const;
    Drawing drawingChoice() const;
    OnClose onCloseChoice() const;
    uint32_t fontSize() const;
    uint32_t logFontSize() const;
};

// What is unset is taken from the application-wide settings.
struct Folder {
    std::string name{};
    std::string save_path{};
    bool auto_date_directory = false;
    bool auto_start_downloads = false;
    bool prevent_duplicate_url = false;
    std::optional<bool> scripts_enabled = std::nullopt;
    std::optional<std::map<std::string, bool>> script_files = std::nullopt;
    std::optional<uint32_t> max_concurrent = std::nullopt;
    std::optional<std::string> user_agent = std::nullopt;
    std::optional<Referrer> referrer = std::nullopt;
    std::map<std::string, std::string> default_headers{};

    bool operator==(const Folder&) const = default;
};

struct Config {
    General general{};
    Download download{};
    Network network{};
    Scripts scripts{};
    Gui gui{};
    std::map<std::string, std::vector<std::string>> keybindings{};
    std::map<std::string, Folder> folders{};

    bool operator==(const Config&) const = default;
};

// The defaults, without any folder.
Config defaultConfig(std::string default_directory);

// A rule between settings that a configuration breaks.
struct ConfigProblem {
    enum class Kind {
        Concurrency,    // per folder times active folders is above the total
        HeapLimit,      // scripts.heap_limit_factor is out of range
        FolderScripts,  // a folder enables scripts that the application has off
        FolderLimit     // the limit of a folder is above the total
    };

    Kind kind = Kind::Concurrency;
    std::string folder{};  // the key, of a problem of a folder
    std::string text{};
};

// Every problem of the configuration; none if it is valid.
std::vector<ConfigProblem> configProblems(const Config& config);
// The texts of configProblems.
std::vector<std::string> validateConfig(const Config& config);

// What differs from what the accessors of `gui` give, one line for each setting, for the log.
std::vector<std::string> lookProblems(const Gui& gui);

}  // namespace dwso

#endif  // DWSO_MODEL_CONFIG_H_
