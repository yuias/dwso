#include "ui/keys.h"

#include <algorithm>

namespace dwso {

std::optional<Command> commandFor(const KeyEvent& event) {
    const auto found = std::ranges::find_if(kShortcuts, [&event](const Shortcut& one) {
        return one.key == event.key && one.ctrl == event.ctrl && one.alt == event.alt && one.shift == event.shift;
    });
    if (found == kShortcuts.end()) return std::nullopt;
    return found->command;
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
