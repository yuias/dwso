#ifndef DWSO_UI_KEYS_H_
#define DWSO_UI_KEYS_H_

#include <array>
#include <cstddef>
#include <optional>
#include <string>

#include "front/command.h"
#include "front/selection.h"
#include "ui/event.h"

// Which keys run which command, and which move the focus.

namespace dwso {

// A key with the modifiers that must be held, no more and no less.
struct Shortcut {
    Key key;
    Command command;
    bool ctrl = false;
    bool alt = false;
    bool shift = false;
};

inline constexpr std::array<Shortcut, 14> kShortcuts = {{
        {.key = Key::N, .command = Command::AddDialog, .ctrl = true},
        {.key = Key::V, .command = Command::Paste, .ctrl = true},
        {.key = Key::Comma, .command = Command::OpenSettings, .ctrl = true},
        {.key = Key::Q, .command = Command::Quit, .ctrl = true},
        {.key = Key::Z, .command = Command::Undo, .ctrl = true},
        {.key = Key::F2, .command = Command::Edit},
        {.key = Key::C, .command = Command::CopyUrl, .ctrl = true},
        {.key = Key::Delete, .command = Command::Delete},
        {.key = Key::Up, .command = Command::MoveUp, .alt = true},
        {.key = Key::Down, .command = Command::MoveDown, .alt = true},
        {.key = Key::A, .command = Command::SelectAll, .ctrl = true},
        {.key = Key::Escape, .command = Command::ClearSelection},
        {.key = Key::Space, .command = Command::Toggle},
        {.key = Key::F1, .command = Command::Shortcuts},
}};

std::optional<Command> commandFor(const KeyEvent& event);
// The keys of a command as a menu writes them, such as `Ctrl+N`; empty for a command without a shortcut.
std::string shortcutLabel(Command command);
// Where the key moves the focus of the list or the tree, with page rows to a page. Shift extends a range and does not
// change the step; a key with Ctrl or Alt moves nothing.
std::optional<Step> stepFor(const KeyEvent& event, size_t page);

}  // namespace dwso

#endif  // DWSO_UI_KEYS_H_
