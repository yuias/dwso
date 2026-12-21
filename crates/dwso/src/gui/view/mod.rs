//! What the window draws, as a function of the last snapshot and the window's
//! own state. It touches neither the engine nor the operating system, so a test
//! can run it without a window: the window passes `Output` values on, and a
//! test reads them.

pub mod layout;
mod tree;

use crate::download::task::{DownloadStatus, format_duration};
use crate::gui::notice;
use crate::gui::parts::{self, Axis};
use crate::gui::style::Look;
use crate::gui::style::tokens::{HAIRLINE, SPACE_3};
use crate::ui::intent::{Intent, Notice, UiEvent};
use crate::ui::queue_view::QueueView;
use crate::ui::snapshot::{Row, Snapshot};
use crate::util::format::format_speed;
use crate::util::i18n::Translator;
use egui::{Align, Id, Rect, ScrollArea, Ui, UiBuilder, pos2, vec2};
use layout::Panes;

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
}

impl Default for ViewState {
    /// Selects no folder yet; the first snapshot chooses one.
    fn default() -> Self {
        Self {
            view: QueueView::Folder(String::new()),
            notice: None,
            panes: Panes::default(),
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
        self.view = view;
    }

    /// Takes in what the core reported. The window passes every event here,
    /// including the snapshot that it keeps for drawing.
    pub fn on_event(&mut self, event: UiEvent, out: &mut Vec<Output>) {
        match event {
            UiEvent::Snapshot(snapshot) => {
                let QueueView::Folder(selected) = &self.view else {
                    return;
                };
                if snapshot.folders.iter().any(|f| &f.id == selected) {
                    return;
                }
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
            UiEvent::Notice(notice) => self.notice = Some(notice),
            _ => {}
        }
    }
}

fn status_text(t: &Translator, status: DownloadStatus) -> String {
    t.t(match status {
        DownloadStatus::Pending => "gui-status-pending",
        DownloadStatus::Downloading => "gui-status-downloading",
        DownloadStatus::Paused => "gui-status-paused",
        DownloadStatus::Completed => "gui-status-completed",
        DownloadStatus::Error => "gui-status-error",
        DownloadStatus::Deleted => "gui-status-deleted",
    })
}

fn percent_text(row: &Row) -> String {
    match row.size {
        Some(size) if size > 0 => format!("{}%", (row.downloaded.min(size) * 100 / size)),
        _ => String::new(),
    }
}

/// The rows that the selected tree node shows.
fn rows_of<'a>(snapshot: &'a Snapshot, view: &QueueView) -> &'a [Row] {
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

    // Until the list has a view of its own it is plain text.
    ui.painter()
        .rect_filled(regions.list, 0.0, p.field.to_color32());
    ui.scope_builder(UiBuilder::new().max_rect(regions.list), |ui| {
        let rows = rows_of(frame.snapshot, &frame.state.view);
        ScrollArea::both().auto_shrink(false).show(ui, |ui| {
            egui::Grid::new("rows").striped(true).show(ui, |ui| {
                for row in rows {
                    ui.label(&row.name);
                    ui.label(status_text(t, row.shown_status()));
                    ui.label(percent_text(row));
                    ui.label(row.speed.map(format_speed).unwrap_or_default());
                    ui.label(row.remaining.map(format_duration).unwrap_or_default());
                    ui.end_row();
                }
            });
        });
    });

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
