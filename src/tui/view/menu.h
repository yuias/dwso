#ifndef DWSO_TUI_VIEW_MENU_H_
#define DWSO_TUI_VIEW_MENU_H_

#include <cstddef>
#include <ftxui/screen/screen.hpp>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "contract/snapshot.h"
#include "front/command.h"
#include "front/queue_view.h"
#include "front/selection.h"
#include "tui/keys.h"
#include "tui/view/parts.h"

// The menus of a download, of a folder and of History.

namespace dwso::tui {

struct RowTarget {
    Uuid row{};
    // What the commands of the menu act on, taken when it opened: a row that goes meanwhile must not leave them to
    // the one that takes its place.
    Selection acting{};
};
struct FolderTarget {
    std::string folder{};
};
struct HistoryTarget {};

// Where a menu opens: from the column `x`, with its first line at `below`, or, when there is no room for it there, with
// its last line before `above`.
struct Anchor {
    int x = 0;
    int below = 0;
    int above = 0;
};

struct Menu {
    std::variant<RowTarget, FolderTarget, HistoryTarget> target{};
    std::optional<Anchor> at{};  // of the pointer that opened it; without one it is at the cursor
    std::optional<size_t> highlight{};
};

struct MenuEntry {
    std::optional<Command> command{};  // nothing: Change folder
    std::string label{};
    std::string key{};    // that runs it; empty when there is none
    char32_t letter = 0;  // its fixed key, if it has one
    bool enabled = false;
};

std::vector<MenuEntry> menuEntries(const Menu& menu, const QueueView& view, const Snapshot& snapshot,
                                   const KeyBindings& bindings);
// Whether the row or folder that the menu was opened for is still there.
bool menuAlive(const Menu& menu, const QueueView& view, const Snapshot& snapshot);
// Moves the highlight to the next entry that is on; it stays at the ends.
void stepMenu(Menu& menu, std::span<const MenuEntry> entries, int direction);
// The entry that the key of an action runs.
std::optional<size_t> entryOf(std::span<const MenuEntry> entries, KeyAction action);
// Over what is there, at `at` and inside `room`.
void drawMenu(ftxui::Screen& screen, const Menu& menu, std::span<const MenuEntry> entries, const Area& room, Anchor at,
              std::vector<Hit>& hits);

}  // namespace dwso::tui

#endif  // DWSO_TUI_VIEW_MENU_H_
