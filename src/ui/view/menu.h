#ifndef DWSO_UI_VIEW_MENU_H_
#define DWSO_UI_VIEW_MENU_H_

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "contract/snapshot.h"
#include "contract/translator.h"
#include "front/command.h"
#include "ui/event.h"
#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/panel.h"
#include "ui/scroll.h"
#include "ui/view_state.h"

// The menu bar and the menus: the five of the bar and the three that open at a right click.

namespace dwso {

enum class MenuBarItem { File, Edit, View, Run, Help };
inline constexpr size_t kMenuBarItems = 5;

// A menu of a right click holds what was clicked, so that it acts on that and not on what is there later.
struct RowMenu {
    Uuid row{};
};
struct FolderMenu {
    std::string folder{};
};
struct HistoryMenu {};
using MenuKind = std::variant<MenuBarItem, RowMenu, FolderMenu, HistoryMenu>;

struct Menu {
    MenuKind kind;
    Point at{};  // where a menu of a right click opened
    Panel panel{};
    std::optional<Panel> folders{};  // the open submenu of Change folder
    // The folders that the lines of the submenu stand for, so that a click finds the one that was shown.
    std::vector<std::string> folder_ids{};
};

// What a click or a key in a menu chose.
struct MenuChoice {
    std::optional<Command> command{};
    std::optional<std::string> move_to{};  // a folder of the submenu
};

// Makes the lines anew from what the state and the snapshot hold now. To be called when a menu was made and before it
// is drawn.
void refreshMenu(Menu& menu, const ViewState& state, const Snapshot& snapshot);
// Whether the row or the folder that the menu was opened for is still there.
bool menuAlive(const Menu& menu, const ViewState& state, const Snapshot& snapshot);

// The widths of the labels of the menu bar.
std::array<float, kMenuBarItems> menuBarLabels(Frame& frame);
// The items at the places that the title zones have for them. `faint` draws them as text that does nothing.
void drawMenuBar(Frame& frame, std::span<const Rect> items, std::optional<MenuBarItem> open, bool faint);
// The menu and its submenu. `room` is the window below the title bar.
void drawMenu(Frame& frame, const Rect& room, std::span<const Rect> bar, Menu& menu);

// The pointer moved onto an element. True when the menu changed, which can make it a menu of another item of the bar.
bool pointMenu(Menu& menu, const ElementId& id, const ViewState& state, const Snapshot& snapshot);
// A click on an element, or a key. A result closes the menu and is what was chosen, if anything was.
std::optional<MenuChoice> clickMenu(Menu& menu, const ElementId& id, const ViewState& state, const Snapshot& snapshot);
std::optional<MenuChoice> keyInMenu(Menu& menu, Key key, const ViewState& state, const Snapshot& snapshot);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_MENU_H_
