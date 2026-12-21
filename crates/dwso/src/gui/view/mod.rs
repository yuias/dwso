//! What the window draws, as a function of the last snapshot and the window's
//! own state. It touches neither the engine nor the operating system, so a test
//! can run it without a window: the window passes `Output` values on, and a
//! test reads them.

mod bars;
pub mod details;
pub mod layout;
pub mod list;
pub mod log;
mod toolbar;
mod tree;

use crate::gui::command::{self, Effect, UiCommand};
use crate::gui::parts::{self, Axis};
use crate::gui::selection::Selection;
use crate::gui::style::Look;
use crate::gui::style::tokens::HAIRLINE;
use crate::ui::intent::{Intent, Notice, UiEvent};
use crate::ui::queue_view::{QueueView, matches_search};
use crate::ui::snapshot::{Row, Snapshot};
use egui::{Id, Rect, Ui, pos2, vec2};
use layout::Panes;
use list::Columns;
use std::borrow::Cow;

/// What a frame asks of the window that owns it.
#[derive(Debug)]
pub enum Output {
    Intent(Intent),
    Paste,
    /// A command that asks in a dialog. The part of the window that has the
    /// dialogs opens it.
    Dialog(UiCommand),
    CloseRequested,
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
        if matches!(effect, Effect::None) {
            return;
        }
        self.notice = None;
        match effect {
            Effect::None => {}
            Effect::Intent(intent) => out.push(Output::Intent(intent)),
            Effect::Paste => out.push(Output::Paste),
            Effect::Dialog(cmd) => out.push(Output::Dialog(cmd)),
            Effect::SelectAll => self.selection.select_all(&rows),
            Effect::ClearSelection => self.selection.clear(),
            Effect::ToggleDetails => self.panes.details = !self.panes.details,
            Effect::ToggleLog => self.panes.log = !self.panes.log,
            Effect::Copy(text) => ctx.copy_text(text),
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
            UiEvent::Notice(notice) => {
                // A refused limit makes no new snapshot, so the box must not
                // go on showing it.
                if matches!(notice, Notice::Failed(_)) {
                    self.limit.sent = None;
                }
                self.notice = Some(notice);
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
    if let Some(rect) = regions.details {
        details::show(ui, rect, frame);
    }
    if let Some(rect) = regions.log {
        log::show(ui, rect, frame);
    }

    toolbar::show(ui, regions.toolbar, frame);
    bars::summary(ui, regions.summary, frame);
    bars::status(ui, regions.status_bar, frame);

    splitters(ui, frame, &regions);
    frame.state.report_focus(frame.out);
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
        panes.tree_width = edge - window.left();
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
