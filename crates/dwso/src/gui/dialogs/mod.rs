//! The dialogs of the window. One is open at a time; the state of the open one
//! is `ViewState::dialog`, so what was typed in it stays while snapshots come
//! in. Each dialog draws itself in the frame of `view::dialog`, which owns the
//! keys that every dialog shares.

pub mod add;
pub mod close;
pub mod delete;
pub mod edit;
pub mod info;

use crate::gui::parts;
use crate::gui::settings::Settings;
use crate::gui::style::Look;
use crate::gui::style::tokens::{FACT_LABEL_WIDTH, LEADING_MD, SPACE_5};
use crate::gui::view::Output;
use crate::gui::view::dialog::Composition;
use crate::ui::snapshot::Snapshot;
use egui::{Align, Context, Id, Rect, Sense, TextStyle, Ui, pos2, vec2};
use std::collections::HashSet;
use uuid::Uuid;

pub use add::Add;
pub use close::Close;
pub use delete::{Delete, DeleteAll};
pub use edit::Edit;
pub use info::{About, Shortcuts};

/// What a dialog needs from the window to draw a frame.
pub struct Env<'a> {
    pub ctx: &'a Context,
    pub look: &'a Look,
    pub snapshot: &'a Snapshot,
    pub composition: &'a Composition,
    /// The number of the last request that gets an answer with its number: a
    /// preview, or OK of the settings. The next request counts up from it.
    pub requests: &'a mut u64,
    pub out: &'a mut Vec<Output>,
}

#[derive(Debug)]
pub enum Dialog {
    Add(Add),
    Edit(Edit),
    Delete(Delete),
    DeleteAll(DeleteAll),
    Shortcuts(Shortcuts),
    About(About),
    Settings(Box<Settings>),
}

impl Dialog {
    /// Draws the dialog and carries out what the user did. False when it was
    /// closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        match self {
            Dialog::Add(add) => add.show(env),
            Dialog::Edit(edit) => edit.show(env),
            Dialog::Delete(delete) => delete.show(env),
            Dialog::DeleteAll(delete) => delete.show(env),
            Dialog::Shortcuts(shortcuts) => shortcuts.show(env),
            Dialog::About(about) => about.show(env),
            Dialog::Settings(settings) => settings.show(env),
        }
    }
}

/// How many frames a field is asked to take the focus.
pub(crate) const FOCUS_FRAMES: u8 = 3;

/// A dialog is first drawn in a pass that is only measured, which does not
/// keep the focus, so a field is asked for it for a few frames. `focus` is
/// the field and the frames that are left.
pub(crate) fn request_focus(ctx: &Context, focus: &mut Option<(Id, u8)>) {
    if let Some((id, frames)) = *focus {
        ctx.memory_mut(|memory| memory.request_focus(id));
        *focus = frames
            .checked_sub(1)
            .filter(|left| *left > 0)
            .map(|left| (id, left));
    }
}

/// Which of `ids` are downloads of some folder of the snapshot now. A dialog
/// fixes its targets when it opens; the snapshots that come in while it is
/// open can take some of them away.
fn present(snapshot: &Snapshot, ids: &[Uuid]) -> HashSet<Uuid> {
    let wanted: HashSet<Uuid> = ids.iter().copied().collect();
    snapshot
        .folders
        .iter()
        .flat_map(|folder| &folder.rows)
        .map(|row| row.id)
        .filter(|id| wanted.contains(id))
        .collect()
}

/// The name of a field, above it.
fn label(ui: &mut Ui, width: f32, text: &str, look: &Look) {
    let (rect, _) = ui.allocate_exact_size(vec2(width, LEADING_MD), Sense::hover());
    let galley = ui.painter().layout_no_wrap(
        text.to_owned(),
        parts::body_font(ui),
        look.palette.muted.to_color32(),
    );
    parts::paint_text(ui.painter(), galley, rect, Align::Min);
}

/// A line of the small size under a field: a hint, or in the error colour what
/// is wrong. A long text goes on the next line.
fn small_line(ui: &mut Ui, width: f32, text: &str, error: bool, look: &Look) {
    let colour = if error {
        look.palette.error
    } else {
        look.palette.muted
    };
    let font = TextStyle::Small.resolve(ui.style());
    let galley = ui
        .painter()
        .layout(text.to_owned(), font, colour.to_color32(), width);
    let (rect, _) =
        ui.allocate_exact_size(vec2(width, galley.size().y.max(LEADING_MD)), Sense::hover());
    parts::paint_text(ui.painter(), galley, rect, Align::Min);
}

/// A sentence of the body of a dialog, in as many lines as `width` needs.
pub(crate) fn paragraph(ui: &mut Ui, width: f32, text: &str, look: &Look) {
    let galley = ui.painter().layout(
        text.to_owned(),
        parts::body_font(ui),
        look.palette.text.to_color32(),
        width,
    );
    let (rect, _) = ui.allocate_exact_size(vec2(width, galley.size().y), Sense::hover());
    ui.painter()
        .galley(rect.min, galley, egui::Color32::PLACEHOLDER);
}

/// One fact of a download: the name in a column of its own, and the value,
/// cut with an ellipsis where it is too long. The whole value is the tooltip.
/// A value that is only shown, not meant to be read first, is `muted`.
fn fact(ui: &mut Ui, width: f32, name: &str, value: &str, muted: bool, look: &Look) {
    let (rect, _) = ui.allocate_exact_size(vec2(width, LEADING_MD), Sense::hover());
    let p = look.palette;
    let font = parts::body_font(ui);
    let galley = ui
        .painter()
        .layout_no_wrap(name.to_owned(), font.clone(), p.muted.to_color32());
    parts::paint_text(ui.painter(), galley, rect, Align::Min);
    let start = rect.left() + FACT_LABEL_WIDTH + SPACE_5;
    let area = Rect::from_min_max(pos2(start, rect.top()), rect.max);
    let colour = if muted { p.muted } else { p.text };
    parts::tipped_text(
        ui,
        Id::unique(("fact", name)),
        value,
        font,
        colour.to_color32(),
        area,
        Align::Min,
    );
}
