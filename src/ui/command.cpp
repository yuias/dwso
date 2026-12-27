#include "ui/command.h"

#include <algorithm>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/uuid.h"
#include "contract/intent.h"
#include "contract/notice.h"

namespace dwso {
namespace {

bool anySelected(const std::vector<const Row*>& rows, const Selection& selection, auto matches) {
    return std::ranges::any_of(rows, [&](const Row* row) { return selection.contains(row->id) && matches(*row); });
}

bool anySelected(const std::vector<const Row*>& rows, const Selection& selection) {
    return anySelected(rows, selection, [](const Row&) { return true; });
}

const Row* findRow(const std::vector<const Row*>& rows, const std::optional<Uuid>& id) {
    const auto found = std::ranges::find_if(rows, [&id](const Row* row) { return row->id == id; });
    return found == rows.end() ? nullptr : *found;
}

// Whether a selected row has a row that is not selected before it, or with `down` after it, which it can move past.
bool canMove(const std::vector<const Row*>& rows, const Selection& selection, bool down) {
    for (size_t i = 1; i < rows.size(); ++i) {
        const bool before = selection.contains(rows[i - 1]->id);
        const bool after = selection.contains(rows[i]->id);
        if (down ? before && !after : after && !before) return true;
    }
    return false;
}

}  // namespace

std::string_view commandTextId(Command command) {
    switch (command) {
        case Command::AddDialog: return "gui-cmd-add";
        case Command::Paste: return "gui-cmd-paste";
        case Command::NewFolder: return "gui-cmd-new-folder";
        case Command::OpenSettings: return "gui-cmd-settings";
        case Command::Quit: return "gui-cmd-quit";
        case Command::Undo: return "gui-cmd-undo";
        case Command::Edit: return "gui-cmd-edit";
        case Command::CopyUrl: return "gui-cmd-copy-url";
        case Command::OpenFolder: return "gui-cmd-open-folder";
        case Command::Delete: return "gui-cmd-delete";
        case Command::MoveUp: return "gui-cmd-move-up";
        case Command::MoveDown: return "gui-cmd-move-down";
        case Command::MoveTop: return "gui-cmd-move-top";
        case Command::MoveBottom: return "gui-cmd-move-bottom";
        case Command::SelectAll: return "gui-cmd-select-all";
        case Command::ClearSelection: return "gui-cmd-clear-selection";
        case Command::ToggleDetails: return "gui-details";
        case Command::ToggleLog: return "gui-log";
        case Command::Toggle: return "gui-cmd-toggle";
        case Command::Retry: return "gui-cmd-retry";
        case Command::ResumeAll: return "gui-cmd-resume-all";
        case Command::PauseAll: return "gui-cmd-pause-all";
        case Command::Shortcuts: return "gui-cmd-shortcuts";
        case Command::About: return "gui-cmd-about";
        case Command::StartFolder: return "gui-cmd-start-folder";
        case Command::StopFolder: return "gui-cmd-stop-folder";
        case Command::DeleteFolderTasks: return "gui-cmd-delete-all";
        case Command::ClearHistory: return "gui-cmd-clear-history";
    }
    return {};
}

bool opensDialog(Command command) {
    return command == Command::AddDialog || command == Command::OpenSettings || command == Command::Edit ||
           command == Command::Delete || command == Command::DeleteFolderTasks;
}

bool canRun(Command command, const ViewState& state, const Snapshot& snapshot) {
    // Only a folder holds downloads of the queue. A row of History is a copy that can be neither started, moved nor
    // deleted.
    const bool in_folder = !state.history;
    const Selection& selection = state.selection;
    // Made only for the rules that look at rows: a searched History is costly to filter.
    const auto rows = [&] { return shownRows(snapshot, state); };

    switch (command) {
        // Its answer opens the settings on the new folder, which they do not show yet.
        case Command::NewFolder: return false;
        case Command::OpenSettings:
        case Command::Shortcuts:
        case Command::About: return true;
        case Command::Delete: return in_folder && anySelected(rows(), selection);
        case Command::DeleteFolderTasks: return in_folder && !rows().empty();
        // Links need a folder to go to, and there is none before the first snapshot.
        case Command::AddDialog:
        case Command::Paste: return !state.folder.empty();
        // The fields show the focused row, which must be one of those that the dialog changes.
        case Command::Edit: {
            const std::optional<Uuid> focus = selection.focus();
            return in_folder && focus && selection.contains(*focus) && findRow(rows(), focus) != nullptr;
        }
        // Resume and pause all do nothing where nothing matches, and are not refused.
        case Command::Quit:
        case Command::ToggleDetails:
        case Command::ToggleLog:
        case Command::ResumeAll:
        case Command::PauseAll: return true;
        case Command::Undo: return snapshot.undo_batches > 0;
        case Command::Toggle: {
            if (!in_folder) return false;
            // The focused row decides: while it has a run the selected runs are paused, else the others are started.
            const std::vector<const Row*> shown = rows();
            const Row* const reference = findRow(shown, selection.focus());
            if (reference != nullptr && reference->in_flight) {
                return anySelected(shown, selection, [](const Row& row) { return row.in_flight; });
            }
            return anySelected(shown, selection, [](const Row& row) {
                return row.status == DownloadStatus::Pending || row.status == DownloadStatus::Paused ||
                       row.status == DownloadStatus::Error;
            });
        }
        case Command::Retry:
            return in_folder &&
                   anySelected(rows(), selection, [](const Row& row) { return row.status == DownloadStatus::Error; });
        // A download of History has a URL and a folder on disk as well.
        case Command::CopyUrl:
        case Command::OpenFolder: return anySelected(rows(), selection);
        case Command::MoveUp:
        case Command::MoveTop: return in_folder && canMove(rows(), selection, false);
        case Command::MoveDown:
        case Command::MoveBottom: return in_folder && canMove(rows(), selection, true);
        case Command::SelectAll: return !rows().empty();
        case Command::ClearSelection: return selection.size() > 0;
        // A download that waits for a slot is Downloading already and is not started again.
        case Command::StartFolder:
            return in_folder &&
                   std::ranges::any_of(rows(), [](const Row* row) { return row->status == DownloadStatus::Pending; });
        case Command::StopFolder:
            return in_folder && std::ranges::any_of(rows(), [](const Row* row) { return row->in_flight; });
        // All of History, whatever the search shows.
        case Command::ClearHistory: return !snapshot.history.empty();
    }
    return false;
}

bool run(Command command, ViewState& state, const Snapshot& snapshot, WindowHost& host) {
    if (!canRun(command, state, snapshot)) return true;
    state.notice.reset();

    // The selection is read against the rows that are there now, in their order; a row that is gone is left out.
    const std::vector<const Row*> rows = shownRows(snapshot, state);
    std::vector<Uuid> ids;
    ids.reserve(rows.size());
    for (const Row* row : rows) ids.push_back(row->id);
    std::vector<Uuid> targets = state.selection.targets(ids);
    std::optional<Uuid> focus = state.selection.focus();
    if (findRow(rows, focus) == nullptr) focus.reset();
    const auto reorder = [&](ReorderTo to) { host.send(intent::Reorder{.targets = std::move(targets), .to = to}); };

    switch (command) {
        case Command::AddDialog:
        case Command::NewFolder:
        case Command::OpenSettings:
        case Command::Edit:
        case Command::Delete:
        case Command::Shortcuts:
        case Command::About:
        case Command::DeleteFolderTasks:
        case Command::Quit: return false;
        case Command::Paste: {
            std::expected<UrlInput, ClipboardError> input = host.readUrls();
            if (input) {
                host.send(intent::Register{.input = std::move(*input), .folder = state.folder});
            } else if (input.error() == ClipboardError::InUse) {
                state.notice = notice::ClipboardBusy{};
            } else {
                state.notice = notice::ClipboardTooLarge{};
            }
            break;
        }
        case Command::Undo: host.send(intent::UndoDelete{}); break;
        case Command::CopyUrl: {
            std::string urls;
            for (const Row* row : rows) {
                if (!state.selection.contains(row->id)) continue;
                if (!urls.empty()) urls += '\n';
                urls += row->url;
            }
            if (!host.writeClipboard(urls)) state.notice = notice::ClipboardBusy{};
            break;
        }
        case Command::OpenFolder: {
            // Of the row that was clicked last, if it is selected; else of the first.
            const bool focused = focus && state.selection.contains(*focus);
            host.send(intent::OpenFolder{.id = focused ? *focus : targets.front()});
            break;
        }
        case Command::MoveUp: reorder(ReorderTo::Up); break;
        case Command::MoveDown: reorder(ReorderTo::Down); break;
        case Command::MoveTop: reorder(ReorderTo::Top); break;
        case Command::MoveBottom: reorder(ReorderTo::Bottom); break;
        case Command::SelectAll: state.selection.selectAll(ids); break;
        case Command::ClearSelection: state.selection.clear(); break;
        case Command::ToggleDetails: state.panes.details = !state.panes.details; break;
        case Command::ToggleLog: state.panes.log = !state.panes.log; break;
        case Command::Toggle: host.send(intent::Toggle{.reference = focus, .targets = std::move(targets)}); break;
        case Command::Retry: host.send(intent::Retry{.targets = std::move(targets)}); break;
        case Command::ResumeAll: host.send(intent::ResumeAll{}); break;
        case Command::PauseAll: host.send(intent::PauseAll{}); break;
        case Command::StartFolder: host.send(intent::StartFolder{.folder = state.folder}); break;
        case Command::StopFolder: host.send(intent::StopFolder{.folder = state.folder}); break;
        case Command::ClearHistory: host.send(intent::ClearHistory{}); break;
    }
    return true;
}

bool canRunIn(const std::string& folder, Command command, const Snapshot& snapshot) {
    const auto found = std::ranges::find(snapshot.folders, folder, &FolderEntry::id);
    if (found == snapshot.folders.end()) return false;
    switch (command) {
        case Command::StartFolder:
            return std::ranges::any_of(found->rows,
                                       [](const Row& row) { return row.status == DownloadStatus::Pending; });
        case Command::StopFolder: return std::ranges::any_of(found->rows, &Row::in_flight);
        case Command::DeleteFolderTasks: return !found->rows.empty();
        // New folder needs the settings, which the window does not have yet.
        default: return false;
    }
}

bool runIn(const std::string& folder, Command command, ViewState& state, const Snapshot& snapshot, WindowHost& host) {
    if (!canRunIn(folder, command, snapshot)) return true;
    state.notice.reset();
    if (command == Command::StartFolder) {
        host.send(intent::StartFolder{.folder = folder});
    } else if (command == Command::StopFolder) {
        host.send(intent::StopFolder{.folder = folder});
    } else {
        return false;
    }
    return true;
}

bool canChangeFolder(const ViewState& state, const Snapshot& snapshot) {
    return !state.history && snapshot.folders.size() > 1 && anySelected(shownRows(snapshot, state), state.selection);
}

void changeFolder(const std::string& folder, ViewState& state, const Snapshot& snapshot, WindowHost& host) {
    if (state.folder == folder || !canChangeFolder(state, snapshot) ||
        std::ranges::find(snapshot.folders, folder, &FolderEntry::id) == snapshot.folders.end()) {
        return;
    }
    state.notice.reset();
    std::vector<Uuid> ids;
    for (const Row* row : shownRows(snapshot, state)) ids.push_back(row->id);
    host.send(intent::ChangeFolder{.targets = state.selection.targets(ids), .folder = folder});
}

}  // namespace dwso
