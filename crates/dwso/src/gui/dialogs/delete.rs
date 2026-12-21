//! The confirmations of a delete: the selected downloads, and all downloads of
//! a folder. A delete moves downloads to History, where Undo can get them back.

use super::{Env, paragraph, present};
use crate::download::task::DownloadStatus;
use crate::gui::icons;
use crate::gui::parts;
use crate::gui::style::tokens::{HAIRLINE, ICON_SIZE, RADIUS_MD, SPACE_3, SPACE_5};
use crate::gui::view::Output;
use crate::gui::view::dialog::{self, Action, Button, Card};
use crate::ui::intent::Intent;
use crate::ui::snapshot::Row;
use egui::{Align, CornerRadius, Id, Sense, Stroke, StrokeKind, Ui, pos2, vec2};
use uuid::Uuid;

/// At most this many names are listed; the rest is counted.
const NAMES_SHOWN: usize = 8;

/// A download as the list of the dialog shows it.
#[derive(Debug, Clone)]
struct Entry {
    id: Uuid,
    name: String,
    status: DownloadStatus,
}

/// Delete of the selected downloads. The targets are fixed when the dialog
/// opens; the ones that are gone when it is confirmed are left out.
#[derive(Debug)]
pub struct Delete {
    entries: Vec<Entry>,
}

impl Delete {
    /// `rows` are the targets, in queue order.
    pub fn open(rows: &[&Row]) -> Self {
        Self {
            entries: rows
                .iter()
                .map(|row| Entry {
                    id: row.id,
                    name: row.name.clone(),
                    status: row.shown_status(),
                })
                .collect(),
        }
    }

    /// Draws a frame of the dialog. False when it was closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        let ids: Vec<Uuid> = self.entries.iter().map(|entry| entry.id).collect();
        let alive = present(env.snapshot, &ids);
        let entries: Vec<&Entry> = self
            .entries
            .iter()
            .filter(|entry| alive.contains(&entry.id))
            .collect();
        // Nothing is left to delete.
        if entries.is_empty() {
            return false;
        }
        let t = &*env.snapshot.translator;
        let one = entries.len() == 1;
        let title = if one {
            t.t("confirm-delete-single")
        } else {
            t.t_args("confirm-delete-multiple", &[("count", &entries.len())])
        };
        let note = t.t(if one {
            "gui-delete-note-one"
        } else {
            "gui-delete-note"
        });
        let more = (entries.len() > NAMES_SHOWN).then(|| {
            t.t_args(
                "gui-delete-more",
                &[("count", &(entries.len() - NAMES_SHOWN))],
            )
        });
        let (cancel, delete, close) = (
            t.t("dialog-choice-cancel"),
            t.t("gui-cmd-delete"),
            t.t("gui-close"),
        );
        let buttons = [
            Button {
                label: &cancel,
                primary: false,
                enabled: true,
            },
            Button {
                label: &delete,
                primary: true,
                enabled: true,
            },
        ];
        let card = Card {
            id: Id::unique("dialogdelete"),
            title: &title,
            close: &close,
            wide: false,
        };
        let look = env.look;
        let shown = &entries[..entries.len().min(NAMES_SHOWN)];
        let action = dialog::show(
            env.ctx,
            look,
            env.composition,
            &card,
            &buttons,
            Some(1),
            |ui, width| {
                name_list(ui, width, shown, more.as_deref(), look);
                ui.add_space(SPACE_5);
                paragraph(ui, width, &note, look);
            },
        );
        match action {
            None => true,
            Some(Action::Cancel | Action::Button(0)) => false,
            Some(Action::Button(_)) => {
                let targets = entries.iter().map(|entry| entry.id).collect();
                env.out.push(Output::Intent(Intent::Delete(targets)));
                false
            }
        }
    }
}

/// The names of a confirmation: a box with one row for each, cut with an
/// ellipsis, and a last row that counts the names that are not listed.
fn name_list(
    ui: &mut Ui,
    width: f32,
    entries: &[&Entry],
    more: Option<&str>,
    look: &crate::gui::style::Look,
) {
    let p = look.palette;
    let row_height = look.sizes.row_height;
    let rows = entries.len() + usize::from(more.is_some());
    let height = rows as f32 * row_height + 2.0 * HAIRLINE;
    let (rect, _) = ui.allocate_exact_size(vec2(width, height), Sense::hover());
    let radius = CornerRadius::same(RADIUS_MD as u8);
    ui.painter().rect_filled(rect, radius, p.field.to_color32());
    ui.painter().rect_stroke(
        rect,
        radius,
        Stroke::new(HAIRLINE, p.border.to_color32()),
        StrokeKind::Inside,
    );
    let font = parts::body_font(ui);
    let inner = rect.shrink(HAIRLINE);
    let name_left = inner.left() + SPACE_3 + ICON_SIZE + SPACE_3;
    for (index, entry) in entries.iter().enumerate() {
        let row = egui::Rect::from_min_size(
            pos2(inner.left(), inner.top() + index as f32 * row_height),
            vec2(inner.width(), row_height),
        );
        icons::paint(
            ui.painter(),
            parts::status_icon(entry.status),
            parts::icon_rect(pos2(row.left() + SPACE_3 + ICON_SIZE / 2.0, row.center().y)),
            parts::status_colour(look, entry.status).to_color32(),
        );
        let area = egui::Rect::from_min_max(
            pos2(name_left, row.top()),
            pos2(row.right() - SPACE_3, row.bottom()),
        );
        parts::tipped_text(
            ui,
            Id::unique(("deleteentry", entry.id)),
            &entry.name,
            font.clone(),
            p.text.to_color32(),
            area,
            Align::Min,
        );
    }
    if let Some(more) = more {
        let top = inner.top() + entries.len() as f32 * row_height;
        let row = egui::Rect::from_min_size(
            pos2(name_left, top),
            vec2(inner.right() - name_left, row_height),
        );
        let galley = ui
            .painter()
            .layout_no_wrap(more.to_owned(), font, p.muted.to_color32());
        parts::paint_text(ui.painter(), galley, row, Align::Min);
    }
}

/// Delete of every download of one folder. The engine deletes what the folder
/// holds when the button is pressed, so the dialog shows what it holds now.
#[derive(Debug)]
pub struct DeleteAll {
    folder: String,
}

impl DeleteAll {
    pub fn open(folder: String) -> Self {
        Self { folder }
    }

    /// Draws a frame of the dialog. False when it was closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        let Some(entry) = env
            .snapshot
            .folders
            .iter()
            .find(|entry| entry.id == self.folder)
        else {
            return false;
        };
        let count = entry.rows.len();
        // The folder was emptied meanwhile.
        if count == 0 {
            return false;
        }
        let t = &*env.snapshot.translator;
        let title = t.t_args("gui-delete-all-title", &[("folder", &entry.name)]);
        let note = t.t_args("gui-delete-all-note", &[("count", &count)]);
        let (cancel, delete, close) = (
            t.t("dialog-choice-cancel"),
            t.t_args("gui-delete-all-button", &[("count", &count)]),
            t.t("gui-close"),
        );
        let buttons = [
            Button {
                label: &cancel,
                primary: false,
                enabled: true,
            },
            Button {
                label: &delete,
                primary: true,
                enabled: true,
            },
        ];
        let card = Card {
            id: Id::unique("dialogdeleteall"),
            title: &title,
            close: &close,
            wide: false,
        };
        let look = env.look;
        let action = dialog::show(
            env.ctx,
            look,
            env.composition,
            &card,
            &buttons,
            Some(1),
            |ui, width| paragraph(ui, width, &note, look),
        );
        match action {
            None => true,
            Some(Action::Cancel | Action::Button(0)) => false,
            Some(Action::Button(_)) => {
                env.out.push(Output::Intent(Intent::DeleteFolderTasks(
                    self.folder.clone(),
                )));
                false
            }
        }
    }
}
