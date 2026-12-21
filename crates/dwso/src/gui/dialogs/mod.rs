//! The dialogs of the window. One is open at a time; the state of the open one
//! is `ViewState::dialog`, so what was typed in it stays while snapshots come
//! in. Each dialog draws itself in the frame of `view::dialog`, which owns the
//! keys that every dialog shares.

pub mod add;

use crate::gui::style::Look;
use crate::gui::view::Output;
use crate::gui::view::dialog::Composition;
use crate::ui::snapshot::Snapshot;
use egui::Context;

pub use add::Add;

/// What a dialog needs from the window to draw a frame.
pub struct Env<'a> {
    pub ctx: &'a Context,
    pub look: &'a Look,
    pub snapshot: &'a Snapshot,
    pub composition: &'a Composition,
    /// The number that the next request for a preview gets.
    pub requests: &'a mut u64,
    pub out: &'a mut Vec<Output>,
}

#[derive(Debug)]
pub enum Dialog {
    Add(Add),
}

impl Dialog {
    /// Draws the dialog and carries out what the user did. False when it was
    /// closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        match self {
            Dialog::Add(add) => add.show(env),
        }
    }
}
