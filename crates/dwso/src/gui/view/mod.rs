//! What the window draws, as a function of the last snapshot and the window's
//! own state. It touches neither the engine nor the operating system, so a test
//! can run it without a window: the window passes `Output` values on, and a
//! test reads them.

pub mod details;
pub mod layout;
pub mod list;
pub mod log;
mod tree;

use crate::gui::notice;
use crate::gui::parts::{self, Axis};
use crate::gui::selection::Selection;
use crate::gui::style::Look;
use crate::gui::style::tokens::{HAIRLINE, SPACE_3};
use crate::ui::intent::{Intent, Notice, UiEvent};
use crate::ui::queue_view::QueueView;
use crate::ui::snapshot::{Row, Snapshot};
use egui::{Align, Id, Rect, Ui, pos2, vec2};
use layout::Panes;
use list::Columns;

/// What a frame asks of the window that owns it.
#[derive(Debug)]
pub enum Output {
    Intent(Intent),
    Paste,
    CloseRequested,
}

/// What the view remembers between frames.
#[derive(Debug)]
pub struct ViewState {
    pub view: QueueView,
    pub notice: Option<Notice>,
    pub panes: Panes,
    pub columns: Columns,
    pub selection: Selection,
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
                // Rows come and go with every snapshot: the selection drops
                // those that are gone, and the focus may have to move.
                self.selection.reconcile(rows_of(&snapshot, &self.view));
                self.report_focus(out);
            }
            UiEvent::Notice(notice) => self.notice = Some(notice),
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
    let t = &*frame.snapshot.translator;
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

    // Until the status bar has a view of its own it shows the notice as text.
    if let Some(notice) = &frame.state.notice {
        let colour = if notice.is_error() { p.error } else { p.text };
        let galley = ui.painter().layout_no_wrap(
            notice::text(t, notice),
            parts::body_font(ui),
            colour.to_color32(),
        );
        let area = Rect::from_min_max(
            pos2(
                regions.status_bar.left() + SPACE_3,
                regions.status_bar.top(),
            ),
            regions.status_bar.max,
        );
        parts::paint_text(ui.painter(), galley, area, Align::Min);
    }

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
