//! The question before dwso ends while downloads are in flight. Cancel is the
//! default, so a stray Enter keeps the downloads running.

use super::{Env, paragraph};
use crate::gui::close::in_flight;
use crate::gui::view::Output;
use crate::gui::view::dialog::{self, Action, Button, Card};
use crate::ui::intent::Intent;
use egui::Id;

/// The dialog has no state: its count is read from the snapshot in every frame.
#[derive(Debug, Default)]
pub struct Close;

impl Close {
    /// Draws a frame of the dialog. False when it was closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        let t = &*env.snapshot.translator;
        let title = t.t("gui-quit-title");
        let running = in_flight(env.snapshot);
        let note = if running == 1 {
            t.t("gui-quit-note-single")
        } else {
            t.t_args("gui-quit-note-multiple", &[("count", &running)])
        };
        let (cancel, quit, close) = (
            t.t("dialog-choice-cancel"),
            t.t("gui-cmd-quit"),
            t.t("gui-close"),
        );
        let buttons = [
            Button {
                label: &cancel,
                primary: true,
                enabled: true,
            },
            Button {
                label: &quit,
                primary: false,
                enabled: true,
            },
        ];
        let card = Card {
            id: Id::unique("dialogquit"),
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
            Some(0),
            |ui, width| paragraph(ui, width, &note, look),
        );
        match action {
            None => true,
            Some(Action::Cancel | Action::Button(0)) => false,
            // The window ends when the controller has run what was asked
            // before, which is the same way that a quit from the pipe ends it.
            Some(Action::Button(_)) => {
                env.out.push(Output::Intent(Intent::Quit));
                false
            }
        }
    }
}
