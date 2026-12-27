#include "tui/view/menu.h"

#include <algorithm>
#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "base/utf.h"
#include "contract/translator.h"
#include "tui/look.h"

namespace dwso::tui {
namespace {

// Between the name of a command and its key.
constexpr int kKeyGap = 2;

}  // namespace

std::vector<MenuEntry> menuEntries(const Menu& menu, const QueueView& view, const Snapshot& snapshot,
                                   const KeyBindings& bindings) {
    const Translator& t = *snapshot.translator;
    std::vector<MenuEntry> entries;
    const auto add = [&](std::optional<Command> command, std::string key, char32_t letter = 0) {
        MenuEntry entry{.command = command, .key = std::move(key), .letter = letter};
        entry.label = t.text(command ? commandTextId(*command) : "gui-change-folder");
        if (!command || opensDialog(*command)) entry.label += "…";
        // A binding wins over a fixed key, which then runs nothing.
        if (letter != 0 && !bindings.resolve(KeyContext::Menu, {.code = KeyCode::Character, .character = letter})) {
            appendUtf8(entry.key, letter);
        }
        entries.push_back(std::move(entry));
    };

    if (const auto* row = std::get_if<RowTarget>(&menu.target)) {
        add(Command::Toggle, bindings.label(KeyAction::ToggleDownload));
        add(Command::Retry, bindings.label(KeyAction::RetryDownload));
        add(Command::Delete, bindings.label(KeyAction::DeleteDownload));
        add(std::nullopt, {}, U'f');
        add(Command::Edit, bindings.label(KeyAction::EditItem));
        add(Command::CopyUrl, {}, U'c');
        add(Command::OpenFolder, {}, U'o');
        QueueView acting = view;
        acting.selection = row->acting;
        for (MenuEntry& entry : entries) {
            entry.enabled =
                    entry.command ? canRun(*entry.command, acting, snapshot) : canChangeFolder(acting, snapshot);
        }
    } else if (const auto* folder = std::get_if<FolderTarget>(&menu.target)) {
        add(Command::StartFolder, bindings.label(KeyAction::ToggleDownload));
        add(Command::StopFolder, {}, U'p');
        add(Command::DeleteFolderTasks, bindings.label(KeyAction::DeleteDownload));
        for (MenuEntry& entry : entries) entry.enabled = canRunIn(folder->folder, *entry.command, snapshot);
    } else {
        add(Command::ClearHistory, {}, U'c');
        entries.front().enabled = canRun(Command::ClearHistory, view, snapshot);
    }
    return entries;
}

bool menuAlive(const Menu& menu, const QueueView& view, const Snapshot& snapshot) {
    if (const auto* row = std::get_if<RowTarget>(&menu.target)) {
        return std::ranges::any_of(shownRows(snapshot, view), [row](const Row* one) { return one->id == row->row; });
    }
    if (const auto* folder = std::get_if<FolderTarget>(&menu.target)) {
        return std::ranges::find(snapshot.folders, folder->folder, &FolderEntry::id) != snapshot.folders.end();
    }
    return true;
}

void stepMenu(Menu& menu, std::span<const MenuEntry> entries, int direction) {
    const auto size = static_cast<int>(entries.size());
    int at = menu.highlight ? static_cast<int>(*menu.highlight) : (direction > 0 ? -1 : size);
    for (at += direction; at >= 0 && at < size; at += direction) {
        if (entries[static_cast<size_t>(at)].enabled) {
            menu.highlight = static_cast<size_t>(at);
            return;
        }
    }
}

std::optional<size_t> entryOf(std::span<const MenuEntry> entries, KeyAction action) {
    for (size_t i = 0; i < entries.size(); ++i) {
        const std::optional<Command> command = entries[i].command;
        if (!command) continue;
        const bool runs = (action == KeyAction::ToggleDownload &&
                           (*command == Command::Toggle || *command == Command::StartFolder)) ||
                          (action == KeyAction::RetryDownload && *command == Command::Retry) ||
                          (action == KeyAction::DeleteDownload &&
                           (*command == Command::Delete || *command == Command::DeleteFolderTasks)) ||
                          (action == KeyAction::EditItem && *command == Command::Edit);
        if (runs) return i;
    }
    return std::nullopt;
}

void drawMenu(ftxui::Screen& screen, const Menu& menu, std::span<const MenuEntry> entries, const Area& room, Anchor at,
              std::vector<Hit>& hits) {
    int label_width = 0;
    int key_width = 0;
    for (const MenuEntry& entry : entries) {
        label_width = std::max(label_width, ftxui::string_width(entry.label));
        key_width = std::max(key_width, ftxui::string_width(entry.key));
    }
    const int width = label_width + (key_width > 0 ? kKeyGap + key_width : 0) + kCardFrame;
    Area area{.width = std::min(width, room.width),
              .height = std::min(static_cast<int>(entries.size()) + 2, room.height)};
    area.x = at.x + area.width <= room.width ? at.x
             : at.x - area.width >= 0        ? at.x - area.width
                                             : std::max(0, room.width - area.width);
    area.y = at.below + area.height <= room.height ? at.below
             : at.above - area.height >= 0         ? at.above - area.height
                                                   : std::max(0, room.height - area.height);

    const int inner = area.width - kCardFrame;
    const int seen = area.height - 2;
    const int top = scrolledTo(0, menu.highlight ? static_cast<int>(*menu.highlight) : 0, seen);
    ftxui::Elements lines;
    for (size_t i = 0; i < entries.size(); ++i) {
        const MenuEntry& entry = entries[i];
        const int keys = std::min(key_width, inner);
        ftxui::Element line = cell(padded(entry.label, inner - keys) + rightAligned(entry.key, keys), inner);
        if (!entry.enabled) {
            line = look::muted(std::move(line));
        } else if (menu.highlight == i) {
            line = look::cursor(std::move(line), true);
        }
        lines.push_back(std::move(line));
    }
    drawCard(screen, area, {}, lines, top);
    addCardHits(hits, screen, area);
    for (int line = 0; line < seen && top + line < static_cast<int>(entries.size()); ++line) {
        if (inner <= 0) break;
        hits.push_back({.box = boxOf({.x = area.x + 1, .y = area.y + 1 + line, .width = area.width - 2, .height = 1}),
                        .what = hit::OfEntry{.index = static_cast<size_t>(top + line)}});
    }
}

}  // namespace dwso::tui
