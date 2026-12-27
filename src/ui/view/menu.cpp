#include "ui/view/menu.h"

#include <algorithm>
#include <charconv>
#include <string_view>
#include <utility>

#include "ui/keys.h"
#include "ui/parts.h"

namespace dwso {
namespace {

enum class Special { Separator, ChangeFolder };
using Entry = std::variant<Command, Special>;

using enum Command;
constexpr Special kSeparator = Special::Separator;
constexpr Special kChangeFolder = Special::ChangeFolder;

constexpr std::array<Entry, 7> kFile = {AddDialog, Paste, NewFolder, kSeparator, OpenSettings, kSeparator, Quit};
constexpr std::array<Entry, 15> kEdit = {Undo,          kSeparator, Edit,       CopyUrl,   OpenFolder,
                                         kChangeFolder, Delete,     kSeparator, MoveUp,    MoveDown,
                                         MoveTop,       MoveBottom, kSeparator, SelectAll, ClearSelection};
constexpr std::array<Entry, 2> kView = {ToggleDetails, ToggleLog};
constexpr std::array<Entry, 5> kRun = {Toggle, Retry, kSeparator, ResumeAll, PauseAll};
constexpr std::array<Entry, 2> kHelp = {Shortcuts, About};
constexpr std::array<Entry, 9> kRow = {Toggle,  Retry,      kSeparator, Edit,  kChangeFolder,
                                       CopyUrl, OpenFolder, kSeparator, Delete};
constexpr std::array<Entry, 6> kFolder = {StartFolder, StopFolder, kSeparator,
                                          NewFolder,   kSeparator, DeleteFolderTasks};
constexpr std::array<Entry, 1> kHistory = {ClearHistory};

constexpr std::array<std::string_view, kMenuBarItems> kBarLabels = {"gui-menu-file", "gui-menu-edit", "gui-menu-view",
                                                                    "gui-menu-run", "gui-menu-help"};

std::span<const Entry> entriesOf(const MenuKind& kind) {
    if (const auto* bar = std::get_if<MenuBarItem>(&kind)) {
        switch (*bar) {
            case MenuBarItem::File: return kFile;
            case MenuBarItem::Edit: return kEdit;
            case MenuBarItem::View: return kView;
            case MenuBarItem::Run: return kRun;
            case MenuBarItem::Help: return kHelp;
        }
    }
    if (std::holds_alternative<RowMenu>(kind)) return kRow;
    if (std::holds_alternative<FolderMenu>(kind)) return kFolder;
    return kHistory;
}

std::optional<size_t> indexOf(const ElementId& id) {
    size_t index = 0;
    const char* const last = id.key.data() + id.key.size();
    const auto [stopped, error] = std::from_chars(id.key.data(), last, index);
    if (error != std::errc{} || stopped != last) return std::nullopt;
    return index;
}

// Another menu of the bar in the place of the one that is open.
void switchTo(Menu& menu, MenuBarItem item, bool keyboard, const ViewState& state, const Snapshot& snapshot) {
    menu = Menu{.kind = item};
    refreshMenu(menu, state, snapshot);
    if (keyboard) stepPanel(menu.panel, Key::Home);
}

void openFolders(Menu& menu, const ViewState& state, const Snapshot& snapshot) {
    if (menu.folders) return;
    menu.folders.emplace();
    refreshMenu(menu, state, snapshot);
}

// Where a menu of a right click goes along one axis: after the pointer, else before it, and inside the room.
float fit(float start, float length, float low, float high) {
    if (start + length <= high) return start;
    if (start - length >= low) return start - length;
    return std::max(low, high - length);
}

}  // namespace

bool menuAlive(const Menu& menu, const ViewState& state, const Snapshot& snapshot) {
    if (const auto* row = std::get_if<RowMenu>(&menu.kind)) {
        return std::ranges::any_of(shownRows(snapshot, state), [row](const Row* one) { return one->id == row->row; });
    }
    if (const auto* folder = std::get_if<FolderMenu>(&menu.kind)) {
        return std::ranges::find(snapshot.folders, folder->folder, &FolderEntry::id) != snapshot.folders.end();
    }
    return true;
}

void refreshMenu(Menu& menu, const ViewState& state, const Snapshot& snapshot) {
    const Translator& t = *snapshot.translator;
    const bool alive = menuAlive(menu, state, snapshot);
    const bool change = alive && canChangeFolder(state, snapshot);
    const auto* const folder = std::get_if<FolderMenu>(&menu.kind);
    const auto* const bar = std::get_if<MenuBarItem>(&menu.kind);
    const bool view = bar != nullptr && *bar == MenuBarItem::View;

    menu.panel.lines.clear();
    for (const Entry& entry : entriesOf(menu.kind)) {
        PanelLine line;
        if (const Command* command = std::get_if<Command>(&entry)) {
            line.label = t.text(commandTextId(*command));
            if (opensDialog(*command)) line.label += "\u2026";
            line.key = shortcutLabel(*command);
            if (view) line.mark = *command == ToggleDetails ? state.panes.details : state.panes.log;
            line.enabled = alive && (folder != nullptr ? canRunIn(folder->folder, *command, snapshot)
                                                       : canRun(*command, state, snapshot));
        } else if (std::get<Special>(entry) == kSeparator) {
            line.separator = true;
            line.enabled = false;
        } else {
            line.label = t.text("gui-change-folder");
            line.enabled = change;
            line.submenu = true;
        }
        menu.panel.lines.push_back(std::move(line));
    }

    if (!menu.folders) return;
    // The highlight stays on its folder when the list of the folders changes.
    std::optional<std::string> highlighted;
    if (menu.folders->highlight && *menu.folders->highlight < menu.folder_ids.size()) {
        highlighted = menu.folder_ids[*menu.folders->highlight];
    }
    menu.folders->lines.clear();
    menu.folders->highlight.reset();
    menu.folder_ids.clear();
    for (const FolderEntry& entry : snapshot.folders) {
        if (highlighted == entry.id) menu.folders->highlight = menu.folder_ids.size();
        menu.folders->lines.push_back(
                {.label = entry.name, .mark = !state.history && state.folder == entry.id, .enabled = change});
        menu.folder_ids.push_back(entry.id);
    }
}

std::array<float, kMenuBarItems> menuBarLabels(Frame& frame) {
    std::array<float, kMenuBarItems> widths{};
    for (size_t i = 0; i < kMenuBarItems; ++i) {
        widths[i] = frame.text.get(frame.snapshot.translator->text(kBarLabels[i]), frame.look.body).width();
    }
    return widths;
}

void drawMenuBar(Frame& frame, std::span<const Rect> items, std::optional<MenuBarItem> open, bool faint) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    for (size_t i = 0; i < items.size(); ++i) {
        const Rect& item = items[i];
        const ElementId id{.kind = "menu-bar", .key = std::to_string(i)};
        const std::string label = frame.snapshot.translator->text(kBarLabels[i]);
        if (open == static_cast<MenuBarItem>(i) || frame.pressed(id)) {
            frame.canvas.fillRect(item, p.press, sizes.radius_md);
            frame.canvas.strokeRect(item, p.muted, sizes.hairline, sizes.radius_md);
        } else if (frame.hovered(id)) {
            frame.canvas.fillRect(item, p.hover, sizes.radius_md);
        }
        parts::text(frame, label, frame.look.body, faint ? p.faint : p.text, item, parts::Align::Center);
        frame.add({.id = id, .rect = item, .role = Role::MenuItem, .name = label});
    }
}

void drawMenu(Frame& frame, const Rect& room, std::span<const Rect> bar, Menu& menu) {
    const tokens::Sizes& sizes = frame.look.sizes;
    const float right = room.x + room.width;
    const float bottom = room.y + room.height;
    Rect rect{.width = sizes.menu_width, .height = panelHeight(menu.panel.lines, sizes)};
    if (const auto* item = std::get_if<MenuBarItem>(&menu.kind)) {
        const Rect& anchor = bar[static_cast<size_t>(*item)];
        rect.x = std::max(room.x, std::min(anchor.x, right - rect.width));
        // Below its item, which is a little higher than the room begins; a menu that is too low moves up.
        rect.y = anchor.y + anchor.height + sizes.menu_drop;
        if (rect.y + rect.height > bottom) rect.y = std::max(room.y, bottom - rect.height);
        rect.height = std::min(rect.height, bottom - rect.y);
    } else {
        rect.height = std::min(rect.height, room.height);
        rect.x = fit(menu.at.x, rect.width, room.x, right);
        rect.y = fit(menu.at.y, rect.height, room.y, bottom);
    }

    std::optional<size_t> parent;
    if (menu.folders) {
        const auto found = std::ranges::find_if(menu.panel.lines, &PanelLine::submenu);
        if (found != menu.panel.lines.end()) parent = static_cast<size_t>(found - menu.panel.lines.begin());
    }
    drawPanel(frame, rect, menu.panel, "menu", parent);
    if (!parent) return;

    // Beside its line, on the right where there is room.
    const float edge = sizes.hairline + sizes.menu_padding;
    const float line =
            rect.y + panelHeight(std::span(menu.panel.lines).first(*parent), sizes) - edge - menu.panel.scroll.y;
    Rect sub{.width = sizes.menu_width, .height = std::min(panelHeight(menu.folders->lines, sizes), room.height)};
    sub.x = rect.x + rect.width - edge + sizes.submenu_offset;
    if (sub.x + sub.width > right) sub.x = std::max(room.x, rect.x + edge - sizes.submenu_offset - sub.width);
    sub.y = std::max(room.y, std::min(line - edge, bottom - sub.height));
    drawPanel(frame, sub, *menu.folders, "submenu");
}

bool pointMenu(Menu& menu, const ElementId& id, const ViewState& state, const Snapshot& snapshot) {
    const std::optional<size_t> index = indexOf(id);
    if (!index) return false;
    if (id.kind == "menu-bar") {
        const auto item = static_cast<MenuBarItem>(*index);
        const auto* const open = std::get_if<MenuBarItem>(&menu.kind);
        if (open == nullptr || *open == item) return false;
        switchTo(menu, item, false, state, snapshot);
        return true;
    }
    if (id.kind == "submenu" && menu.folders) {
        menu.folders->highlight = index;
        menu.folders->keyboard = false;
        return true;
    }
    if (id.kind != "menu" || *index >= menu.panel.lines.size()) return false;
    menu.panel.highlight = index;
    menu.panel.keyboard = false;
    const PanelLine& line = menu.panel.lines[*index];
    if (line.enabled && line.submenu) {
        openFolders(menu, state, snapshot);
    } else if (line.enabled) {
        menu.folders.reset();
    }
    return true;
}

std::optional<MenuChoice> clickMenu(Menu& menu, const ElementId& id, const ViewState& state, const Snapshot& snapshot) {
    if (id.kind == "beside") return MenuChoice{};
    const std::optional<size_t> index = indexOf(id);
    if (!index) return std::nullopt;
    if (id.kind == "menu-bar") {
        const auto item = static_cast<MenuBarItem>(*index);
        const auto* const open = std::get_if<MenuBarItem>(&menu.kind);
        // The item of the open menu closes it, and so does any item beside a menu of a right click.
        if (open == nullptr || *open == item) return MenuChoice{};
        switchTo(menu, item, false, state, snapshot);
        return std::nullopt;
    }
    if (id.kind == "submenu") {
        if (!menu.folders || *index >= menu.folder_ids.size()) return std::nullopt;
        return MenuChoice{.move_to = menu.folder_ids[*index]};
    }
    if (id.kind != "menu" || *index >= menu.panel.lines.size()) return std::nullopt;
    const Entry& entry = entriesOf(menu.kind)[*index];
    if (const Command* command = std::get_if<Command>(&entry)) return MenuChoice{.command = *command};
    menu.panel.highlight = index;
    openFolders(menu, state, snapshot);
    return std::nullopt;
}

std::optional<MenuChoice> keyInMenu(Menu& menu, Key key, const ViewState& state, const Snapshot& snapshot) {
    const auto* const item = std::get_if<MenuBarItem>(&menu.kind);
    // The keys that move are those of the submenu while it is open.
    Panel& active = menu.folders ? *menu.folders : menu.panel;
    if (stepPanel(active, key)) return std::nullopt;

    const std::optional<size_t> at = menu.panel.highlight;
    const bool on_submenu = at && menu.panel.lines[*at].enabled && menu.panel.lines[*at].submenu;
    const auto openByKey = [&] {
        openFolders(menu, state, snapshot);
        stepPanel(*menu.folders, Key::Home);
        menu.panel.keyboard = true;
    };
    const auto neighbour = [&](size_t step) {
        const size_t next = (static_cast<size_t>(*item) + step) % kMenuBarItems;
        switchTo(menu, static_cast<MenuBarItem>(next), true, state, snapshot);
    };

    switch (key) {
        case Key::F10: return MenuChoice{};
        case Key::Escape:
            if (!menu.folders) return MenuChoice{};
            menu.folders.reset();
            break;
        case Key::Left:
            if (menu.folders) {
                menu.folders.reset();
                menu.panel.keyboard = true;
            } else if (item != nullptr) {
                neighbour(kMenuBarItems - 1);
            }
            break;
        case Key::Right:
            if (menu.folders) break;
            if (on_submenu) {
                openByKey();
            } else if (item != nullptr) {
                neighbour(1);
            }
            break;
        case Key::Enter:
        case Key::Space: {
            if (menu.folders && menu.folders->highlight) {
                const size_t folder = *menu.folders->highlight;
                if (!menu.folders->lines[folder].enabled) return MenuChoice{};
                return MenuChoice{.move_to = menu.folder_ids[folder]};
            }
            if (!at || !menu.panel.lines[*at].enabled) break;
            if (const Command* command = std::get_if<Command>(&entriesOf(menu.kind)[*at])) {
                return MenuChoice{.command = *command};
            }
            openByKey();
            break;
        }
        default: break;
    }
    return std::nullopt;
}

}  // namespace dwso
