//! What the window draws, as a function of the last snapshot and the window's
//! own state. It touches neither the engine nor the operating system, so a test
//! can run it without a window: the window passes `Output` values on, and a
//! test reads them. The one exception is `ViewState::on_event`, which asks
//! DirectWrite for the installed font families once, when the settings open;
//! `open_settings` takes the list as an argument for a test.

pub mod bars;
pub mod details;
pub mod dialog;
pub mod layout;
pub mod list;
pub mod log;
pub mod menu;
mod title;
mod toolbar;
pub mod tree;

use crate::app::config::Config;
use crate::gui::close::{self, CloseAction, CloseSource};
use crate::gui::command::{self, Effect, UiCommand};
use crate::gui::dialogs::{self, Dialog};
use crate::gui::font_files;
use crate::gui::keys::{self, AltTap, MENU_KEY, Nav};
use crate::gui::parts::{self, Axis};
use crate::gui::selection::{Selection, Step};
use crate::gui::settings::{Answer, Settings};
use crate::gui::style::Look;
use crate::gui::style::tokens::HAIRLINE;
use crate::gui::title_bar;
use crate::ui::intent::{Intent, Notice, UiEvent};
use crate::ui::item_edit::ItemEditorState;
use crate::ui::queue_view::{QueueView, matches_search};
use crate::ui::snapshot::{Row, Snapshot};
use crate::ui::url_source::{Captured, UrlInput};
use egui::{Event, Id, Pos2, Rect, Ui, pos2, vec2};
use layout::Panes;
use list::Columns;
use menu::Menu;
use std::borrow::Cow;

/// What a frame asks of the window that owns it.
#[derive(Debug)]
pub enum Output {
    Intent(Intent),
    Paste,
    /// A command that asks in a dialog. The part of the window that has the
    /// dialogs opens it.
    Dialog(UiCommand),
    /// The same for a command of the menu of a folder, which carries the
    /// folder that was right-clicked.
    FolderDialog(UiCommand, String),
    /// File > Quit or Ctrl+Q. The window decides what it means: see
    /// [`ViewState::request_close`].
    CloseRequested,
}

/// The parts of the window that a key can be sent to by Tab.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Zone {
    Tree,
    List,
    Details,
    Log,
}

/// The number box of the toolbar: the text that is typed, and the value that
/// was sent and that no snapshot has shown yet.
#[derive(Debug, Default)]
pub struct LimitBox {
    pub text: String,
    pub sent: Option<u32>,
    /// The limit that the snapshots had when the value was sent.
    pub sent_from: usize,
}

/// Where a drag from another program would drop if it were released now.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DropTarget {
    /// The folder that the downloads would go to.
    pub folder: String,
    /// The pointer is on the row of that folder. Otherwise it is anywhere
    /// else, and the list is the target that is outlined, also while History
    /// is shown and the folder is the one selected before.
    pub on_row: bool,
}

/// What the About dialog tells; the host knows both.
#[derive(Debug, Default, Clone)]
pub struct AboutInfo {
    pub version: String,
    pub pipe: String,
}

/// What the view remembers between frames.
#[derive(Debug)]
pub struct ViewState {
    pub view: QueueView,
    pub notice: Option<Notice>,
    pub panes: Panes,
    pub columns: Columns,
    pub selection: Selection,
    /// The search of History; the other views have none.
    pub search: String,
    pub limit: LimitBox,
    /// The open menu, if any.
    pub menu: Option<Menu>,
    /// Where the keys of the list and the tree act, and whether a ring shows
    /// it: the ring appears when a key moved the zone, not for a click.
    pub zone: Zone,
    pub zone_ring: bool,
    /// A text field had the keyboard focus at the end of the last frame. A key
    /// goes to the field then; the window runs no command for it.
    pub text_focused: bool,
    /// How many rows the list shows, for the Page keys.
    pub page_rows: usize,
    /// The list is to scroll to the focused row, after a key moved it.
    pub reveal_focus: bool,
    /// A tap on Alt in progress, which opens the first menu.
    pub alt: AltTap,
    /// Where the pointer was in the last frame, and whether it moved.
    pub pointer: Option<Pos2>,
    pub pointer_moved: bool,
    /// Where the items of the menu bar were drawn in the last frame.
    pub bar_rects: [Rect; 5],
    /// How the buttons of the window look, which the host sets for a frame.
    pub title: title_bar::Shown,
    /// Where the parts of the title bar are after a frame, for the host.
    pub title_zones: title_bar::Zones,
    /// The folder that was selected last, for what goes to a folder while
    /// History is shown.
    pub last_folder: String,
    /// The open dialog, if any. It keeps what was typed in it while
    /// snapshots come in.
    pub dialog: Option<Dialog>,
    /// The question before the window ends. It comes before every other
    /// dialog, which is not drawn and takes no key while it is open, and comes
    /// back with what was typed in it when the question is answered with Cancel.
    pub closing: Option<dialogs::Close>,
    /// The settings were asked for, and the core has not answered yet. Only
    /// then does an answer open the dialog: the same answer also follows a
    /// reload, which must not bring back a dialog that was closed.
    pub settings_wanted: bool,
    /// A new folder was asked for by the window, and the core has not answered
    /// yet: the answer opens the settings on it.
    pub folder_wanted: bool,
    /// What an input method is composing, which Enter and Escape must not cut.
    pub composition: dialog::Composition,
    /// The number of the last request that was sent and gets an answer with
    /// its number: a preview, or OK of the settings.
    pub requests: u64,
    pub about: AboutInfo,
    /// The rows of the folders that the tree showed in the last frame, with
    /// the part of each that is visible: what a drop is placed by.
    pub folder_rows: Vec<(Rect, String)>,
    /// A drag from another program is over the window.
    pub drag: Option<DropTarget>,
}

impl Default for ViewState {
    /// Selects no folder yet; the first snapshot chooses one.
    fn default() -> Self {
        Self {
            view: QueueView::Folder(String::new()),
            notice: None,
            panes: Panes::default(),
            columns: Columns::default(),
            selection: Selection::new(QueueView::Folder(String::new())),
            search: String::new(),
            limit: LimitBox::default(),
            menu: None,
            zone: Zone::List,
            zone_ring: false,
            text_focused: false,
            page_rows: 1,
            reveal_focus: false,
            alt: AltTap::default(),
            pointer: None,
            pointer_moved: false,
            bar_rects: [Rect::NOTHING; 5],
            title: title_bar::Shown::default(),
            title_zones: title_bar::Zones::default(),
            last_folder: String::new(),
            dialog: None,
            closing: None,
            settings_wanted: false,
            folder_wanted: false,
            composition: dialog::Composition::default(),
            requests: 0,
            about: AboutInfo::default(),
            folder_rows: Vec::new(),
            drag: None,
        }
    }
}

pub struct Frame<'a> {
    pub snapshot: &'a Snapshot,
    pub look: &'a Look,
    pub state: &'a mut ViewState,
    pub out: &'a mut Vec<Output>,
}

impl ViewState {
    /// Shows another folder, or History.
    pub fn show(&mut self, view: QueueView) {
        self.selection.set_view(view.clone());
        self.view = view;
        self.remember_folder();
    }

    /// The rows of the list that is shown: the folder's, or those of History
    /// that match the search.
    pub fn shown_rows<'a>(&self, snapshot: &'a Snapshot) -> Cow<'a, [Row]> {
        let rows = rows_of(snapshot, &self.view);
        if self.view != QueueView::History || self.search.is_empty() {
            return Cow::Borrowed(rows);
        }
        let search = self.search.to_lowercase();
        Cow::Owned(
            rows.iter()
                .filter(|row| matches_search(&row.name, &search))
                .cloned()
                .collect(),
        )
    }

    /// Runs a command of the toolbar, a menu or a key for the selection as it
    /// is now. A command that cannot run does nothing. The notice of the last
    /// action goes away before the next one starts.
    pub fn run(
        &mut self,
        cmd: UiCommand,
        snapshot: &Snapshot,
        ctx: &egui::Context,
        out: &mut Vec<Output>,
    ) {
        let rows = self.shown_rows(snapshot);
        let effect = command::effect(cmd, snapshot, &rows, &self.selection);
        self.carry_out(effect, snapshot, &rows, None, ctx, out);
    }

    /// Runs a command of the menu of `folder`, which acts on that folder and
    /// not on the one that is shown.
    pub fn run_in_folder(
        &mut self,
        cmd: UiCommand,
        snapshot: &Snapshot,
        folder: &str,
        ctx: &egui::Context,
        out: &mut Vec<Output>,
    ) {
        let rows = self.shown_rows(snapshot);
        let effect = command::folder_effect(cmd, snapshot, folder);
        self.carry_out(effect, snapshot, &rows, Some(folder), ctx, out);
    }

    /// Does what a command decided. `rows` are those of the list that is
    /// shown; `folder` is the one that a folder command was for.
    fn carry_out(
        &mut self,
        effect: Effect,
        snapshot: &Snapshot,
        rows: &[Row],
        folder: Option<&str>,
        ctx: &egui::Context,
        out: &mut Vec<Output>,
    ) {
        if matches!(effect, Effect::None) {
            return;
        }
        self.notice = None;
        match effect {
            Effect::None => {}
            Effect::Intent(intent) => {
                if matches!(intent, Intent::CreateFolder) {
                    self.folder_wanted = true;
                }
                out.push(Output::Intent(intent));
            }
            Effect::Paste => out.push(Output::Paste),
            Effect::Close => out.push(Output::CloseRequested),
            Effect::Dialog(cmd) => {
                self.open_dialog(cmd, snapshot, rows, folder);
                if cmd == UiCommand::OpenSettings {
                    // The dialog opens when the core sends the config.
                    self.settings_wanted = true;
                    out.push(Output::Intent(Intent::OpenSettings));
                }
                out.push(match folder {
                    Some(folder) => Output::FolderDialog(cmd, folder.to_string()),
                    None => Output::Dialog(cmd),
                });
            }
            Effect::SelectAll => self.selection.select_all(rows),
            Effect::ClearSelection => self.selection.clear(),
            Effect::ToggleDetails => self.panes.details = !self.panes.details,
            Effect::ToggleLog => self.panes.log = !self.panes.log,
            Effect::Copy(text) => ctx.copy_text(text),
        }
        self.report_focus(out);
    }

    /// Opens the dialog of a command, with its targets as they are now: a
    /// click on another row, or a snapshot, does not change what it acts on
    /// afterwards. A command with no dialog yet does nothing.
    fn open_dialog(
        &mut self,
        cmd: UiCommand,
        snapshot: &Snapshot,
        rows: &[Row],
        folder: Option<&str>,
    ) {
        let opened = match cmd {
            UiCommand::AddDialog if folder.is_none() => {
                let target = self.target_folder();
                snapshot
                    .folders
                    .iter()
                    .find(|entry| entry.id == target)
                    .map(|entry| {
                        Dialog::Add(dialogs::Add::open(entry.id.clone(), entry.name.clone()))
                    })
            }
            UiCommand::Edit => {
                // The details of the task are in the snapshot only for the
                // focused row, so a snapshot that is behind the focus waits
                // for the next key press.
                let focus = self.selection.focus();
                snapshot
                    .focused
                    .as_deref()
                    .filter(|task| Some(task.id) == focus)
                    .map(|task| {
                        let state = ItemEditorState::from_task(task, self.selection.targets(rows));
                        Dialog::Edit(dialogs::Edit::open(state))
                    })
            }
            UiCommand::Delete => {
                let targets: Vec<&Row> = rows
                    .iter()
                    .filter(|row| self.selection.contains(row.id))
                    .collect();
                Some(Dialog::Delete(dialogs::Delete::open(&targets)))
            }
            UiCommand::DeleteFolderTasks => {
                let target = match (folder, self.selection.view()) {
                    (Some(folder), _) => Some(folder.to_string()),
                    (None, QueueView::Folder(id)) => Some(id.clone()),
                    (None, QueueView::History) => None,
                };
                target.map(|folder| Dialog::DeleteAll(dialogs::DeleteAll::open(folder)))
            }
            UiCommand::Shortcuts => Some(Dialog::Shortcuts(dialogs::Shortcuts)),
            UiCommand::About => Some(Dialog::About(dialogs::About::open(
                self.about.version.clone(),
                self.about.pipe.clone(),
            ))),
            _ => None,
        };
        if opened.is_some() {
            self.dialog = opened;
        }
    }

    /// Opens the settings on a config that the core reported. `families` are
    /// the installed fonts, which a caller reads once for the dialog.
    pub fn open_settings(
        &mut self,
        config: Config,
        script_files: Vec<String>,
        families: Vec<String>,
    ) {
        // Whatever asked for the dialog has its answer now.
        self.settings_wanted = false;
        self.dialog = Some(Dialog::Settings(Box::new(Settings::open(
            config,
            script_files,
            families,
        ))));
    }

    /// Whether a drop may be taken: not while a dialog is open.
    pub fn accepts_drops(&self) -> bool {
        self.dialog.is_none() && self.closing.is_none()
    }

    /// Something asks the window to end. Gives what the window has to do; for
    /// `Ask` the question is open by now.
    ///
    /// While the question is open another request from the window's own
    /// buttons does nothing more, so a second click on the close button is no
    /// answer. A request from the pipe or the tray ends dwso at once, with the
    /// question and any other dialog, and its unsaved changes, open.
    pub fn request_close(
        &mut self,
        source: CloseSource,
        snapshot: &Snapshot,
        tray_ready: bool,
    ) -> CloseAction {
        let action = close::close_action(
            snapshot.gui.on_close(),
            close::in_flight(snapshot),
            source,
            tray_ready,
        );
        let from_window = matches!(source, CloseSource::WindowButton | CloseSource::QuitCommand);
        if self.closing.is_some() && from_window {
            return CloseAction::Ask;
        }
        match action {
            CloseAction::Quit => {}
            CloseAction::Ask => {
                self.menu = None;
                self.closing = Some(dialogs::Close);
            }
            // The window goes out of sight, so a dialog would be waiting for
            // an answer that nobody sees. A settings draft is dropped, as it
            // is when the window closes.
            CloseAction::Hide => {
                self.menu = None;
                self.dialog = None;
                self.settings_wanted = false;
                self.folder_wanted = false;
                self.drag = None;
            }
        }
        action
    }

    /// Where a drop at `pos` goes. The History row and anything that is no
    /// folder row mean the selected folder, which in History is the one that
    /// was selected last.
    pub fn drop_target(&self, pos: Pos2) -> DropTarget {
        DropTarget {
            folder: tree::drop_folder(pos, &self.folder_rows, self.target_folder()),
            on_row: tree::row_at(pos, &self.folder_rows).is_some(),
        }
    }

    /// The pointer of a drag moved to `pos`. Gives whether the target
    /// changed, which is the only case that needs another frame.
    pub fn drag_over(&mut self, pos: Pos2) -> bool {
        let target = self.drop_target(pos);
        if self.drag.as_ref() == Some(&target) {
            return false;
        }
        self.drag = Some(target);
        true
    }

    /// The drag left the window. Gives whether there was a target to remove.
    pub fn drag_leave(&mut self) -> bool {
        self.drag.take().is_some()
    }

    /// The drag was dropped at `pos`: the feedback goes, and the downloads are
    /// registered for the folder that is there. The selection stays where it
    /// is, so a drop on another folder does not switch to it.
    pub fn drop_data(&mut self, pos: Pos2, data: Captured, out: &mut Vec<Output>) {
        self.drag = None;
        out.push(Output::Intent(Intent::Register {
            input: UrlInput::Dropped(data),
            folder: self.drop_target(pos).folder,
        }));
    }

    /// Closes the open menu, if any.
    pub fn close_menu(&mut self) {
        self.menu = None;
    }

    /// The folder that new downloads go to when they come from outside the
    /// list: the selected one, or in History the one that was selected before.
    pub fn target_folder(&self) -> &str {
        match &self.view {
            QueueView::Folder(id) => id,
            QueueView::History => &self.last_folder,
        }
    }

    fn remember_folder(&mut self) {
        if let QueueView::Folder(id) = &self.view
            && *id != self.last_folder
        {
            self.last_folder.clone_from(id);
        }
    }

    /// Reads the keys and the pointer of the frame before anything is drawn,
    /// so that a key's effect shows in the same frame. A key goes to one
    /// place: a text field that has the focus, else an open dialog, else an
    /// open menu, else the window.
    fn begin_frame(&mut self, ctx: &egui::Context, snapshot: &Snapshot, out: &mut Vec<Output>) {
        let (events, pointer) =
            ctx.input(|input| (input.events.clone(), input.pointer.hover_pos()));
        self.pointer_moved = pointer != self.pointer;
        self.pointer = pointer;
        let tapped = self.alt.feed(&events);
        self.composition.feed(&events);
        if events
            .iter()
            .any(|event| matches!(event, Event::WindowFocused(false)))
        {
            self.menu = None;
        }
        // A dialog reads its own keys; they are not the window's.
        if self.dialog.is_some() || self.closing.is_some() || self.text_focused {
            return;
        }
        let presses: Vec<_> = events
            .iter()
            .filter_map(|event| match event {
                Event::Key {
                    key,
                    pressed: true,
                    repeat,
                    modifiers,
                    ..
                } => Some((*key, *modifiers, *repeat)),
                _ => None,
            })
            .collect();

        if self.menu.is_some() {
            let presses: Vec<_> = presses
                .iter()
                .map(|(key, modifiers, _)| menu::Press {
                    key: *key,
                    alt: modifiers.alt,
                    ctrl: modifiers.ctrl || modifiers.command,
                    shift: modifiers.shift,
                })
                .collect();
            menu::keys(self, snapshot, out, ctx, &presses, tapped);
            return;
        }

        if tapped {
            menu::open_by_key(self, snapshot, menu::Bar::File);
            return;
        }
        for (key, modifiers, repeat) in presses {
            if key == MENU_KEY && !modifiers.any() {
                menu::open_by_key(self, snapshot, menu::Bar::File);
                return;
            }
            if let Some(cmd) = keys::command_for(key, modifiers) {
                if !repeat {
                    self.run(cmd, snapshot, ctx, out);
                }
            } else if let Some((nav, extend)) = keys::nav_for(key, modifiers) {
                self.navigate(nav, extend, snapshot, out);
            }
            if self.menu.is_some() {
                return;
            }
        }
    }

    /// A click in a zone makes it the zone of the keys, without a ring.
    fn pick_zone(&mut self, ui: &Ui, regions: &layout::Regions) {
        let Some(at) = ui.input(|input| {
            input
                .pointer
                .any_pressed()
                .then(|| input.pointer.interact_pos())
                .flatten()
        }) else {
            return;
        };
        let zones = [
            (Zone::Tree, Some(regions.tree)),
            (Zone::List, Some(regions.list)),
            (Zone::Details, regions.details),
            (Zone::Log, regions.log),
        ];
        if let Some((zone, _)) = zones
            .iter()
            .find(|(_, rect)| rect.is_some_and(|rect| rect.contains(at)))
        {
            self.zone = *zone;
            self.zone_ring = false;
        }
    }

    fn paint_zone_ring(&self, ui: &Ui, regions: &layout::Regions, look: &Look) {
        if !self.zone_ring {
            return;
        }
        let rect = match self.zone {
            Zone::Tree => Some(regions.tree),
            Zone::List => Some(regions.list),
            Zone::Details => regions.details,
            Zone::Log => regions.log,
        };
        if let Some(rect) = rect {
            parts::focus_ring(ui.painter(), rect, look);
        }
    }

    /// A key that moves within the window: Tab between the zones, the other
    /// keys in the zone that has them.
    fn navigate(&mut self, nav: Nav, extend: bool, snapshot: &Snapshot, out: &mut Vec<Output>) {
        let zones = [
            (Zone::Tree, true),
            (Zone::List, true),
            (Zone::Details, self.panes.details),
            (Zone::Log, self.panes.log),
        ];
        match nav {
            Nav::NextZone | Nav::PreviousZone => {
                let shown: Vec<Zone> = zones
                    .iter()
                    .filter(|(_, shown)| *shown)
                    .map(|(zone, _)| *zone)
                    .collect();
                let at = shown
                    .iter()
                    .position(|zone| *zone == self.zone)
                    .unwrap_or(0);
                let to = if nav == Nav::NextZone {
                    (at + 1) % shown.len()
                } else {
                    (at + shown.len() - 1) % shown.len()
                };
                self.zone = shown[to];
                self.zone_ring = true;
            }
            _ => {
                let step = match nav {
                    Nav::Up => Step::Rows(-1),
                    Nav::Down => Step::Rows(1),
                    Nav::Home => Step::First,
                    Nav::End => Step::Last,
                    Nav::PageUp => Step::Rows(-(self.page_rows as isize)),
                    Nav::PageDown => Step::Rows(self.page_rows as isize),
                    Nav::NextZone | Nav::PreviousZone => return,
                };
                match self.zone {
                    Zone::List => {
                        let rows = self.shown_rows(snapshot);
                        self.selection.step(&rows, step, extend);
                        self.reveal_focus = true;
                        self.notice = None;
                        self.report_focus(out);
                    }
                    Zone::Tree => self.step_tree(step, snapshot, out),
                    // The panes below scroll with the pointer.
                    Zone::Details | Zone::Log => {}
                }
            }
        }
    }

    /// Shows the next or previous node of the tree: the folders, then History.
    fn step_tree(&mut self, step: Step, snapshot: &Snapshot, out: &mut Vec<Output>) {
        let mut views: Vec<QueueView> = snapshot
            .folders
            .iter()
            .map(|folder| QueueView::Folder(folder.id.clone()))
            .collect();
        views.push(QueueView::History);
        let at = views
            .iter()
            .position(|view| *view == self.view)
            .unwrap_or(0);
        let last = views.len() - 1;
        let to = match step {
            Step::First => 0,
            Step::Last => last,
            Step::Rows(n) => at.saturating_add_signed(n).min(last),
        };
        if to == at {
            return;
        }
        self.show(views[to].clone());
        if let QueueView::Folder(id) = &self.view {
            out.push(Output::Intent(Intent::SelectFolder(id.clone())));
        }
        self.report_focus(out);
    }

    /// Tells the core which row has the focus, when that changed since the
    /// last time. The details and the log of the window follow it.
    pub fn report_focus(&mut self, out: &mut Vec<Output>) {
        if let Some(focus) = self.selection.take_focus_change() {
            out.push(Output::Intent(Intent::Focus(focus)));
        }
    }

    /// Takes in what the core reported. The window passes every event here,
    /// including the snapshot that it keeps for drawing.
    pub fn on_event(&mut self, event: UiEvent, out: &mut Vec<Output>) {
        match event {
            UiEvent::Snapshot(snapshot) => {
                let missing = match &self.view {
                    QueueView::Folder(selected) => {
                        !snapshot.folders.iter().any(|f| &f.id == selected)
                    }
                    QueueView::History => false,
                };
                if missing {
                    // The selected folder was deleted, or none was selected yet.
                    let fallback = snapshot
                        .folders
                        .iter()
                        .find(|f| f.is_default)
                        .or_else(|| snapshot.folders.first());
                    if let Some(folder) = fallback {
                        self.show(QueueView::Folder(folder.id.clone()));
                        out.push(Output::Intent(Intent::SelectFolder(folder.id.clone())));
                    }
                }
                // The limit that was sent is shown until a snapshot has it, or
                // another one: a limit that changed meanwhile wins.
                if self.limit.sent.is_some_and(|sent| {
                    sent as usize == snapshot.limit || snapshot.limit != self.limit.sent_from
                }) {
                    self.limit.sent = None;
                }
                // Rows come and go with every snapshot: the selection drops
                // those that are gone, and the focus may have to move.
                self.selection.reconcile(&self.shown_rows(&snapshot));
                self.report_focus(out);
            }
            UiEvent::Preview { request, result } => {
                if let Some(Dialog::Add(add)) = &mut self.dialog {
                    add.on_preview(request, &result);
                }
            }
            UiEvent::Notice(notice) => {
                // A refused limit makes no new snapshot, so the box must not
                // go on showing it.
                if matches!(notice, Notice::Failed(_)) {
                    self.limit.sent = None;
                }
                // The settings show the notices that come while they are open.
                match &mut self.dialog {
                    Some(Dialog::Settings(settings)) => settings.on_notice(notice),
                    _ => self.notice = Some(notice),
                }
            }
            UiEvent::Settings {
                config,
                script_files,
            } => {
                // The question is answered, whichever way the dialog opened.
                let wanted = std::mem::take(&mut self.settings_wanted);
                match &mut self.dialog {
                    Some(Dialog::Settings(settings)) => {
                        settings.on_settings(*config, script_files);
                    }
                    None if wanted => {
                        self.open_settings(*config, script_files, font_files::families());
                    }
                    // Another dialog is open, or nobody asked: nothing to open.
                    _ => {}
                }
            }
            UiEvent::FolderCreated {
                id,
                config,
                script_files,
            } => match &mut self.dialog {
                Some(Dialog::Settings(settings)) => {
                    // The window's request for a folder is answered, however the
                    // dialog came to be open.
                    self.folder_wanted = false;
                    settings.on_folder_created(&id, &config, script_files);
                }
                // From the toolbar or the menu: the settings open on the new
                // folder, whose name is the one thing to type.
                None if self.folder_wanted => {
                    self.folder_wanted = false;
                    self.open_settings(*config, script_files, font_files::families());
                    if let Some(Dialog::Settings(settings)) = &mut self.dialog {
                        settings.show_new_folder(&id);
                    }
                }
                // Another dialog is open, and is not replaced.
                _ => self.folder_wanted = false,
            },
            UiEvent::FolderDeleted(id) => {
                if let Some(Dialog::Settings(settings)) = &mut self.dialog {
                    settings.on_folder_deleted(&id);
                }
            }
            UiEvent::SettingsApplied { request, result } => {
                let answer = match &mut self.dialog {
                    Some(Dialog::Settings(settings)) => {
                        settings.on_applied(request, result.clone())
                    }
                    _ => Answer::Foreign,
                };
                match (answer, result) {
                    (Answer::Done, _) => self.dialog = None,
                    // A refusal that this dialog did not ask for is not lost:
                    // the user cancelled while the core was working, or the
                    // window was closed. It is shown like any other notice, in
                    // the note of the settings if they are open again, else in
                    // the status bar.
                    (Answer::Foreign, Err(error)) => match &mut self.dialog {
                        Some(Dialog::Settings(settings)) => settings.on_stale_refusal(error),
                        _ => self.notice = Some(Notice::Failed(error.error)),
                    },
                    _ => {}
                }
            }
            _ => {}
        }
    }
}

/// The rows that the selected tree node shows.
pub fn rows_of<'a>(snapshot: &'a Snapshot, view: &QueueView) -> &'a [Row] {
    match view {
        QueueView::Folder(id) => snapshot
            .folders
            .iter()
            .find(|f| &f.id == id)
            .map_or(&[][..], |f| f.rows.as_slice()),
        QueueView::History => &snapshot.history,
    }
}

/// The edge of a bar that has a line along it, as the bars of the mock.
#[derive(Clone, Copy)]
enum Line {
    None,
    Top,
    Bottom,
}

fn bar(ui: &Ui, rect: Rect, look: &Look, line: Line) {
    let p = look.palette;
    let painter = ui.painter();
    painter.rect_filled(rect, 0.0, p.chrome.to_color32());
    let line = match line {
        Line::Top => Rect::from_min_size(rect.min, vec2(rect.width(), HAIRLINE)),
        Line::Bottom => Rect::from_min_max(pos2(rect.left(), rect.bottom() - HAIRLINE), rect.max),
        Line::None => return,
    };
    painter.rect_filled(line, 0.0, p.line.to_color32());
}

pub fn window(ui: &mut Ui, frame: &mut Frame<'_>) {
    let look = frame.look;
    let p = look.palette;
    let window = ui.max_rect();
    let regions = layout::regions(window, &frame.state.panes, &look.sizes);
    frame.state.begin_frame(ui.ctx(), frame.snapshot, frame.out);
    frame.state.pick_zone(ui, &regions);

    ui.painter().rect_filled(window, 0.0, p.frame.to_color32());
    bar(ui, regions.menu_bar, look, Line::None);
    bar(ui, regions.toolbar, look, Line::Top);
    bar(ui, regions.summary, look, Line::Bottom);
    bar(ui, regions.status_bar, look, Line::Top);
    if let Some(rect) = regions.details {
        ui.painter().rect_filled(rect, 0.0, p.surface.to_color32());
    }
    if let Some(rect) = regions.log {
        ui.painter().rect_filled(rect, 0.0, p.field.to_color32());
    }

    tree::show(ui, regions.tree, frame);

    list::show(ui, regions.list, frame);
    if frame.state.drag.as_ref().is_some_and(|drag| !drag.on_row) {
        parts::drop_outline(ui.painter(), regions.list, look);
    }
    if let Some(rect) = regions.details {
        details::show(ui, rect, frame);
    }
    if let Some(rect) = regions.log {
        log::show(ui, rect, frame);
    }

    toolbar::show(ui, regions.toolbar, frame);
    bars::summary(ui, regions.summary, frame);
    bars::status(ui, regions.status_bar, frame);
    menu::bar(ui, regions.menu_bar, frame);
    title::show(ui, regions.menu_bar, frame);

    splitters(ui, frame, &regions);
    frame.state.paint_zone_ring(ui, &regions, look);
    frame.state.report_focus(frame.out);
    menu::overlay(ui.ctx(), frame);
    show_dialog(ui.ctx(), frame);
    frame.state.text_focused = ui.ctx().text_edit_focused();
    frame.state.title_zones = title::zones(regions.menu_bar, frame);
}

/// Draws the open dialog over everything else, and closes it when it is done.
fn show_dialog(ctx: &egui::Context, frame: &mut Frame<'_>) {
    let state = &mut *frame.state;
    // The question comes first, and is the only dialog that is drawn: every
    // dialog reads Enter and Escape for itself, so a second one would answer it.
    if let Some(mut closing) = state.closing.take() {
        let mut env = dialogs::Env {
            ctx,
            look: frame.look,
            snapshot: frame.snapshot,
            composition: &state.composition,
            requests: &mut state.requests,
            out: frame.out,
        };
        if closing.show(&mut env) {
            state.closing = Some(closing);
        } else {
            ctx.request_repaint();
        }
        return;
    }
    let Some(mut dialog) = state.dialog.take() else {
        return;
    };
    let mut env = dialogs::Env {
        ctx,
        look: frame.look,
        snapshot: frame.snapshot,
        composition: &state.composition,
        requests: &mut state.requests,
        out: frame.out,
    };
    if dialog.show(&mut env) {
        state.dialog = Some(dialog);
    } else {
        ctx.request_repaint();
    }
}

/// The splitters come after the regions, so that their hit areas are above
/// the neighbours'. A drag changes `panes`, which the next frame lays out;
/// the frame is asked for here.
fn splitters(ui: &mut Ui, frame: &mut Frame<'_>, regions: &layout::Regions) {
    let (look, t) = (frame.look, &*frame.snapshot.translator);
    let window = ui.max_rect();
    let panes = &mut frame.state.panes;
    let before = panes.clone();

    let name = t.t("gui-folders");
    if let Some(edge) = parts::splitter(
        ui,
        Id::unique(("splitter", "tree")),
        regions.tree_splitter,
        Axis::Vertical,
        &name,
        look,
    ) {
        panes.tree_width = Some(edge - window.left());
    }
    if let (Some(line), Some(lower)) = (regions.lower_splitter, regions.lower) {
        let name = t.t(if panes.details {
            "gui-details"
        } else {
            "gui-log"
        });
        if let Some(edge) = parts::splitter(
            ui,
            Id::unique(("splitter", "lower")),
            line,
            Axis::Horizontal,
            &name,
            look,
        ) {
            panes.lower_height = Some(lower.bottom() - edge - HAIRLINE);
        }
    }
    if let (Some(line), Some(lower)) = (regions.details_splitter, regions.lower) {
        let name = t.t("gui-log");
        if let Some(edge) = parts::splitter(
            ui,
            Id::unique(("splitter", "details")),
            line,
            Axis::Vertical,
            &name,
            look,
        ) {
            panes.details_share = (edge - lower.left()) / (lower.width() - HAIRLINE);
        }
    }
    if *panes != before {
        ui.ctx().request_repaint();
    }
}
