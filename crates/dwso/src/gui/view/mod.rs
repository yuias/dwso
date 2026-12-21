//! What the window draws, as a function of the last snapshot and the window's
//! own state. It touches neither the engine nor the operating system, so a test
//! can run it without a window: the window passes `Output` values on, and a
//! test reads them.

use crate::download::task::{DownloadStatus, format_duration};
use crate::gui::notice;
use crate::gui::style::Look;
use crate::ui::intent::{Intent, Notice, UiEvent};
use crate::ui::queue_view::QueueView;
use crate::ui::snapshot::{Row, Snapshot};
use crate::util::format::format_speed;
use crate::util::i18n::Translator;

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
}

impl Default for ViewState {
    /// Selects no folder yet; the first snapshot chooses one.
    fn default() -> Self {
        Self {
            view: QueueView::Folder(String::new()),
            notice: None,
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
                    self.view = QueueView::Folder(folder.id.clone());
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

pub fn window(ui: &mut egui::Ui, frame: &mut Frame<'_>) {
    let Frame {
        snapshot,
        look,
        state,
        out,
    } = frame;
    let t = &*snapshot.translator;

    egui::Panel::bottom("notice").show(ui, |ui| {
        if let Some(notice) = &state.notice {
            let text = notice::text(t, notice);
            let colour = if notice.is_error() {
                look.palette.error
            } else {
                look.palette.text
            }
            .to_color32();
            ui.colored_label(colour, text);
        } else {
            // Keeps the height of the bar, so that the list does not jump when a
            // notice appears.
            ui.label(" ");
        }
    });

    egui::Panel::left("folders").show(ui, |ui| {
        for folder in &snapshot.folders {
            let selected = matches!(&state.view, QueueView::Folder(id) if id == &folder.id);
            let label = format!("{} ({})", folder.name, folder.rows.len());
            if ui.selectable_label(selected, label).clicked() && !selected {
                state.view = QueueView::Folder(folder.id.clone());
                out.push(Output::Intent(Intent::SelectFolder(folder.id.clone())));
            }
        }
    });

    egui::CentralPanel::default_margins().show(ui, |ui| {
        let rows: &[Row] = match &state.view {
            QueueView::Folder(id) => snapshot
                .folders
                .iter()
                .find(|f| &f.id == id)
                .map_or(&[][..], |f| f.rows.as_slice()),
            QueueView::History => &snapshot.history,
        };
        egui::ScrollArea::both().show(ui, |ui| {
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
}
