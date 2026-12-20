use crate::app::hosted::initial_folder_id;
use crate::app::keybindings::{KeyAction, KeybindingResolver};
use crate::app::state::AppState;
use crate::download::http_client::DownloadInfo;
use crate::download::manager::DownloadManager;
use crate::download::task::DownloadTask;
use crate::ui::item_edit::ItemEditorState;
use crate::ui::queue_view::{QueueView, view_rows};
use crate::util::i18n;
use ratatui::layout::Rect;
use ratatui::widgets::TableState;
use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::fmt::Display;
use uuid::Uuid;

/// UI mode determines what the TUI is currently doing
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum UiMode {
    /// Normal navigation and commands
    Normal,
    /// Adding a new download (input dialog)
    AddDownload,
    /// Generic input field editing
    EditingField,
    /// Preview download before adding
    DownloadPreview,
    /// Searching/filtering downloads
    Search,
    /// Changing application folder for selected download (folder picker)
    ChangeFolder,
    /// Editing the save path and referrer of the target download(s)
    ItemEdit,
    /// Switching current folder for new downloads
    SwitchFolder,
    /// Help screen overlay
    Help,
    /// Settings screen
    Settings,
    /// Editing folder settings
    FolderEdit,
    /// Confirm delete dialog
    ConfirmDelete,
    /// Context menu (popup actions)
    ContextMenu,
    /// Folder context menu (popup actions for folder tree)
    FolderContextMenu,
}

impl UiMode {
    /// Returns true if this mode accepts free-form text input.
    /// Mouse capture is disabled in these modes so that terminal-native
    /// paste (e.g. right-click paste in Windows Terminal) works.
    pub fn is_text_input(&self) -> bool {
        matches!(
            self,
            UiMode::AddDownload
                | UiMode::EditingField
                | UiMode::Search
                | UiMode::FolderEdit
                | UiMode::ItemEdit
        )
    }
}

/// Active pane in the 3-pane layout
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum FocusPane {
    /// Folder tree on the left
    #[default]
    FolderTree,
    /// Download list in the center
    DownloadList,
    /// Details panel at the bottom/right
    DetailsPanel,
}

/// Item type in the folder tree
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum FolderTreeItem {
    /// Regular folder (folder_id)
    Folder(String),
    /// Special "Completed" node showing history
    CompletedNode,
}

/// Position of the details panel
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum DetailsPosition {
    /// Below the download list
    #[default]
    Bottom,
    /// Right of the download list (current behavior)
    Right,
    /// Hidden (no details panel)
    Hidden,
}

/// What the confirm-delete dialog will act on.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub enum DeleteTarget {
    /// The selected download(s) in Normal mode (today's behavior).
    #[default]
    Downloads,
    /// A folder in Settings, identified by its UUID key.
    Folder(String),
}

/// Settings screen sections
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SettingsSection {
    General,
    Downloads,
    Scripts,
    Folders,
}

impl SettingsSection {
    pub const ALL: [SettingsSection; 4] =
        [Self::General, Self::Downloads, Self::Scripts, Self::Folders];

    /// Next tab, wrapping from the last back to the first.
    pub fn next(self) -> Self {
        let idx = Self::ALL.iter().position(|s| *s == self).unwrap_or(0);
        Self::ALL[(idx + 1) % Self::ALL.len()]
    }

    /// Previous tab, wrapping from the first back to the last.
    pub fn prev(self) -> Self {
        let idx = Self::ALL.iter().position(|s| *s == self).unwrap_or(0);
        Self::ALL[(idx + Self::ALL.len() - 1) % Self::ALL.len()]
    }

    /// Translation key for the tab label
    pub fn label_key(self) -> &'static str {
        match self {
            Self::General => "settings-tab-general",
            Self::Downloads => "settings-tab-downloads",
            Self::Scripts => "settings-tab-scripts",
            Self::Folders => "settings-tab-folders",
        }
    }
}

pub use crate::ui::settings_fields::{ApplicationSettingsField, SettingsField};

impl ApplicationSettingsField {
    /// The tab this field is shown on.
    pub fn section(&self) -> SettingsSection {
        match self {
            Self::Language | Self::SkipDownloadPreview => SettingsSection::General,
            Self::UserAgent
            | Self::ReferrerPolicy
            | Self::RetryCount
            | Self::MaxConcurrent
            | Self::MaxConcurrentPerFolder
            | Self::MaxActiveFolders
            | Self::DefaultDirectory => SettingsSection::Downloads,
            Self::ScriptsEnabled => SettingsSection::Scripts,
        }
    }

    /// Fields shown on `section`, in display order.
    pub fn in_section(section: SettingsSection) -> Vec<Self> {
        Self::all()
            .into_iter()
            .filter(|f| f.section() == section)
            .collect()
    }

    /// Number of selectable rows on `section`: its fixed fields plus, on the
    /// Scripts tab, one row per script file (the script list is flattened
    /// into the field list rather than shown as a collapsible sub-list).
    pub fn row_count(section: SettingsSection, script_file_count: usize) -> usize {
        let field_count = Self::in_section(section).len();
        if section == SettingsSection::Scripts {
            field_count + script_file_count
        } else {
            field_count
        }
    }
}

impl SettingsField {
    /// Number of selectable rows in the folder editor: the fixed fields plus
    /// one row per script file (folder override), flattened into the same
    /// list rather than shown as a collapsible sub-list.
    pub fn row_count(script_file_count: usize) -> usize {
        Self::all().len() + script_file_count
    }
}

/// Context menu actions
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ContextMenuAction {
    StartPause,
    Retry,
    Delete,
    ChangeFolder,
    EditItem,
    CopyUrl,
    OpenFolder,
    Cancel,
}

impl ContextMenuAction {
    /// Get all available menu items
    pub fn all() -> Vec<Self> {
        vec![
            Self::StartPause,
            Self::Retry,
            Self::Delete,
            Self::ChangeFolder,
            Self::EditItem,
            Self::CopyUrl,
            Self::OpenFolder,
            Self::Cancel,
        ]
    }

    /// Get translation key for label
    pub fn label_key(&self) -> &str {
        match self {
            Self::StartPause => "context-menu-start-pause",
            Self::Retry => "context-menu-retry",
            Self::Delete => "context-menu-delete",
            Self::ChangeFolder => "context-menu-change-folder",
            Self::EditItem => "context-menu-edit-item",
            Self::CopyUrl => "context-menu-copy-url",
            Self::OpenFolder => "context-menu-open-folder",
            Self::Cancel => "context-menu-cancel",
        }
    }

    /// Keybinding hint shown next to the label. Resolver-backed items show the
    /// first configured key for their `KeyAction` so a remap is reflected here
    /// too; the local accelerators (`f`, `c`, `o`) have no global action and
    /// stay literal.
    pub fn key_hint(&self, resolver: &KeybindingResolver) -> String {
        match self {
            Self::StartPause => resolver.display_key(KeyAction::ToggleDownload),
            Self::Retry => resolver.display_key(KeyAction::RetryDownload),
            Self::Delete => resolver.display_key(KeyAction::DeleteDownload),
            Self::ChangeFolder => "f".to_string(),
            Self::EditItem => resolver.display_key(KeyAction::EditItem),
            Self::CopyUrl => "c".to_string(),
            Self::OpenFolder => "o".to_string(),
            Self::Cancel => resolver.display_key(KeyAction::Back),
        }
    }
}

/// Folder-specific context menu actions
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FolderContextMenuAction {
    StartAll,
    StopAll,
    DeleteAll,
    ClearHistory, // Only for Completed node
    Cancel,
}

impl FolderContextMenuAction {
    /// Get all menu items for regular folders
    pub fn all_for_folder() -> Vec<Self> {
        vec![Self::StartAll, Self::StopAll, Self::DeleteAll, Self::Cancel]
    }

    /// Get all menu items for Completed node
    pub fn all_for_completed() -> Vec<Self> {
        vec![Self::ClearHistory, Self::Cancel]
    }

    /// Get translation key for label
    pub fn label_key(&self) -> &str {
        match self {
            Self::StartAll => "folder-menu-start-all",
            Self::StopAll => "folder-menu-stop-all",
            Self::DeleteAll => "folder-menu-delete-all",
            Self::ClearHistory => "folder-menu-clear-history",
            Self::Cancel => "context-menu-cancel",
        }
    }

    /// Keybinding hint shown next to the label. See `ContextMenuAction::key_hint`.
    pub fn key_hint(&self, resolver: &KeybindingResolver) -> String {
        match self {
            Self::StartAll => resolver.display_key(KeyAction::ToggleDownload),
            Self::StopAll => "p".to_string(),
            Self::DeleteAll => resolver.display_key(KeyAction::DeleteDownload),
            Self::ClearHistory => "c".to_string(),
            Self::Cancel => resolver.display_key(KeyAction::Back),
        }
    }
}

/// Clickable regions for hit detection (updated each render)
#[derive(Debug, Clone, Default)]
pub struct ClickableRegions {
    pub folder_tree: Option<Rect>,
    pub download_list: Option<Rect>,
    pub details_panel: Option<Rect>,
    pub folder_items: Vec<(usize, Rect)>, // (index, rect) pairs for folder items
    pub download_rows: Vec<(usize, Rect)>, // (index, rect) pairs for download rows
    pub context_menu: Option<Rect>,
    pub context_menu_items: Vec<Rect>,
    pub dialog_buttons: Vec<(String, Rect)>,
    // Folder picker dialog regions (Change folder dialog)
    pub folder_picker_items: Vec<(usize, Rect)>, // (index, rect) pairs for folder rows
    // Settings screen regions
    pub settings_tabs: Vec<(usize, Rect)>, // (tab_index, rect) pairs for settings tabs
    pub settings_folder_items: Vec<(usize, Rect)>, // (index, rect) pairs for folder list in settings
}

/// TUI application state
pub struct TuiState {
    /// Reference to app state (config, etc.)
    pub app_state: AppState,

    /// Per-folder download tasks (folder_id -> tasks)
    pub folder_downloads: HashMap<String, Vec<DownloadTask>>,

    /// Folder display names cache (folder_id UUID -> display name)
    /// Updated every tick from config
    pub folder_names: HashMap<String, String>,

    /// Download history items (completed, failed, deleted)
    pub history_items: Vec<DownloadTask>,

    /// Successful downloads this session, shown on the History node
    pub completed_count: usize,

    /// Selected index in the download list
    pub selected_index: usize,

    /// Currently focused pane in 3-pane layout
    pub focus_pane: FocusPane,

    /// Items in the folder tree
    pub tree_items: Vec<FolderTreeItem>,

    /// Selected index in the folder tree
    pub tree_selected_index: usize,

    /// Details panel position (Bottom/Right/Hidden)
    pub details_position: DetailsPosition,

    /// Search query (only used for history/completed node)
    pub search_query: String,

    /// Current UI mode
    pub ui_mode: UiMode,

    /// Show details panel
    pub show_details: bool,

    /// Input buffer for dialogs
    pub input_buffer: String,

    /// Referrer typed in the add-download dialog (`UiMode::AddDownload`);
    /// applied to every URL added from that dialog, including `[n-m]`
    /// expansions. Cleared whenever the dialog closes to `Normal`, kept
    /// across Preview -> Esc -> AddDownload.
    pub add_referrer: String,

    /// Whether Tab moved focus to the Referrer field in the add-download
    /// dialog; otherwise the URL field (`input_buffer`) is focused.
    pub add_referrer_focused: bool,

    /// Input dialog title (for EditingField mode)
    pub input_title: String,

    /// Input dialog prompt/label (for EditingField mode)
    pub input_prompt: String,

    /// Current folder ID for new downloads
    pub current_folder_id: String,

    /// Folder picker: selected folder index
    pub folder_picker_index: usize,

    /// Settings screen: selected folder ID
    pub selected_folder_id: Option<String>,

    /// What the confirm-delete dialog (`UiMode::ConfirmDelete`) will act on.
    pub delete_target: DeleteTarget,

    /// Settings screen: currently editing field
    pub settings_edit_field: Option<SettingsField>,

    /// Settings screen: folder list selection index
    pub settings_folder_index: usize,

    /// Settings screen: field selection index (for editing)
    pub settings_field_index: usize,

    /// Settings screen: active tab
    pub settings_section: SettingsSection,

    /// Settings screen: application settings field index
    pub app_settings_field_index: usize,

    /// Settings screen: currently editing application setting
    pub is_editing_app_setting: bool,

    /// Validation/error message to display (None = no error)
    pub validation_error: Option<String>,

    /// Transient status message shown in the Normal-mode status bar (e.g. a
    /// busy-count notice after a delete/pause hits a `TaskBusy` claim).
    /// `None` = nothing to show.
    pub status_message: Option<String>,

    /// Item editor dialog state (`UiMode::ItemEdit`); `None` when closed.
    pub item_editor: Option<ItemEditorState>,

    /// Rendering optimization: flag to indicate if UI needs redraw
    pub needs_redraw: bool,

    /// Multi-selection: set of selected download IDs
    pub selected_downloads: HashSet<Uuid>,

    /// Context menu: selected menu item index
    pub context_menu_index: usize,

    /// Download preview: information fetched from server
    pub preview_info: Option<DownloadInfo>,

    /// Download preview: the URL that was asked about and that confirming adds.
    /// It differs from `input_buffer` when a range expanded to one URL.
    pub preview_url: String,

    /// Table state for ratatui widget (RefCell for interior mutability)
    table_state: RefCell<TableState>,

    /// Clickable regions for mouse hit detection (updated each render)
    pub click_regions: RefCell<ClickableRegions>,

    /// Folder context menu: selected menu item index
    pub folder_context_menu_index: usize,

    /// Cached sorted list of `.js` script filenames, refreshed on tick while the
    /// settings screen is open. Avoids a blocking `read_dir` on every frame and
    /// every settings keypress.
    pub cached_script_files: Vec<String>,

    /// Cached `(folder_id, display_name)` entries, refreshed every tick from
    /// config. Folder-picker dialogs render from this owned snapshot so they
    /// never vanish on a transient `config.try_read()` failure.
    pub cached_folder_entries: Vec<(String, String)>,

    /// Keyboard shortcut resolver
    pub keybinding_resolver: KeybindingResolver,

    /// Control pipe name of the config directory, shown in the help overlay.
    /// `None` until the host that serves the pipe has started.
    pub control_pipe_name: Option<String>,

    /// Line offset the help overlay is scrolled to. Reset to 0 whenever help opens.
    pub help_scroll: usize,
    /// Help body height from the last frame; the key handler has no terminal
    /// size, and without it a scroll past the end would need extra presses to undo.
    pub help_viewport_height: std::sync::atomic::AtomicUsize,
}

/// Row count moved per PageUp/PageDown, kept equal to the download list's page size.
/// Shared by the folder tree and every other row-indexed list (settings rows,
/// the Folders list, the folder editor fields) so paging feels consistent.
const TREE_PAGE_SIZE: usize = 10;

/// Line count moved per PageUp/PageDown in the help overlay.
pub const HELP_PAGE_SIZE: usize = 10;

/// Clamps a help-overlay scroll offset so the last screenful of content is never
/// scrolled past. `content_len <= viewport_height` (everything already fits)
/// collapses to zero regardless of the requested offset.
pub fn clamp_help_scroll_offset(
    offset: usize,
    content_len: usize,
    viewport_height: usize,
) -> usize {
    let max_offset = content_len.saturating_sub(viewport_height);
    offset.min(max_offset)
}

/// Index after jumping to the top of a `count`-row list.
fn tree_top_index(_count: usize) -> usize {
    0
}

/// Index after jumping to the bottom of a `count`-row list.
fn tree_bottom_index(count: usize) -> usize {
    count.saturating_sub(1)
}

/// Index after paging up by `page` rows from `current`.
fn tree_page_up_index(current: usize, page: usize) -> usize {
    current.saturating_sub(page)
}

/// Index after paging down by `page` rows from `current`, clamped to `count` rows.
fn tree_page_down_index(current: usize, count: usize, page: usize) -> usize {
    if count == 0 {
        0
    } else {
        (current + page).min(count - 1)
    }
}

impl TuiState {
    /// The caller selects the message language with `i18n::init` beforehand; the
    /// TUI reads the process-wide translator so a language change needs no
    /// rebuild of this state.
    pub fn new(app_state: AppState, keybindings: &BTreeMap<String, Vec<String>>) -> Self {
        let mut table_state = TableState::default();
        table_state.select(Some(0));

        // Create keybinding resolver from config
        let keybinding_resolver = KeybindingResolver::from_config(keybindings);

        Self {
            app_state,
            folder_downloads: HashMap::new(),
            folder_names: HashMap::new(),
            history_items: Vec::new(),
            completed_count: 0,
            selected_index: 0,
            focus_pane: FocusPane::DownloadList,
            tree_items: vec![
                FolderTreeItem::Folder("default".to_string()),
                FolderTreeItem::CompletedNode,
            ],
            tree_selected_index: 0,
            details_position: DetailsPosition::Bottom,
            search_query: String::new(),
            ui_mode: UiMode::Normal,
            show_details: true,
            input_buffer: String::new(),
            add_referrer: String::new(),
            add_referrer_focused: false,
            input_title: String::new(),
            input_prompt: String::new(),
            current_folder_id: "default".to_string(),
            folder_picker_index: 0,
            selected_folder_id: None,
            delete_target: DeleteTarget::default(),
            settings_edit_field: None,
            settings_folder_index: 0,
            settings_field_index: 0,
            settings_section: SettingsSection::General,
            app_settings_field_index: 0,
            is_editing_app_setting: false,
            validation_error: None,
            status_message: None,
            item_editor: None,
            needs_redraw: true, // Initial render needed
            selected_downloads: HashSet::new(),
            context_menu_index: 0,
            preview_info: None,
            preview_url: String::new(),
            table_state: RefCell::new(table_state),
            click_regions: RefCell::new(ClickableRegions::default()),
            folder_context_menu_index: 0,
            cached_script_files: Vec::new(),
            cached_folder_entries: Vec::new(),
            keybinding_resolver,
            control_pipe_name: None,
            help_scroll: 0,
            help_viewport_height: std::sync::atomic::AtomicUsize::new(0),
        }
    }

    /// Update downloads from manager
    pub async fn update_downloads(&mut self, manager: &DownloadManager) {
        // Get all downloads and group by folder_id
        let all_downloads = manager.get_all_downloads().await;
        self.folder_downloads.clear();
        for task in all_downloads {
            self.folder_downloads
                .entry(task.folder_id.clone())
                .or_default()
                .push(task);
        }

        self.history_items = manager.get_history().await;
        self.completed_count = manager.completed_count().await;

        // Also update tree items and folder name cache based on current config
        let config = self.app_state.config.read().await;
        // Update folder names cache
        self.folder_names.clear();
        for (id, fc) in &config.folders {
            let name = if fc.name.is_empty() {
                id.clone()
            } else {
                fc.name.clone()
            };
            self.folder_names.insert(id.clone(), name);
        }
        let entries = config.sorted_folder_entries();
        let fallback_folder = (!config.folders.contains_key(&self.current_folder_id))
            .then(|| initial_folder_id(&config));
        drop(config);

        // Snapshot for folder-picker dialogs (rendered without taking the lock).
        self.cached_folder_entries = entries.clone();

        self.tree_items = entries
            .into_iter()
            .map(|(id, _name)| FolderTreeItem::Folder(id))
            .chain(std::iter::once(FolderTreeItem::CompletedNode))
            .collect();

        // The current folder was deleted, or is missing after a config reload.
        // New downloads go to the folder the tree now shows as selected.
        if let Some(folder_id) = fallback_folder {
            self.current_folder_id = folder_id;
            self.set_tree_index(
                self.tree_selected_index
                    .min(self.tree_items.len().saturating_sub(1)),
            );
            self.sync_current_folder_from_tree();
        }
    }

    /// Get the currently selected tree item
    pub fn selected_tree_item(&self) -> Option<&FolderTreeItem> {
        self.tree_items.get(self.tree_selected_index)
    }

    /// Check if currently viewing the Completed node
    pub fn is_viewing_completed_node(&self) -> bool {
        matches!(
            self.selected_tree_item(),
            Some(FolderTreeItem::CompletedNode)
        )
    }

    /// Get the selected folder ID (None if viewing Completed node)
    pub fn selected_folder_id_from_tree(&self) -> Option<&str> {
        match self.selected_tree_item() {
            Some(FolderTreeItem::Folder(id)) => Some(id.as_str()),
            _ => None,
        }
    }

    /// Get downloads for the currently selected folder/node
    ///
    /// - For folder nodes: returns tasks from that folder directly (no filtering)
    /// - For completed node: returns history items with optional search filter
    pub fn current_downloads(&self) -> Vec<&DownloadTask> {
        let view = if self.is_viewing_completed_node() {
            QueueView::History
        } else {
            match self.selected_folder_id_from_tree() {
                Some(folder_id) => QueueView::Folder(folder_id.to_string()),
                None => return Vec::new(),
            }
        };
        view_rows(
            &self.folder_downloads,
            &self.history_items,
            &view,
            &self.search_query,
        )
    }

    /// Backwards compatibility alias for filtered_downloads
    /// TODO: Remove after full migration
    pub fn filtered_downloads(&self) -> Vec<&DownloadTask> {
        self.current_downloads()
    }

    /// Get total count of downloads across all folders
    pub fn total_download_count(&self) -> usize {
        self.folder_downloads.values().map(|v| v.len()).sum()
    }

    /// Move selection down
    pub fn move_selection_down(&mut self) {
        let filtered_count = self.filtered_downloads().len();
        if filtered_count > 0 {
            self.selected_index = (self.selected_index + 1).min(filtered_count - 1);
            self.table_state
                .borrow_mut()
                .select(Some(self.selected_index));
        }
    }

    /// Move selection up
    pub fn move_selection_up(&mut self) {
        if self.selected_index > 0 {
            self.selected_index -= 1;
            self.table_state
                .borrow_mut()
                .select(Some(self.selected_index));
        }
    }

    /// Move to top
    pub fn move_to_top(&mut self) {
        self.selected_index = 0;
        self.table_state.borrow_mut().select(Some(0));
    }

    /// Move to bottom
    pub fn move_to_bottom(&mut self) {
        let filtered_count = self.filtered_downloads().len();
        if filtered_count > 0 {
            self.selected_index = filtered_count - 1;
            self.table_state
                .borrow_mut()
                .select(Some(self.selected_index));
        }
    }

    /// Get selected download
    pub fn get_selected_download(&self) -> Option<&DownloadTask> {
        let filtered = self.filtered_downloads();
        filtered.get(self.selected_index).copied()
    }

    /// Cycle focus to the next pane
    pub fn focus_next_pane(&mut self) {
        self.focus_pane = match self.focus_pane {
            FocusPane::FolderTree => FocusPane::DownloadList,
            FocusPane::DownloadList => {
                if self.details_position != DetailsPosition::Hidden {
                    FocusPane::DetailsPanel
                } else {
                    FocusPane::FolderTree
                }
            }
            FocusPane::DetailsPanel => FocusPane::FolderTree,
        };
    }

    /// Cycle focus to the previous pane
    pub fn focus_prev_pane(&mut self) {
        self.focus_pane = match self.focus_pane {
            FocusPane::FolderTree => {
                if self.details_position != DetailsPosition::Hidden {
                    FocusPane::DetailsPanel
                } else {
                    FocusPane::DownloadList
                }
            }
            FocusPane::DownloadList => FocusPane::FolderTree,
            FocusPane::DetailsPanel => FocusPane::DownloadList,
        };
    }

    /// Focus a specific pane
    pub fn set_focus(&mut self, pane: FocusPane) {
        self.focus_pane = pane;
    }

    /// Move tree selection down (visual only, use sync_current_folder_from_tree to confirm)
    pub fn move_tree_selection_down(&mut self) {
        let count = self.tree_items.len();
        if count > 0 {
            self.tree_selected_index = (self.tree_selected_index + 1).min(count - 1);
            // Reset download list selection when changing folder view
            self.selected_index = 0;
            self.table_state.borrow_mut().select(Some(0));
        }
    }

    /// Move tree selection up (visual only, use sync_current_folder_from_tree to confirm)
    pub fn move_tree_selection_up(&mut self) {
        if self.tree_selected_index > 0 {
            self.tree_selected_index -= 1;
            // Reset download list selection when changing folder view
            self.selected_index = 0;
            self.table_state.borrow_mut().select(Some(0));
        }
    }

    /// Update the tree cursor and, only if it actually moved, reset the
    /// download list selection to match: `current_downloads` follows the
    /// tree cursor, so landing on a different row means a different list.
    fn set_tree_index(&mut self, new_index: usize) {
        if new_index != self.tree_selected_index {
            self.tree_selected_index = new_index;
            self.selected_index = 0;
            self.table_state.borrow_mut().select(Some(0));
        }
    }

    /// Move tree selection to the top row (visual only, use
    /// sync_current_folder_from_tree to confirm)
    pub fn move_tree_to_top(&mut self) {
        self.set_tree_index(tree_top_index(self.tree_items.len()));
    }

    /// Move tree selection to the bottom row (visual only, use
    /// sync_current_folder_from_tree to confirm)
    pub fn move_tree_to_bottom(&mut self) {
        self.set_tree_index(tree_bottom_index(self.tree_items.len()));
    }

    /// Page the tree selection up (visual only, use
    /// sync_current_folder_from_tree to confirm)
    pub fn tree_page_up(&mut self) {
        self.set_tree_index(tree_page_up_index(self.tree_selected_index, TREE_PAGE_SIZE));
    }

    /// Page the tree selection down (visual only, use
    /// sync_current_folder_from_tree to confirm)
    pub fn tree_page_down(&mut self) {
        self.set_tree_index(tree_page_down_index(
            self.tree_selected_index,
            self.tree_items.len(),
            TREE_PAGE_SIZE,
        ));
    }

    /// Sync current_folder_id with tree selection (if a folder is selected)
    pub fn sync_current_folder_from_tree(&mut self) {
        if let Some(FolderTreeItem::Folder(folder_id)) = self.selected_tree_item() {
            self.current_folder_id = folder_id.clone();
        }
    }

    /// Toggle details panel position (Bottom -> Right -> Hidden -> Bottom)
    pub fn toggle_details_position(&mut self) {
        self.details_position = match self.details_position {
            DetailsPosition::Bottom => DetailsPosition::Right,
            DetailsPosition::Right => DetailsPosition::Hidden,
            DetailsPosition::Hidden => DetailsPosition::Bottom,
        };
        // If details panel is hidden and it was focused, move focus
        if self.details_position == DetailsPosition::Hidden
            && self.focus_pane == FocusPane::DetailsPanel
        {
            self.focus_pane = FocusPane::DownloadList;
        }
    }

    /// Set search query
    pub fn set_search_query(&mut self, query: String) {
        self.search_query = query;
        self.selected_index = 0;
        self.table_state.borrow_mut().select(Some(0));
    }

    /// Clear search
    pub fn clear_search(&mut self) {
        self.search_query.clear();
    }

    /// Get table state reference (for rendering)
    pub fn table_state(&self) -> std::cell::Ref<'_, TableState> {
        self.table_state.borrow()
    }

    /// Get mutable table state reference
    pub fn table_state_mut(&self) -> std::cell::RefMut<'_, TableState> {
        self.table_state.borrow_mut()
    }

    /// Adjust selection after delete
    pub fn adjust_selection_after_delete(&mut self) {
        let filtered_count = self.filtered_downloads().len();
        if filtered_count == 0 {
            self.selected_index = 0;
        } else if self.selected_index >= filtered_count {
            self.selected_index = filtered_count - 1;
        }
        self.table_state
            .borrow_mut()
            .select(Some(self.selected_index));
    }

    /// Move folder selection down in settings screen
    pub fn move_folder_selection_down(&mut self, folder_count: usize) {
        if folder_count > 0 {
            self.settings_folder_index = (self.settings_folder_index + 1).min(folder_count - 1);
        }
    }

    /// Move folder selection up in settings screen
    pub fn move_folder_selection_up(&mut self) {
        if self.settings_folder_index > 0 {
            self.settings_folder_index -= 1;
        }
    }

    /// Move folder selection to the first row.
    pub fn move_folder_selection_to_top(&mut self) {
        self.settings_folder_index = tree_top_index(0);
    }

    /// Move folder selection to the last row.
    pub fn move_folder_selection_to_bottom(&mut self, folder_count: usize) {
        self.settings_folder_index = tree_bottom_index(folder_count);
    }

    /// Page the folder selection up.
    pub fn folder_selection_page_up(&mut self) {
        self.settings_folder_index = tree_page_up_index(self.settings_folder_index, TREE_PAGE_SIZE);
    }

    /// Page the folder selection down, clamped to `folder_count` rows.
    pub fn folder_selection_page_down(&mut self, folder_count: usize) {
        self.settings_folder_index =
            tree_page_down_index(self.settings_folder_index, folder_count, TREE_PAGE_SIZE);
    }

    /// Move the folder-picker dialog selection down, wrapping at the end
    /// (ChangeFolder / SwitchFolder).
    pub fn move_folder_picker_down(&mut self, folder_count: usize) {
        if folder_count > 0 {
            self.folder_picker_index = (self.folder_picker_index + 1) % folder_count;
        }
    }

    /// Move the folder-picker dialog selection up, wrapping at the start.
    pub fn move_folder_picker_up(&mut self, folder_count: usize) {
        if folder_count > 0 {
            self.folder_picker_index = if self.folder_picker_index == 0 {
                folder_count - 1
            } else {
                self.folder_picker_index - 1
            };
        }
    }

    /// Move the folder-picker dialog selection to the first row.
    pub fn move_folder_picker_to_top(&mut self) {
        self.folder_picker_index = tree_top_index(0);
    }

    /// Move the folder-picker dialog selection to the last row.
    pub fn move_folder_picker_to_bottom(&mut self, folder_count: usize) {
        self.folder_picker_index = tree_bottom_index(folder_count);
    }

    /// Page the folder-picker dialog selection up.
    pub fn folder_picker_page_up(&mut self) {
        self.folder_picker_index = tree_page_up_index(self.folder_picker_index, TREE_PAGE_SIZE);
    }

    /// Page the folder-picker dialog selection down, clamped to `folder_count` rows.
    pub fn folder_picker_page_down(&mut self, folder_count: usize) {
        self.folder_picker_index =
            tree_page_down_index(self.folder_picker_index, folder_count, TREE_PAGE_SIZE);
    }

    /// Reset settings screen state
    pub fn reset_settings_state(&mut self) {
        self.selected_folder_id = None;
        self.settings_edit_field = None;
        self.settings_folder_index = 0;
        self.settings_field_index = 0;
        self.settings_section = SettingsSection::General;
        self.app_settings_field_index = 0;
        self.is_editing_app_setting = false;
        self.input_buffer.clear();
    }

    /// The application settings field currently selected, if any (the field
    /// list depends on the active tab, so this replaces indexing
    /// `ApplicationSettingsField::all()` directly). `None` both when the
    /// index is out of range and when it points at a flattened script row on
    /// the Scripts tab; use `current_app_script_index` for the latter.
    pub fn current_app_field(&self) -> Option<ApplicationSettingsField> {
        ApplicationSettingsField::in_section(self.settings_section)
            .get(self.app_settings_field_index)
            .copied()
    }

    /// Number of selectable rows on the current application settings tab:
    /// the fixed fields plus, on the Scripts tab, one row per cached script
    /// file.
    pub fn app_settings_row_count(&self) -> usize {
        ApplicationSettingsField::row_count(self.settings_section, self.cached_script_files.len())
    }

    /// Move the application settings row selection down, wrapping at the end.
    pub fn move_app_settings_down(&mut self) {
        let row_count = self.app_settings_row_count();
        if row_count > 0 {
            self.app_settings_field_index = (self.app_settings_field_index + 1) % row_count;
        }
    }

    /// Move the application settings row selection up, wrapping at the start.
    pub fn move_app_settings_up(&mut self) {
        let row_count = self.app_settings_row_count();
        if row_count > 0 {
            self.app_settings_field_index = if self.app_settings_field_index == 0 {
                row_count - 1
            } else {
                self.app_settings_field_index - 1
            };
        }
    }

    /// Move the application settings row selection to the first row.
    pub fn move_app_settings_to_top(&mut self) {
        self.app_settings_field_index = tree_top_index(0);
    }

    /// Move the application settings row selection to the last row.
    pub fn move_app_settings_to_bottom(&mut self) {
        self.app_settings_field_index = tree_bottom_index(self.app_settings_row_count());
    }

    /// Page the application settings row selection up.
    pub fn app_settings_page_up(&mut self) {
        self.app_settings_field_index =
            tree_page_up_index(self.app_settings_field_index, TREE_PAGE_SIZE);
    }

    /// Page the application settings row selection down.
    pub fn app_settings_page_down(&mut self) {
        self.app_settings_field_index = tree_page_down_index(
            self.app_settings_field_index,
            self.app_settings_row_count(),
            TREE_PAGE_SIZE,
        );
    }

    /// Index into `cached_script_files` for the currently selected row, if
    /// `app_settings_field_index` points past the fixed fields on the
    /// Scripts tab.
    pub fn current_app_script_index(&self) -> Option<usize> {
        if self.settings_section != SettingsSection::Scripts {
            return None;
        }
        let field_count = ApplicationSettingsField::in_section(self.settings_section).len();
        self.app_settings_field_index
            .checked_sub(field_count)
            .filter(|i| *i < self.cached_script_files.len())
    }

    /// Number of selectable rows in the folder editor: the fixed
    /// `SettingsField`s plus one row per cached script file (folder
    /// override).
    pub fn folder_settings_row_count(&self) -> usize {
        SettingsField::row_count(self.cached_script_files.len())
    }

    /// Index into `cached_script_files` for the currently selected row, if
    /// `settings_field_index` points past the fixed `SettingsField` rows.
    pub fn current_folder_script_index(&self) -> Option<usize> {
        let field_count = SettingsField::all().len();
        self.settings_field_index
            .checked_sub(field_count)
            .filter(|i| *i < self.cached_script_files.len())
    }

    /// Move field selection down in folder edit mode
    pub fn move_field_selection_down(&mut self, field_count: usize) {
        if field_count > 0 {
            self.settings_field_index = (self.settings_field_index + 1).min(field_count - 1);
        }
    }

    /// Move field selection up in folder edit mode
    pub fn move_field_selection_up(&mut self) {
        if self.settings_field_index > 0 {
            self.settings_field_index -= 1;
        }
    }

    /// Move field selection to the first row in folder edit mode.
    pub fn move_field_selection_to_top(&mut self) {
        self.settings_field_index = tree_top_index(0);
    }

    /// Move field selection to the last row in folder edit mode.
    pub fn move_field_selection_to_bottom(&mut self, field_count: usize) {
        self.settings_field_index = tree_bottom_index(field_count);
    }

    /// Page field selection up in folder edit mode.
    pub fn field_selection_page_up(&mut self) {
        self.settings_field_index = tree_page_up_index(self.settings_field_index, TREE_PAGE_SIZE);
    }

    /// Page field selection down in folder edit mode, clamped to `field_count` rows.
    pub fn field_selection_page_down(&mut self, field_count: usize) {
        self.settings_field_index =
            tree_page_down_index(self.settings_field_index, field_count, TREE_PAGE_SIZE);
    }

    /// Toggle selection for current download
    pub fn toggle_selection(&mut self) {
        // Get the ID first to avoid borrow issues
        let task_id = self.get_selected_download().map(|t| t.id);
        if let Some(id) = task_id {
            if self.selected_downloads.contains(&id) {
                self.selected_downloads.remove(&id);
            } else {
                self.selected_downloads.insert(id);
            }
        }
    }

    /// Check if a download is selected
    pub fn is_download_selected(&self, id: uuid::Uuid) -> bool {
        self.selected_downloads.contains(&id)
    }

    /// Clear all selections
    pub fn clear_selections(&mut self) {
        self.selected_downloads.clear();
    }

    /// Get all selected download IDs
    pub fn get_selected_download_ids(&self) -> Vec<uuid::Uuid> {
        self.selected_downloads.iter().copied().collect()
    }

    /// Determine target download IDs based on selection state.
    /// If the current (cursor) item is in the selected set, return all selected IDs.
    /// Otherwise, return only the current item's ID.
    pub fn get_target_download_ids(&self) -> Vec<Uuid> {
        if let Some(current) = self.get_selected_download() {
            if self.selected_downloads.contains(&current.id) {
                return self.selected_downloads.iter().copied().collect();
            }
            return vec![current.id];
        }
        vec![]
    }

    /// Select all visible downloads
    pub fn select_all(&mut self) {
        // Collect IDs first to avoid borrow issues
        let ids: Vec<uuid::Uuid> = self.filtered_downloads().iter().map(|t| t.id).collect();
        for id in ids {
            self.selected_downloads.insert(id);
        }
    }

    /// Move context menu selection down
    pub fn context_menu_move_down(&mut self) {
        let menu_items = ContextMenuAction::all();
        if !menu_items.is_empty() {
            self.context_menu_index = (self.context_menu_index + 1).min(menu_items.len() - 1);
        }
    }

    /// Move context menu selection up
    pub fn context_menu_move_up(&mut self) {
        if self.context_menu_index > 0 {
            self.context_menu_index -= 1;
        }
    }

    /// Get selected context menu action
    pub fn get_selected_menu_action(&self) -> Option<ContextMenuAction> {
        let menu_items = ContextMenuAction::all();
        menu_items.get(self.context_menu_index).copied()
    }

    /// Reset context menu state
    pub fn reset_context_menu(&mut self) {
        self.context_menu_index = 0;
    }

    /// Move folder context menu selection down
    pub fn folder_context_menu_move_down(&mut self, is_completed_node: bool) {
        let menu_items = if is_completed_node {
            FolderContextMenuAction::all_for_completed()
        } else {
            FolderContextMenuAction::all_for_folder()
        };
        if !menu_items.is_empty() {
            self.folder_context_menu_index =
                (self.folder_context_menu_index + 1).min(menu_items.len() - 1);
        }
    }

    /// Move folder context menu selection up
    pub fn folder_context_menu_move_up(&mut self) {
        if self.folder_context_menu_index > 0 {
            self.folder_context_menu_index -= 1;
        }
    }

    /// Get selected folder context menu action
    pub fn get_selected_folder_menu_action(
        &self,
        is_completed_node: bool,
    ) -> Option<FolderContextMenuAction> {
        let menu_items = if is_completed_node {
            FolderContextMenuAction::all_for_completed()
        } else {
            FolderContextMenuAction::all_for_folder()
        };
        menu_items.get(self.folder_context_menu_index).copied()
    }

    /// Reset folder context menu state
    pub fn reset_folder_context_menu(&mut self) {
        self.folder_context_menu_index = 0;
    }

    /// Message for `key` in the process-wide language.
    pub fn t(&self, key: &str) -> String {
        i18n::t(key)
    }

    /// Message for `key` with `{{.name}}` placeholders filled from `args`.
    pub fn t_args(&self, key: &str, args: &[(&str, &dyn Display)]) -> String {
        i18n::t_args(key, args)
    }

    /// Look up folder display name from UUID.
    /// Returns the display name from the cache, or the raw ID as fallback.
    pub fn folder_display_name(&self, folder_id: &str) -> String {
        self.folder_names
            .get(folder_id)
            .cloned()
            .unwrap_or_else(|| folder_id.to_string())
    }

    /// Get the display name of the current folder
    pub fn current_folder_name(&self) -> String {
        self.folder_display_name(&self.current_folder_id)
    }

    /// Mark UI as needing redraw (dirty flag)
    pub fn mark_dirty(&mut self) {
        self.needs_redraw = true;
    }

    /// Check if UI needs redraw
    pub fn needs_redraw(&self) -> bool {
        self.needs_redraw
    }

    /// Clear dirty flag after rendering
    pub fn clear_dirty(&mut self) {
        self.needs_redraw = false;
    }

    /// Reads the confirm-delete target and resets it to `Downloads`, so a
    /// stale folder target never lingers into the next Normal-mode delete.
    /// Called on both the confirm and the cancel path.
    pub fn take_delete_target(&mut self) -> DeleteTarget {
        std::mem::take(&mut self.delete_target)
    }

    /// Buffer that typed/pasted text goes to in the current mode: the focused
    /// item-editor field in `ItemEdit`, `add_referrer` when the add-download
    /// dialog has its Referrer field focused, otherwise the generic
    /// `input_buffer`.
    pub fn active_input_mut(&mut self) -> &mut String {
        if self.ui_mode == UiMode::ItemEdit
            && let Some(editor) = self.item_editor.as_mut()
        {
            return editor.focused_mut();
        }
        if self.ui_mode == UiMode::AddDownload && self.add_referrer_focused {
            return &mut self.add_referrer;
        }
        &mut self.input_buffer
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::{Config, Folder};
    use crate::app::keybindings::KeyContext;
    use crate::download::manager::test_support::{TestEnv, test_manager};
    use crate::ui::item_edit::ItemEditorField;
    use crate::util::i18n::Translator;
    use crossterm::event::{KeyCode, KeyModifiers};
    use std::path::PathBuf;

    fn test_state() -> TuiState {
        TuiState::new(
            TestEnv::new().app_state(Config::default()),
            &BTreeMap::new(),
        )
    }

    #[test]
    fn settings_rows_flatten_script_files_on_the_scripts_tab_only() {
        let mut seen = HashSet::new();
        for section in SettingsSection::ALL {
            for field in ApplicationSettingsField::in_section(section) {
                assert!(seen.insert(field), "{field:?} is in more than one section");
                assert_eq!(field.section(), section);
            }
        }
        assert_eq!(seen.len(), ApplicationSettingsField::all().len());

        let scripts = ApplicationSettingsField::in_section(SettingsSection::Scripts).len();
        let general = ApplicationSettingsField::in_section(SettingsSection::General).len();
        assert_eq!(
            ApplicationSettingsField::row_count(SettingsSection::Scripts, 5),
            scripts + 5
        );
        assert_eq!(
            ApplicationSettingsField::row_count(SettingsSection::General, 5),
            general
        );
        assert_eq!(SettingsField::row_count(4), SettingsField::all().len() + 4);
    }

    #[test]
    fn settings_section_next_and_prev_wrap() {
        use SettingsSection::*;
        assert_eq!(
            SettingsSection::ALL.map(SettingsSection::next),
            [Downloads, Scripts, Folders, General]
        );
        assert_eq!(
            SettingsSection::ALL.map(SettingsSection::prev),
            [Folders, General, Downloads, Scripts]
        );
    }

    #[test]
    fn folder_settings_fields_start_at_name_without_duplicates() {
        assert_eq!(
            SettingsField::from_index(0),
            Some(SettingsField::FolderName)
        );
        let all = SettingsField::all();
        let unique: HashSet<_> = all.iter().map(|f| f.label_key()).collect();
        assert_eq!(unique.len(), all.len());
    }

    #[test]
    fn take_delete_target_resets_to_downloads() {
        let mut state = test_state();
        assert_eq!(state.delete_target, DeleteTarget::Downloads);
        state.delete_target = DeleteTarget::Folder("folder-1".to_string());

        assert_eq!(
            state.take_delete_target(),
            DeleteTarget::Folder("folder-1".to_string())
        );
        // Confirm and cancel both read the target; a second read sees the reset.
        assert_eq!(state.take_delete_target(), DeleteTarget::Downloads);
        assert_eq!(state.delete_target, DeleteTarget::Downloads);
    }

    #[test]
    fn list_index_helpers_clamp_at_both_ends() {
        assert_eq!(tree_top_index(5), 0);

        assert_eq!(tree_bottom_index(0), 0);
        assert_eq!(tree_bottom_index(5), 4);

        assert_eq!(tree_page_up_index(0, 10), 0);
        assert_eq!(tree_page_up_index(3, 10), 0);
        assert_eq!(tree_page_up_index(15, 10), 5);

        assert_eq!(tree_page_down_index(0, 0, 10), 0);
        assert_eq!(tree_page_down_index(0, 15, 10), 10);
        assert_eq!(tree_page_down_index(8, 15, 10), 14);
    }

    #[test]
    fn clamp_help_scroll_offset_never_passes_the_last_screenful() {
        // Content that fits (shorter or exactly equal) never scrolls.
        assert_eq!(clamp_help_scroll_offset(5, 10, 20), 0);
        assert_eq!(clamp_help_scroll_offset(7, 20, 20), 0);
        assert_eq!(clamp_help_scroll_offset(5, 30, 20), 5);
        assert_eq!(clamp_help_scroll_offset(100, 30, 20), 10);
    }

    #[test]
    fn local_accelerators_do_not_collide_with_default_menu_keys() {
        // Menu accelerators without a `KeyAction` of their own (see the context
        // menu key handlers); a default Menu binding would make them unreachable.
        let resolver = KeybindingResolver::default();
        for c in ['f', 'c', 'o', 'p'] {
            assert_eq!(
                resolver.resolve_in(KeyContext::Menu, KeyCode::Char(c), KeyModifiers::empty()),
                None,
                "accelerator {c} collides with a default Menu action"
            );
        }
    }

    #[test]
    fn menu_key_hints_follow_the_resolver() {
        // Back is configured as "Escape"; the hint shows the short form.
        let defaults = KeybindingResolver::default();
        assert_eq!(ContextMenuAction::Cancel.key_hint(&defaults), "Esc");
        assert_eq!(FolderContextMenuAction::Cancel.key_hint(&defaults), "Esc");

        let remapped = KeybindingResolver::from_config(&BTreeMap::from([(
            KeyAction::ToggleDownload.name().to_string(),
            vec!["t".to_string()],
        )]));
        assert_eq!(ContextMenuAction::StartPause.key_hint(&remapped), "t");
        assert_eq!(FolderContextMenuAction::StartAll.key_hint(&remapped), "t");
        // Local accelerators are unaffected by a remap.
        assert_eq!(ContextMenuAction::ChangeFolder.key_hint(&remapped), "f");
    }

    #[test]
    fn active_input_mut_targets_focused_editor_field() {
        let mut state = test_state();
        let task = DownloadTask::new("https://example.org/f".to_string(), PathBuf::from("f"));
        state.item_editor = Some(ItemEditorState::from_task(&task, vec![task.id]));
        state.ui_mode = UiMode::ItemEdit;

        // `from_task` starts focus on Referrer.
        state.active_input_mut().push_str("https://ref.example/");
        let editor = state.item_editor.as_ref().unwrap();
        assert_eq!(editor.referrer.value, "https://ref.example/");
        assert_eq!(
            state.input_buffer, "",
            "typing in ItemEdit must not touch input_buffer"
        );

        state.item_editor.as_mut().unwrap().focus = ItemEditorField::SavePath;
        state.active_input_mut().push_str("-typed");
        assert!(
            state
                .item_editor
                .as_ref()
                .unwrap()
                .save_path
                .value
                .ends_with("-typed")
        );

        // Outside ItemEdit, the generic input buffer is used.
        state.ui_mode = UiMode::AddDownload;
        state.active_input_mut().push_str("hello");
        assert_eq!(state.input_buffer, "hello");
    }

    #[tokio::test]
    async fn update_downloads_groups_by_folder_and_rebuilds_the_tree() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut config = Config::default();
        for (id, name) in [("b", "Beta"), ("a", "Alpha")] {
            let folder = Folder {
                name: name.to_string(),
                ..Folder::default()
            };
            config.folders.insert(id.to_string(), folder);
        }
        let mut state = TuiState::new(env.app_state(config), &BTreeMap::new());
        let task = DownloadTask::new_with_folder(
            "https://example.org/f".to_string(),
            "b".to_string(),
            PathBuf::from("dl"),
            &BTreeMap::new(),
            None,
        );
        manager.add_download(task).await;

        state.update_downloads(&manager).await;

        // Folders sort by display name, with the history node last.
        assert_eq!(
            state.tree_items,
            [
                FolderTreeItem::Folder("a".to_string()),
                FolderTreeItem::Folder("b".to_string()),
                FolderTreeItem::CompletedNode,
            ]
        );
        assert_eq!(state.folder_display_name("b"), "Beta");
        assert_eq!(state.total_download_count(), 1);
        assert!(state.current_downloads().is_empty());
        state.move_tree_selection_down();
        assert_eq!(state.current_downloads().len(), 1);
    }

    #[tokio::test]
    async fn deleting_the_current_folder_selects_the_one_the_tree_shows() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut config = Config::default();
        for id in ["a", "b", "c"] {
            let folder = Folder {
                name: id.to_string(),
                ..Folder::default()
            };
            config.folders.insert(id.to_string(), folder);
        }
        let mut state = TuiState::new(env.app_state(config), &BTreeMap::new());
        state.update_downloads(&manager).await;
        state.move_tree_selection_down();
        state.sync_current_folder_from_tree();
        assert_eq!(state.current_folder_id, "b");

        state.app_state.config.write().await.folders.remove("b");
        state.update_downloads(&manager).await;
        assert_eq!(state.current_folder_id, "c");
        assert_eq!(
            state.selected_tree_item(),
            Some(&FolderTreeItem::Folder("c".to_string()))
        );

        // The tree shows the history row now, so the first folder is taken.
        state.app_state.config.write().await.folders.remove("c");
        state.update_downloads(&manager).await;
        assert_eq!(state.current_folder_id, "a");
    }

    // The translator is process-wide state, shared with the other tests that
    // call `i18n::init`.
    #[test]
    #[serial_test::serial(i18n)]
    fn messages_follow_the_process_wide_language() {
        let state = test_state();
        let expected =
            |lang: &str| Translator::new(lang, None).t_args("status-normal-busy", &[("count", &3)]);
        assert_ne!(expected("en"), expected("ja"));

        i18n::init("ja", None);
        let japanese = state.t_args("status-normal-busy", &[("count", &3)]);
        i18n::init("en", None);
        let english = state.t_args("status-normal-busy", &[("count", &3)]);

        assert_eq!(japanese, expected("ja"));
        assert_eq!(english, expected("en"));
        assert_eq!(
            state.t("help-title"),
            Translator::new("en", None).t("help-title")
        );
    }
}
