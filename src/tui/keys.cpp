#include "tui/keys.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/lowercase.h"
#include "base/utf.h"

namespace dwso {
namespace {

constexpr unsigned in(KeyContext context) { return 1U << static_cast<unsigned>(context); }

constexpr unsigned kNormal = in(KeyContext::Normal);
constexpr unsigned kSettings = in(KeyContext::Settings);
constexpr unsigned kMenu = in(KeyContext::Menu);
constexpr unsigned kDialog = in(KeyContext::Dialog);
constexpr unsigned kHelp = in(KeyContext::Help);

constexpr std::array<std::string_view, 5> kContextNames{"Normal", "Settings", "Menu", "Dialog", "Help"};

struct Action {
    std::string_view name;  // in [keybindings]; existing configurations have it, so it stays
    // In the warning of a conflict. The order of these names decides which action keeps a key that two claim.
    std::string_view title;
    std::array<std::string_view, 2> keys;  // by default
    unsigned contexts;
};

// In the order of KeyAction.
constexpr std::array<Action, kKeyActionCount> kActions{{
        {"move_up", "MoveUp", {"k", "Up"}, kNormal | kSettings | kMenu | kDialog | kHelp},
        {"move_down", "MoveDown", {"j", "Down"}, kNormal | kSettings | kMenu | kDialog | kHelp},
        {"move_to_top", "MoveToTop", {"g", "Home"}, kNormal | kSettings | kDialog | kHelp},
        {"move_to_bottom", "MoveToBottom", {"G", "End"}, kNormal | kSettings | kDialog | kHelp},
        {"page_up", "PageUp", {"Ctrl+u"}, kNormal | kSettings | kDialog | kHelp},
        {"page_down", "PageDown", {"Ctrl+d"}, kNormal | kSettings | kDialog | kHelp},
        {"focus_next_pane", "FocusNextPane", {"Tab"}, kNormal | kSettings},
        {"focus_prev_pane", "FocusPrevPane", {"BackTab"}, kNormal | kSettings},
        {"focus_left", "FocusLeft", {"h", "Left"}, kNormal | kSettings},
        {"focus_right", "FocusRight", {"l", "Right"}, kNormal | kSettings},
        {"select_item", "SelectItem", {"Enter"}, kNormal | kSettings | kMenu | kDialog},
        {"toggle_selection", "ToggleSelection", {"Space"}, kNormal | kSettings},
        {"select_all", "SelectAll", {"V"}, kNormal},
        {"deselect_all", "DeselectAll", {"Escape"}, kNormal},
        {"add_download", "AddDownload", {"a"}, kNormal | kSettings},
        {"delete_download", "DeleteDownload", {"d"}, kNormal | kSettings | kMenu},
        {"toggle_download", "ToggleDownload", {"s"}, kNormal | kMenu},
        {"retry_download", "RetryDownload", {"r"}, kNormal | kMenu},
        {"resume_all", "ResumeAll", {"S"}, kNormal},
        {"pause_all", "PauseAll", {"P"}, kNormal},
        {"open_context_menu", "OpenContextMenu", {"m"}, kNormal},
        {"edit_item", "EditItem", {"e"}, kNormal | kMenu},
        {"toggle_details", "ToggleDetails", {"i"}, kNormal},
        {"cycle_details_position", "CycleDetailsPosition", {"D"}, kNormal},
        {"open_search", "OpenSearch", {"/"}, kNormal},
        {"open_help", "OpenHelp", {"?"}, kNormal | kHelp},
        {"open_settings", "OpenSettings", {"x"}, kNormal | kSettings},
        {"switch_folder", "SwitchFolder", {"F"}, kNormal},
        {"quit", "Quit", {"q", "Ctrl+c"}, kNormal},
        {"undo", "Undo", {"Ctrl+z"}, kNormal},
        {"back", "Back", {"Escape", "q"}, kSettings | kMenu | kDialog | kHelp},
        {"confirm_yes", "ConfirmYes", {"y"}, kDialog},
        {"confirm_no", "ConfirmNo", {"n"}, kDialog},
        // Also bound on the main screen, see build().
        {"reload_config", "ReloadConfig", {"R"}, kSettings},
}};

struct Named {
    std::string_view name;  // lowercase
    KeyCode code;
};

constexpr auto kNamedKeys = std::to_array<Named>({
        {"enter", KeyCode::Enter},
        {"return", KeyCode::Enter},
        {"tab", KeyCode::Tab},
        {"backtab", KeyCode::BackTab},
        {"esc", KeyCode::Escape},
        {"escape", KeyCode::Escape},
        {"backspace", KeyCode::Backspace},
        {"up", KeyCode::Up},
        {"down", KeyCode::Down},
        {"left", KeyCode::Left},
        {"right", KeyCode::Right},
        {"home", KeyCode::Home},
        {"end", KeyCode::End},
        {"pageup", KeyCode::PageUp},
        {"pagedown", KeyCode::PageDown},
        {"delete", KeyCode::Delete},
        {"del", KeyCode::Delete},
        {"insert", KeyCode::Insert},
        {"ins", KeyCode::Insert},
        {"f1", KeyCode::F1},
        {"f2", KeyCode::F2},
        {"f3", KeyCode::F3},
        {"f4", KeyCode::F4},
        {"f5", KeyCode::F5},
        {"f6", KeyCode::F6},
        {"f7", KeyCode::F7},
        {"f8", KeyCode::F8},
        {"f9", KeyCode::F9},
        {"f10", KeyCode::F10},
        {"f11", KeyCode::F11},
        {"f12", KeyCode::F12},
});

// As it is shown, in the order of KeyCode after Character.
constexpr std::array<std::string_view, 27> kShownNames{
        "Enter", "Tab", "Shift+Tab", "Esc",      "Backspace", "Up",     "Down", "Left", "Right",
        "Home",  "End", "PageUp",    "PageDown", "Delete",    "Insert", "F1",   "F2",   "F3",
        "F4",    "F5",  "F6",        "F7",       "F8",        "F9",     "F10",  "F11",  "F12",
};
static_assert(kShownNames.size() == static_cast<size_t>(KeyCode::F12));

std::string shownKey(const KeyPress& key) {
    std::string text;
    if (key.ctrl) text += "Ctrl+";
    if (key.alt) text += "Alt+";
    if (key.shift) text += "Shift+";
    if (key.code != KeyCode::Character) {
        text += kShownNames[static_cast<size_t>(key.code) - 1];
    } else if (key.character == U' ') {
        text += "Space";
    } else {
        appendUtf8(text, key.character);
    }
    return text;
}

using KeyTest = bool (*)(const KeyPress&);

// Keys that a console in escape sequence mode does not send, or sends as it sends another key.
constexpr auto kNotReported = std::to_array<KeyTest>({
        // A shifted character arrives as that character, without Shift.
        [](const KeyPress& key) { return key.code == KeyCode::Character && key.shift; },
        // These arrive as Tab and Enter.
        [](const KeyPress& key) { return key.ctrl && (key.character == U'i' || key.character == U'm'); },
        // Ctrl with a digit or a sign, such as `[`, which is Escape, and Ctrl+Shift with a letter.
        [](const KeyPress& key) {
            return key.ctrl && key.code == KeyCode::Character && key.character != U' ' &&
                   (key.character < U'a' || key.character > U'z');
        },
        [](const KeyPress& key) {
            return (key.code == KeyCode::Enter || key.code == KeyCode::Backspace) && (key.ctrl || key.alt || key.shift);
        },
        // Ctrl+Space arrives as NUL, which no other key sends.
        [](const KeyPress& key) { return key.character == U' ' && (key.alt || key.shift); },
});

// A terminal may or may not report Shift where the key or the character already says it.
KeyPress normalized(KeyPress key) {
    if (key.code == KeyCode::Tab && key.shift) key.code = KeyCode::BackTab;
    const bool lowercase = key.character >= U'a' && key.character <= U'z';
    if (key.code == KeyCode::BackTab || (key.code == KeyCode::Character && !lowercase)) key.shift = false;
    return key;
}

}  // namespace

std::optional<KeyPress> parseKey(std::string_view text) {
    std::string_view rest = trimWhiteSpace(text);
    KeyPress key{};
    for (size_t plus = rest.find('+'); plus != std::string_view::npos; plus = rest.find('+')) {
        const std::string modifier = toLowercase(rest.substr(0, plus));
        if (modifier == "ctrl" || modifier == "control") {
            key.ctrl = true;
        } else if (modifier == "alt") {
            key.alt = true;
        } else if (modifier == "shift") {
            key.shift = true;
        } else {
            return std::nullopt;
        }
        rest.remove_prefix(plus + 1);
    }

    rest = trimWhiteSpace(rest);
    if (rest.empty()) return std::nullopt;
    const std::string name = toLowercase(rest);
    if (name == "space") {
        key.character = U' ';
    } else if (const auto named = std::ranges::find(kNamedKeys, name, &Named::name); named != kNamedKeys.end()) {
        key.code = named->code;
    } else {
        size_t end = 0;
        key.character = decodeUtf8(rest, end);
        if (end != rest.size()) return std::nullopt;
    }

    // Shift+Tab is BackTab. Other shifted keys keep Shift here, so that "Shift+A" is not "A".
    if (key.code == KeyCode::Tab && key.shift) key.code = KeyCode::BackTab;
    if (key.code == KeyCode::BackTab) key.shift = false;
    return key;
}

KeyBindings::Built KeyBindings::build(const Table& table) {
    Built built;
    std::array<std::vector<std::string>, kKeyActionCount> keys;
    for (size_t i = 0; i < kKeyActionCount; ++i) {
        for (const std::string_view key : kActions[i].keys) {
            if (!key.empty()) keys[i].emplace_back(key);
        }
    }
    for (const auto& [name, configured] : table) {
        const auto action = std::ranges::find(kActions, name, &Action::name);
        if (action == kActions.end()) {
            built.warnings.push_back(std::format("Ignoring unknown keybinding action '{}'", name));
        } else {
            keys[static_cast<size_t>(action - kActions.begin())] = configured;
        }
    }

    std::array<size_t, kKeyActionCount> order{};
    std::iota(order.begin(), order.end(), size_t{0});
    std::ranges::sort(order, {}, [](size_t i) { return kActions[i].title; });

    for (const size_t i : order) {
        const Action& action = kActions[i];
        for (const std::string& text : keys[i]) {
            const std::optional<KeyPress> key = parseKey(text);
            if (!key) {
                built.warnings.push_back(
                        std::format("Ignoring invalid key '{}' for keybinding action '{}'", text, action.name));
                continue;
            }
            built.bindings.labels_[i].push_back(shownKey(*key));
            if (std::ranges::any_of(kNotReported, [&key](KeyTest test) { return test(*key); })) {
                built.warnings.push_back(std::format(
                        "Key '{}' for keybinding action '{}' cannot be reported by a terminal", text, action.name));
            }
            for (size_t context = 0; context < kContextNames.size(); ++context) {
                if ((action.contexts & in(static_cast<KeyContext>(context))) == 0) continue;
                const auto [bound, added] = built.bindings.actions_.try_emplace(
                        {static_cast<KeyContext>(context), *key}, static_cast<KeyAction>(i));
                const auto other = static_cast<size_t>(bound->second);
                if (added || other == i) continue;
                built.warnings.push_back(std::format(
                        "Keybinding conflict in {} context: '{}' is bound to both {} and {}; keeping {}",
                        kContextNames[context], text, kActions[other].title, action.title, kActions[other].title));
            }
        }
    }

    // The main screen needs to reload after an edit of the file, so it gets the keys of reload_config that nothing else
    // has there.
    for (const std::string& text : keys[static_cast<size_t>(KeyAction::ReloadConfig)]) {
        if (const std::optional<KeyPress> key = parseKey(text)) {
            built.bindings.actions_.try_emplace({KeyContext::Normal, *key}, KeyAction::ReloadConfig);
        }
    }
    return built;
}

std::optional<KeyAction> KeyBindings::resolve(KeyContext context, KeyPress key) const {
    key = normalized(key);
    if (const auto bound = actions_.find({context, key}); bound != actions_.end()) return bound->second;
    // A configuration cannot keep the user in a menu or a dialog.
    if (context != KeyContext::Normal && key == KeyPress{.code = KeyCode::Escape}) return KeyAction::Back;
    return std::nullopt;
}

std::string KeyBindings::label(KeyAction action) const {
    const std::vector<std::string>& all = labels(action);
    return all.empty() ? std::string() : all.front();
}

const std::vector<std::string>& KeyBindings::labels(KeyAction action) const {
    return labels_[static_cast<size_t>(action)];
}

}  // namespace dwso
