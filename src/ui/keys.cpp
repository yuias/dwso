#include "ui/keys.h"

#include <algorithm>
#include <string_view>

namespace dwso {
namespace {

// Of the keys that a shortcut uses.
std::string_view keyName(Key key) {
    switch (key) {
        case Key::N: return "N";
        case Key::V: return "V";
        case Key::Q: return "Q";
        case Key::Z: return "Z";
        case Key::C: return "C";
        case Key::A: return "A";
        case Key::Comma: return ",";
        case Key::Delete: return "Delete";
        case Key::Up: return "Up";
        case Key::Down: return "Down";
        case Key::Escape: return "Esc";
        case Key::Space: return "Space";
        case Key::F1: return "F1";
        case Key::F2: return "F2";
        default: return {};
    }
}

}  // namespace

std::optional<Command> commandFor(const KeyEvent& event) {
    const auto found = std::ranges::find_if(kShortcuts, [&event](const Shortcut& one) {
        return one.key == event.key && one.ctrl == event.ctrl && one.alt == event.alt && one.shift == event.shift;
    });
    if (found == kShortcuts.end()) return std::nullopt;
    return found->command;
}

std::string shortcutLabel(Command command) {
    const auto found = std::ranges::find(kShortcuts, command, &Shortcut::command);
    if (found == kShortcuts.end()) return {};
    std::string label;
    if (found->ctrl) label += "Ctrl+";
    if (found->alt) label += "Alt+";
    if (found->shift) label += "Shift+";
    label += keyName(found->key);
    return label;
}

std::optional<Step> stepFor(const KeyEvent& event, size_t page) {
    if (event.ctrl || event.alt) return std::nullopt;
    const auto rows = static_cast<ptrdiff_t>(page);
    switch (event.key) {
        case Key::Up: return Step{.rows = -1};
        case Key::Down: return Step{.rows = 1};
        case Key::PageUp: return Step{.rows = -rows};
        case Key::PageDown: return Step{.rows = rows};
        case Key::Home: return Step{.kind = Step::Kind::First};
        case Key::End: return Step{.kind = Step::Kind::Last};
        default: return std::nullopt;
    }
}

}  // namespace dwso
