//! The commands of the window: one list for the toolbar, the menus and the
//! keys, which of them can run for the current selection, and what each one
//! does. Pure: a command is decided from the snapshot, the rows that the list
//! shows and the selection, so the button, the menu item and the key cannot
//! disagree, and a test can run every rule without a window.

use crate::download::task::DownloadStatus;
use crate::gui::selection::Selection;
use crate::gui::view::rows_of;
use crate::ui::intent::{Intent, Reorder};
use crate::ui::queue_view::QueueView;
use crate::ui::snapshot::{Row, Snapshot};
use uuid::Uuid;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum UiCommand {
    AddDialog,
    Paste,
    NewFolder,
    OpenSettings,
    Quit,
    Undo,
    Edit,
    CopyUrl,
    OpenFolder,
    Delete,
    MoveUp,
    MoveDown,
    MoveTop,
    MoveBottom,
    SelectAll,
    ClearSelection,
    ToggleDetails,
    ToggleLog,
    Toggle,
    Retry,
    ResumeAll,
    PauseAll,
    Shortcuts,
    About,
    StartFolder,
    StopFolder,
    DeleteFolderTasks,
    ClearHistory,
}

impl UiCommand {
    pub const ALL: [UiCommand; 28] = [
        Self::AddDialog,
        Self::Paste,
        Self::NewFolder,
        Self::OpenSettings,
        Self::Quit,
        Self::Undo,
        Self::Edit,
        Self::CopyUrl,
        Self::OpenFolder,
        Self::Delete,
        Self::MoveUp,
        Self::MoveDown,
        Self::MoveTop,
        Self::MoveBottom,
        Self::SelectAll,
        Self::ClearSelection,
        Self::ToggleDetails,
        Self::ToggleLog,
        Self::Toggle,
        Self::Retry,
        Self::ResumeAll,
        Self::PauseAll,
        Self::Shortcuts,
        Self::About,
        Self::StartFolder,
        Self::StopFolder,
        Self::DeleteFolderTasks,
        Self::ClearHistory,
    ];

    /// The id of the label in the message files. A menu adds an ellipsis to
    /// the label of a command for which [`Self::opens_dialog`] is true.
    pub const fn label_id(self) -> &'static str {
        match self {
            Self::AddDialog => "gui-cmd-add",
            Self::Paste => "gui-cmd-paste",
            Self::NewFolder => "gui-cmd-new-folder",
            Self::OpenSettings => "gui-cmd-settings",
            Self::Quit => "gui-cmd-quit",
            Self::Undo => "gui-cmd-undo",
            Self::Edit => "gui-cmd-edit",
            Self::CopyUrl => "gui-cmd-copy-url",
            Self::OpenFolder => "gui-cmd-open-folder",
            Self::Delete => "gui-cmd-delete",
            Self::MoveUp => "gui-cmd-move-up",
            Self::MoveDown => "gui-cmd-move-down",
            Self::MoveTop => "gui-cmd-move-top",
            Self::MoveBottom => "gui-cmd-move-bottom",
            Self::SelectAll => "gui-cmd-select-all",
            Self::ClearSelection => "gui-cmd-clear-selection",
            Self::ToggleDetails => "gui-details",
            Self::ToggleLog => "gui-log",
            Self::Toggle => "gui-cmd-toggle",
            Self::Retry => "gui-cmd-retry",
            Self::ResumeAll => "gui-cmd-resume-all",
            Self::PauseAll => "gui-cmd-pause-all",
            Self::Shortcuts => "gui-cmd-shortcuts",
            Self::About => "gui-cmd-about",
            Self::StartFolder => "gui-cmd-start-folder",
            Self::StopFolder => "gui-cmd-stop-folder",
            Self::DeleteFolderTasks => "gui-cmd-delete-all",
            Self::ClearHistory => "gui-cmd-clear-history",
        }
    }

    /// Whether the command asks something in a dialog before it acts. The
    /// list of shortcuts and the information about the program only tell, so
    /// their labels have no ellipsis.
    pub const fn opens_dialog(self) -> bool {
        matches!(
            self,
            Self::AddDialog
                | Self::OpenSettings
                | Self::Edit
                | Self::Delete
                | Self::DeleteFolderTasks
        )
    }

    fn reorder(self) -> Option<Reorder> {
        match self {
            Self::MoveUp => Some(Reorder::Up),
            Self::MoveDown => Some(Reorder::Down),
            Self::MoveTop => Some(Reorder::Top),
            Self::MoveBottom => Some(Reorder::Bottom),
            _ => None,
        }
    }
}

/// What a command does once it runs. The view carries it out, so that this
/// module needs no window.
#[derive(Debug)]
pub enum Effect {
    /// The command cannot run for this selection.
    None,
    Intent(Intent),
    Paste,
    /// Asks the window to end. What that means depends on the settings, so the
    /// window decides.
    Close,
    /// Opens a dialog, for the part of the window that has them.
    Dialog(UiCommand),
    SelectAll,
    ClearSelection,
    ToggleDetails,
    ToggleLog,
    /// Puts this text on the clipboard.
    Copy(String),
}

/// The id of the label of the submenu that moves the selected downloads to
/// another folder. It is no command: its target is one of the folders.
pub const CHANGE_FOLDER_LABEL: &str = "gui-change-folder";

/// The row with `id`, if the list shows it.
fn find(rows: &[Row], id: Option<Uuid>) -> Option<&Row> {
    let id = id?;
    rows.iter().find(|row| row.id == id)
}

/// Whether `cmd` can run for `selection` in the list that `selection` belongs
/// to. The rules are those of the engine, which skips what it cannot act on;
/// a command that would change nothing is disabled. Each rule names the
/// function that it follows.
pub fn enabled(cmd: UiCommand, snapshot: &Snapshot, selection: &Selection) -> bool {
    enabled_for(
        cmd,
        snapshot,
        rows_of(snapshot, selection.view()),
        selection,
    )
}

/// [`enabled`] for the rows that the list shows, which are fewer than the
/// rows of History while a search is typed.
pub fn enabled_for(
    cmd: UiCommand,
    snapshot: &Snapshot,
    rows: &[Row],
    selection: &Selection,
) -> bool {
    use UiCommand::*;
    // Only a folder holds downloads of the queue. A row of History is a copy
    // that the engine finds neither to start nor to move nor to delete.
    let in_folder = matches!(selection.view(), QueueView::Folder(_));
    let selected = || rows.iter().filter(|row| selection.contains(row.id));
    let any_selected = || selected().next().is_some();
    match cmd {
        // Always possible.
        AddDialog | Paste | NewFolder | OpenSettings | Quit | ToggleDetails | ToggleLog
        | Shortcuts | About => true,
        // `Session::resume_all` and `Session::pause_all` act on whatever
        // matches (paused and failed downloads, downloads in flight) and do
        // nothing otherwise; the engine refuses neither. They stay enabled,
        // as the mock draws them.
        ResumeAll | PauseAll => true,
        // `Session::undo_delete` takes the newest batch of the stack and does
        // nothing when it is empty.
        Undo => snapshot.undo_batches > 0,
        // `queue_ops::toggle_tasks`: if the reference (the focus) is in flight,
        // the targets in flight are paused, else the targets that are
        // Pending, Paused or Error are started.
        Toggle => {
            in_folder && {
                let reference_in_flight =
                    find(rows, selection.focus()).is_some_and(|r| r.in_flight);
                if reference_in_flight {
                    selected().any(|row| row.in_flight)
                } else {
                    selected().any(|row| {
                        matches!(
                            row.status,
                            DownloadStatus::Pending
                                | DownloadStatus::Paused
                                | DownloadStatus::Error
                        )
                    })
                }
            }
        }
        // `queue_ops::retry_tasks` starts the targets whose status is Error.
        Retry => in_folder && selected().any(|row| row.status == DownloadStatus::Error),
        // `queue_ops::delete_tasks` removes any target of the queue.
        Delete => in_folder && any_selected(),
        // `TuiApp::open_item_editor`: not in History, and the fields come from
        // the focused row, which must be one of the selected rows: the editor
        // then shows the values of a row that it changes.
        Edit => {
            in_folder && find(rows, selection.focus()).is_some_and(|row| selection.contains(row.id))
        }
        // The URL is in the row, and `save_path_of` of the controller finds
        // a task in the queue and in History.
        CopyUrl | OpenFolder => any_selected(),
        // `Session::reorder_folder` moves a target past a row that is not a
        // target; with none, the count of moved rows is 0 and nothing happens.
        MoveUp | MoveTop => {
            in_folder
                && rows
                    .windows(2)
                    .any(|pair| selection.contains(pair[1].id) && !selection.contains(pair[0].id))
        }
        MoveDown | MoveBottom => {
            in_folder
                && rows
                    .windows(2)
                    .any(|pair| selection.contains(pair[0].id) && !selection.contains(pair[1].id))
        }
        SelectAll => !rows.is_empty(),
        ClearSelection => !selection.is_empty(),
        // `FolderQueue::get_pending_tasks`, which `start_folder_tasks` starts:
        // the tasks whose status is Pending. A task that waits for a slot has
        // the status Downloading and is not one.
        StartFolder => in_folder && rows.iter().any(|row| row.status == DownloadStatus::Pending),
        // `DownloadManager::pause_in_flight` for the folder.
        StopFolder => in_folder && rows.iter().any(|row| row.in_flight),
        // `queue_ops::delete_folder_tasks` removes every task of the folder.
        DeleteFolderTasks => in_folder && !rows.is_empty(),
        // `Session::clear_history` clears the whole history, whatever is shown.
        ClearHistory => !snapshot.history.is_empty(),
    }
}

/// What `cmd` does now. `rows` are the rows that the list shows at this
/// moment: the selection is read against them, so an id whose row is gone is
/// dropped, and the targets are in the order of the queue, not of the set.
pub fn effect(cmd: UiCommand, snapshot: &Snapshot, rows: &[Row], selection: &Selection) -> Effect {
    if !enabled_for(cmd, snapshot, rows, selection) {
        return Effect::None;
    }
    let targets = selection.targets(rows);
    // The focus decides between starting and pausing; it is no reference once
    // its row is gone.
    let reference = find(rows, selection.focus()).map(|row| row.id);
    let folder = match selection.view() {
        QueueView::Folder(id) => Some(id.clone()),
        QueueView::History => None,
    };
    if let Some(to) = cmd.reorder() {
        return Effect::Intent(Intent::Reorder { targets, to });
    }
    match cmd {
        UiCommand::AddDialog
        | UiCommand::OpenSettings
        | UiCommand::Edit
        | UiCommand::Delete
        | UiCommand::Shortcuts
        | UiCommand::About
        | UiCommand::DeleteFolderTasks => Effect::Dialog(cmd),
        UiCommand::Paste => Effect::Paste,
        UiCommand::NewFolder => Effect::Intent(Intent::CreateFolder),
        UiCommand::Quit => Effect::Close,
        UiCommand::Undo => Effect::Intent(Intent::UndoDelete),
        UiCommand::CopyUrl => Effect::Copy(
            rows.iter()
                .filter(|row| selection.contains(row.id))
                .map(|row| row.url.as_str())
                .collect::<Vec<_>>()
                .join("\n"),
        ),
        // The row that the user clicked last, if it is selected; else the first.
        UiCommand::OpenFolder => {
            let id = reference
                .filter(|id| targets.contains(id))
                .or_else(|| targets.first().copied());
            id.map_or(Effect::None, |id| Effect::Intent(Intent::OpenFolder(id)))
        }
        UiCommand::SelectAll => Effect::SelectAll,
        UiCommand::ClearSelection => Effect::ClearSelection,
        UiCommand::ToggleDetails => Effect::ToggleDetails,
        UiCommand::ToggleLog => Effect::ToggleLog,
        UiCommand::Toggle => Effect::Intent(Intent::Toggle { reference, targets }),
        UiCommand::Retry => Effect::Intent(Intent::Retry(targets)),
        UiCommand::ResumeAll => Effect::Intent(Intent::ResumeAll),
        UiCommand::PauseAll => Effect::Intent(Intent::PauseAll),
        UiCommand::StartFolder => {
            folder.map_or(Effect::None, |id| Effect::Intent(Intent::StartFolder(id)))
        }
        UiCommand::StopFolder => {
            folder.map_or(Effect::None, |id| Effect::Intent(Intent::StopFolder(id)))
        }
        UiCommand::ClearHistory => Effect::Intent(Intent::ClearHistory),
        UiCommand::MoveUp | UiCommand::MoveDown | UiCommand::MoveTop | UiCommand::MoveBottom => {
            Effect::None
        }
    }
}

/// Whether "Change folder" can offer folders for `selection`: only a folder
/// holds downloads that can move, and there must be another folder to go to.
/// Moving needs rows, as `Session::change_folder` moves the targets.
pub fn change_folder_enabled(snapshot: &Snapshot, rows: &[Row], selection: &Selection) -> bool {
    matches!(selection.view(), QueueView::Folder(_))
        && snapshot.folders.len() > 1
        && rows.iter().any(|row| selection.contains(row.id))
}

/// Moves the selected downloads to `folder`. Nothing happens for the folder
/// they are in, for a folder that is gone, or for a selection that cannot move.
pub fn change_folder(
    snapshot: &Snapshot,
    rows: &[Row],
    selection: &Selection,
    folder: &str,
) -> Effect {
    let current = matches!(selection.view(), QueueView::Folder(id) if id == folder);
    if current
        || !snapshot.folders.iter().any(|f| f.id == folder)
        || !change_folder_enabled(snapshot, rows, selection)
    {
        return Effect::None;
    }
    Effect::Intent(Intent::ChangeFolder {
        targets: selection.targets(rows),
        folder: folder.to_string(),
    })
}

/// The rows of `folder`, if it exists.
fn folder_rows<'a>(snapshot: &'a Snapshot, folder: &str) -> Option<&'a [Row]> {
    snapshot
        .folders
        .iter()
        .find(|f| f.id == folder)
        .map(|f| f.rows.as_slice())
}

/// [`enabled_for`] for a command of the menu of `folder`, which is not the
/// folder that is shown. The rules are the same ones, applied to its rows.
pub fn folder_enabled(cmd: UiCommand, snapshot: &Snapshot, folder: &str) -> bool {
    folder_rows(snapshot, folder).is_some_and(|rows| {
        let selection = Selection::new(QueueView::Folder(folder.to_string()));
        enabled_for(cmd, snapshot, rows, &selection)
    })
}

/// [`effect`] for a command of the menu of `folder`. A folder that is gone
/// gives nothing.
pub fn folder_effect(cmd: UiCommand, snapshot: &Snapshot, folder: &str) -> Effect {
    match folder_rows(snapshot, folder) {
        Some(rows) => effect(
            cmd,
            snapshot,
            rows,
            &Selection::new(QueueView::Folder(folder.to_string())),
        ),
        None => Effect::None,
    }
}
