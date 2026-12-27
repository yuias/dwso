#ifndef DWSO_TUI_KEYS_H_
#define DWSO_TUI_KEYS_H_

#include <array>
#include <compare>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The keys of the terminal interface and what [keybindings] of config.toml binds them to.

namespace dwso {

enum class KeyCode {
    Character,
    Enter,
    Tab,
    BackTab,
    Escape,
    Backspace,
    Up,
    Down,
    Left,
    Right,
    Home,
    End,
    PageUp,
    PageDown,
    Delete,
    Insert,
    F1,
    F2,
    F3,
    F4,
    F5,
    F6,
    F7,
    F8,
    F9,
    F10,
    F11,
    F12
};

struct KeyPress {
    KeyCode code{};
    char32_t character = 0;  // of KeyCode::Character
    bool ctrl = false;
    bool alt = false;
    bool shift = false;

    auto operator<=>(const KeyPress&) const = default;
};

// In the order of the documentation.
enum class KeyAction {
    MoveUp,
    MoveDown,
    MoveToTop,
    MoveToBottom,
    PageUp,
    PageDown,
    FocusNextPane,
    FocusPrevPane,
    FocusLeft,
    FocusRight,
    SelectItem,
    ToggleSelection,
    SelectAll,
    DeselectAll,
    AddDownload,
    DeleteDownload,
    ToggleDownload,
    RetryDownload,
    ResumeAll,
    PauseAll,
    OpenContextMenu,
    EditItem,
    ToggleDetails,
    CycleDetailsPosition,
    OpenSearch,
    OpenHelp,
    OpenSettings,
    SwitchFolder,
    Quit,
    Undo,
    Back,
    ConfirmYes,
    ConfirmNo,
    ReloadConfig
};

inline constexpr size_t kKeyActionCount = static_cast<size_t>(KeyAction::ReloadConfig) + 1;

// Where a key is pressed, so that one key can mean different things on the main screen, in a menu and in a dialog.
enum class KeyContext { Normal, Settings, Menu, Dialog, Help };

// A key as it is written in config.toml, such as "Ctrl+j", "PageUp" or "G". Nothing when the text is no key.
std::optional<KeyPress> parseKey(std::string_view text);

class KeyBindings {
public:
    using Table = std::map<std::string, std::vector<std::string>>;
    struct Built;

    // The defaults, with each action that the table names bound to the keys of the table instead.
    static Built build(const Table& table);

    std::optional<KeyAction> resolve(KeyContext context, KeyPress key) const;
    // The first key of the action that parses, as it is shown; empty when there is none.
    std::string label(KeyAction action) const;
    // All keys of the action that parse, as they are shown.
    const std::vector<std::string>& labels(KeyAction action) const;

private:
    std::map<std::pair<KeyContext, KeyPress>, KeyAction> actions_;
    std::array<std::vector<std::string>, kKeyActionCount> labels_;
};

struct KeyBindings::Built {
    KeyBindings bindings{};
    std::vector<std::string> warnings{};  // for the log
};

}  // namespace dwso

#endif  // DWSO_TUI_KEYS_H_
