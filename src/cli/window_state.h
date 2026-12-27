#ifndef DWSO_CLI_WINDOW_STATE_H_
#define DWSO_CLI_WINDOW_STATE_H_

#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

#include "base/error.h"
#include "ui/look_tokens.h"
#include "ui/main_window.h"

// The file of the config directory with what the window is opened with next time. The position is not kept, so that
// the window cannot open where no monitor is.

namespace dwso {

inline constexpr std::string_view kWindowStateFile = "gui-state.json";

struct WindowStateFile {
    // Of the client area while the window is neither minimised nor maximised, in units of 1/96 inch.
    float width = tokens::kComfortable.page_width;
    float height = tokens::kComfortable.page_height;
    bool maximised = false;
    WindowLayout layout{};

    bool operator==(const WindowStateFile&) const = default;
};

// Never fails: a file that is missing gives the defaults, and one that cannot be read or parsed gives them and a line
// to `log`. A key that is missing has its default, an unknown one is passed over, and a value out of range is moved
// into it.
WindowStateFile loadWindowState(const std::filesystem::path& file, const std::function<void(std::string)>& log);
std::expected<void, Error> saveWindowState(const std::filesystem::path& file, const WindowStateFile& state);

}  // namespace dwso

#endif  // DWSO_CLI_WINDOW_STATE_H_
