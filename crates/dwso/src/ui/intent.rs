//! What the window asks of the core, and what the core tells the window. The
//! window only sends [`Intent`] values and draws [`UiEvent`] values, so it
//! holds no queue logic and never waits for the engine.

use crate::app::config::Config;
use crate::download::http_client::DownloadInfo;
use crate::ui::commands::CommandError;
use crate::ui::item_edit::ItemEditorState;
use crate::ui::session::AddSummary;
use crate::ui::settings_diff::SettingsError;
use crate::ui::settings_fields::ApplicationSettingsField;
use crate::ui::snapshot::Snapshot;
use crate::ui::url_source::UrlInput;
use std::path::PathBuf;
use std::sync::Arc;
use tokio::sync::mpsc::{UnboundedReceiver, UnboundedSender, unbounded_channel};
use uuid::Uuid;

/// Where rows move to, for [`Intent::Reorder`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Reorder {
    Up,
    Down,
    Top,
    Bottom,
}

/// One request of the window. The worker runs them one at a time, in the order
/// they were sent.
#[derive(Debug, Clone)]
pub enum Intent {
    SelectFolder(String),
    Focus(Option<Uuid>),
    /// One URL as typed; `expand` turns ranges such as `[1-10]` into URLs first.
    Add {
        url: String,
        referrer: String,
        expand: bool,
        folder: String,
    },
    /// A drop or a paste.
    Register {
        input: UrlInput,
        folder: String,
    },
    Preview {
        /// Tells the answer which request it belongs to.
        request: u64,
        url: String,
        referrer: String,
    },
    Toggle {
        reference: Option<Uuid>,
        targets: Vec<Uuid>,
    },
    Retry(Vec<Uuid>),
    Delete(Vec<Uuid>),
    UndoDelete,
    Reorder {
        targets: Vec<Uuid>,
        to: Reorder,
    },
    ChangeFolder {
        targets: Vec<Uuid>,
        folder: String,
    },
    EditItems(Box<ItemEditorState>),
    OpenFolder(Uuid),
    ResumeAll,
    PauseAll,
    StartFolder(String),
    StopFolder(String),
    DeleteFolderTasks(String),
    ClearHistory,
    SetMaxConcurrent(u32),
    OpenSettings,
    /// `original` is the config the dialog opened with; only its differences
    /// from `draft` are applied. `request` tells the answer which dialog and
    /// which OK it belongs to.
    ApplySettings {
        request: u64,
        original: Box<Config>,
        draft: Box<Config>,
    },
    CreateFolder,
    DeleteFolder(String),
    ReloadConfig,
    ReloadScripts,
    Quit,
}

/// [`Intent`] without its data, so a list of all of them can be checked
/// against the controls of the mock.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum IntentKind {
    SelectFolder,
    Focus,
    Add,
    Register,
    Preview,
    Toggle,
    Retry,
    Delete,
    UndoDelete,
    Reorder,
    ChangeFolder,
    EditItems,
    OpenFolder,
    ResumeAll,
    PauseAll,
    StartFolder,
    StopFolder,
    DeleteFolderTasks,
    ClearHistory,
    SetMaxConcurrent,
    OpenSettings,
    ApplySettings,
    CreateFolder,
    DeleteFolder,
    ReloadConfig,
    ReloadScripts,
    Quit,
}

impl IntentKind {
    /// Every kind, in the order of [`Intent`].
    pub const ALL: [IntentKind; 27] = [
        IntentKind::SelectFolder,
        IntentKind::Focus,
        IntentKind::Add,
        IntentKind::Register,
        IntentKind::Preview,
        IntentKind::Toggle,
        IntentKind::Retry,
        IntentKind::Delete,
        IntentKind::UndoDelete,
        IntentKind::Reorder,
        IntentKind::ChangeFolder,
        IntentKind::EditItems,
        IntentKind::OpenFolder,
        IntentKind::ResumeAll,
        IntentKind::PauseAll,
        IntentKind::StartFolder,
        IntentKind::StopFolder,
        IntentKind::DeleteFolderTasks,
        IntentKind::ClearHistory,
        IntentKind::SetMaxConcurrent,
        IntentKind::OpenSettings,
        IntentKind::ApplySettings,
        IntentKind::CreateFolder,
        IntentKind::DeleteFolder,
        IntentKind::ReloadConfig,
        IntentKind::ReloadScripts,
        IntentKind::Quit,
    ];

    /// The name in `snake_case`, as the mock writes it in `data-intent`.
    pub fn name(self) -> &'static str {
        match self {
            IntentKind::SelectFolder => "select_folder",
            IntentKind::Focus => "focus",
            IntentKind::Add => "add",
            IntentKind::Register => "register",
            IntentKind::Preview => "preview",
            IntentKind::Toggle => "toggle",
            IntentKind::Retry => "retry",
            IntentKind::Delete => "delete",
            IntentKind::UndoDelete => "undo_delete",
            IntentKind::Reorder => "reorder",
            IntentKind::ChangeFolder => "change_folder",
            IntentKind::EditItems => "edit_items",
            IntentKind::OpenFolder => "open_folder",
            IntentKind::ResumeAll => "resume_all",
            IntentKind::PauseAll => "pause_all",
            IntentKind::StartFolder => "start_folder",
            IntentKind::StopFolder => "stop_folder",
            IntentKind::DeleteFolderTasks => "delete_folder_tasks",
            IntentKind::ClearHistory => "clear_history",
            IntentKind::SetMaxConcurrent => "set_max_concurrent",
            IntentKind::OpenSettings => "open_settings",
            IntentKind::ApplySettings => "apply_settings",
            IntentKind::CreateFolder => "create_folder",
            IntentKind::DeleteFolder => "delete_folder",
            IntentKind::ReloadConfig => "reload_config",
            IntentKind::ReloadScripts => "reload_scripts",
            IntentKind::Quit => "quit",
        }
    }
}

impl Intent {
    pub fn kind(&self) -> IntentKind {
        match self {
            Intent::SelectFolder(_) => IntentKind::SelectFolder,
            Intent::Focus(_) => IntentKind::Focus,
            Intent::Add { .. } => IntentKind::Add,
            Intent::Register { .. } => IntentKind::Register,
            Intent::Preview { .. } => IntentKind::Preview,
            Intent::Toggle { .. } => IntentKind::Toggle,
            Intent::Retry(_) => IntentKind::Retry,
            Intent::Delete(_) => IntentKind::Delete,
            Intent::UndoDelete => IntentKind::UndoDelete,
            Intent::Reorder { .. } => IntentKind::Reorder,
            Intent::ChangeFolder { .. } => IntentKind::ChangeFolder,
            Intent::EditItems(_) => IntentKind::EditItems,
            Intent::OpenFolder(_) => IntentKind::OpenFolder,
            Intent::ResumeAll => IntentKind::ResumeAll,
            Intent::PauseAll => IntentKind::PauseAll,
            Intent::StartFolder(_) => IntentKind::StartFolder,
            Intent::StopFolder(_) => IntentKind::StopFolder,
            Intent::DeleteFolderTasks(_) => IntentKind::DeleteFolderTasks,
            Intent::ClearHistory => IntentKind::ClearHistory,
            Intent::SetMaxConcurrent(_) => IntentKind::SetMaxConcurrent,
            Intent::OpenSettings => IntentKind::OpenSettings,
            Intent::ApplySettings { .. } => IntentKind::ApplySettings,
            Intent::CreateFolder => IntentKind::CreateFolder,
            Intent::DeleteFolder(_) => IntentKind::DeleteFolder,
            Intent::ReloadConfig => IntentKind::ReloadConfig,
            Intent::ReloadScripts => IntentKind::ReloadScripts,
            Intent::Quit => IntentKind::Quit,
        }
    }
}

/// The result of one action, as data. The window turns it into text with its
/// translator, so the core stays free of wording.
#[derive(Debug, Clone)]
pub enum Notice {
    Added {
        /// The display name of the folder.
        folder: String,
        summary: AddSummary,
        /// Dropped files that were not read: other kinds, unreadable ones and
        /// those beyond the limit of the drop.
        skipped_files: usize,
        /// Formats and files that were left out because they were too large.
        too_large: usize,
    },
    NoUrl {
        skipped_files: usize,
        too_large: usize,
    },
    /// Another operation holds this many tasks.
    Busy(usize),
    /// Item edit: this many tasks were left out because they were not paused.
    Skipped(usize),
    /// This many downloads did not start because the circuit breaker of their
    /// server is open.
    NotStarted(usize),
    /// Undo: `restored` tasks came back; `refused` did not, because the queue
    /// holds the same URL.
    Restored {
        restored: usize,
        refused: usize,
    },
    /// Moving to another folder failed for this many tasks.
    NotMoved(usize),
    /// The folder does not exist, or the file manager could not be started.
    OpenFailed(PathBuf),
    /// Includes "folder not found".
    Failed(CommandError),
    SaveFailed(String),
    ConfigReloaded,
    ScriptsReloaded,
    RestartRequired(Vec<ApplicationSettingsField>),
    /// A configured font family that is not installed.
    FontMissing(String),
}

impl Notice {
    /// True if anything was refused or left out, so the window shows the notice
    /// as an error.
    pub fn is_error(&self) -> bool {
        match self {
            Notice::Added {
                summary,
                skipped_files,
                too_large,
                ..
            } => {
                *skipped_files > 0
                    || *too_large > 0
                    || summary.duplicates > 0
                    || summary.invalid_ranges > 0
                    || !summary.start_errors.is_empty()
                    || summary.truncated
            }
            Notice::NoUrl { .. }
            | Notice::Busy(_)
            | Notice::Skipped(_)
            | Notice::NotStarted(_)
            | Notice::NotMoved(_)
            | Notice::OpenFailed(_)
            | Notice::Failed(_)
            | Notice::SaveFailed(_)
            | Notice::FontMissing(_) => true,
            Notice::Restored { refused, .. } => *refused > 0,
            Notice::ConfigReloaded | Notice::ScriptsReloaded | Notice::RestartRequired(_) => false,
        }
    }
}

/// What the core tells the window.
pub enum UiEvent {
    Snapshot(Arc<Snapshot>),
    Notice(Notice),
    Preview {
        request: u64,
        result: Result<DownloadInfo, String>,
    },
    /// Opens the settings, or refreshes them after a reload.
    Settings {
        config: Box<Config>,
        script_files: Vec<String>,
    },
    /// The answer to the `ApplySettings` with the same `request`.
    SettingsApplied {
        request: u64,
        result: Result<(), SettingsError>,
    },
    FolderCreated {
        id: String,
        config: Box<Config>,
        script_files: Vec<String>,
    },
    FolderDeleted(String),
    Quit,
}

/// Where the core delivers events. The window implements it so that delivering
/// an event also wakes its event loop.
///
/// `send` must not block, because it is called from the controller's tasks,
/// and must ignore a window that is already gone.
pub trait UiSink: Send + Sync + 'static {
    fn send(&self, event: UiEvent);
}

/// The sending end of the intent channel. The window holds this instead of the
/// channel type, so it needs no async runtime types.
#[derive(Debug, Clone)]
pub struct IntentSender {
    sender: UnboundedSender<Intent>,
}

impl IntentSender {
    pub fn new(sender: UnboundedSender<Intent>) -> Self {
        Self { sender }
    }

    /// A sender and the receiver for the intent worker.
    pub fn channel() -> (Self, UnboundedReceiver<Intent>) {
        let (sender, receiver) = unbounded_channel();
        (Self::new(sender), receiver)
    }

    /// Queues `intent`. Never blocks; does nothing once the worker is gone.
    pub fn send(&self, intent: Intent) {
        let _ = self.sender.send(intent);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_sender_keeps_the_order_and_ignores_a_closed_channel() {
        let (sender, mut receiver) = IntentSender::channel();
        let clone = sender.clone();
        sender.send(Intent::PauseAll);
        clone.send(Intent::Focus(None));
        assert_eq!(receiver.try_recv().unwrap().kind(), IntentKind::PauseAll);
        assert_eq!(receiver.try_recv().unwrap().kind(), IntentKind::Focus);

        drop(receiver);
        sender.send(Intent::Quit);
    }

    #[test]
    fn a_notice_is_an_error_when_something_was_left_out() {
        let clean = AddSummary {
            added: 2,
            ..AddSummary::default()
        };
        let added = |summary| Notice::Added {
            folder: "default".to_string(),
            summary,
            skipped_files: 0,
            too_large: 0,
        };
        assert!(!added(clean.clone()).is_error());
        assert!(
            added(AddSummary {
                duplicates: 1,
                ..clean.clone()
            })
            .is_error()
        );
        assert!(
            added(AddSummary {
                truncated: true,
                ..clean.clone()
            })
            .is_error()
        );
        assert!(
            Notice::NoUrl {
                skipped_files: 0,
                too_large: 0
            }
            .is_error()
        );
        assert!(
            Notice::Added {
                folder: "default".to_string(),
                summary: clean.clone(),
                skipped_files: 1,
                too_large: 0
            }
            .is_error()
        );
        assert!(
            !Notice::Restored {
                restored: 1,
                refused: 0
            }
            .is_error()
        );
        assert!(
            Notice::Restored {
                restored: 1,
                refused: 1
            }
            .is_error()
        );
    }
}
