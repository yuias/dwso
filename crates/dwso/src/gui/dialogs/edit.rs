//! The edit dialog: the file name of one download that has not started, and the
//! save path and the referrer of one or several. It works on the state of
//! `ui::item_edit`, which the terminal front end uses too, so both check and
//! read the fields the same way. What the engine refuses while a download
//! runs is reported by the notice after Save, not decided here.

use super::{Env, FOCUS_FRAMES, fact, label, present, request_focus, small_line};
use crate::gui::parts::{self, Field};
use crate::gui::style::tokens::{SPACE_1, SPACE_2, SPACE_3, SPACE_5};
use crate::gui::view::Output;
use crate::gui::view::dialog::{self, Action, Button, Card};
use crate::ui::intent::Intent;
use crate::ui::item_edit::{ItemEditorField, ItemEditorState};
use egui::{Id, Ui};

/// The field that `ItemEditorState::validate` found wrong.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Problem {
    FileName,
    Referrer,
}

#[derive(Debug)]
pub struct Edit {
    /// The targets are the ids of the selection when the dialog opened. The
    /// fields hold what was typed, which no snapshot changes.
    state: ItemEditorState,
    problem: Option<Problem>,
    /// The field to give the keyboard focus to, and how many frames it is
    /// asked for.
    focus: Option<(Id, u8)>,
}

fn name_id() -> Id {
    Id::unique("editname")
}

fn path_id() -> Id {
    Id::unique("editpath")
}

fn referrer_id() -> Id {
    Id::unique("editreferrer")
}

impl Edit {
    /// Opens with the field that the state names focused, as the terminal does.
    pub fn open(state: ItemEditorState) -> Self {
        let id = match state.focus {
            ItemEditorField::SavePath => path_id(),
            ItemEditorField::Referrer => referrer_id(),
        };
        Self {
            focus: Some((id, FOCUS_FRAMES)),
            ..Self::unfocused(state)
        }
    }

    /// A dialog that opens with no field focused.
    pub fn unfocused(state: ItemEditorState) -> Self {
        Self {
            state,
            problem: None,
            focus: None,
        }
    }

    /// Checks the fields and sends them for the targets that are still
    /// downloads. Returns whether the dialog is done.
    fn save(&mut self, env: &mut Env<'_>) -> bool {
        if let Err(message) = self.state.validate() {
            let (problem, id) = if message == "dialog-item-edit-invalid-filename" {
                (Problem::FileName, name_id())
            } else {
                (Problem::Referrer, referrer_id())
            };
            self.problem = Some(problem);
            self.focus = Some((id, FOCUS_FRAMES));
            return false;
        }
        let alive = present(env.snapshot, &self.state.targets);
        let mut state = self.state.clone();
        state.targets.retain(|id| alive.contains(id));
        if !state.targets.is_empty() {
            env.out
                .push(Output::Intent(Intent::EditItems(Box::new(state))));
        }
        true
    }

    /// Draws a frame of the dialog. False when it was closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        // Every target is gone: there is nothing left to edit.
        if present(env.snapshot, &self.state.targets).is_empty() {
            return false;
        }
        request_focus(env.ctx, &mut self.focus);
        let t = &*env.snapshot.translator;
        let title = if self.state.targets.len() == 1 {
            t.t("dialog-item-edit")
        } else {
            t.t_args(
                "dialog-item-edit-multi",
                &[("count", &self.state.targets.len())],
            )
        };
        let (cancel, save, close) = (
            t.t("dialog-choice-cancel"),
            t.t("gui-save"),
            t.t("gui-close"),
        );
        let buttons = [
            Button {
                label: &cancel,
                primary: false,
                enabled: true,
            },
            Button {
                label: &save,
                primary: true,
                enabled: true,
            },
        ];
        let card = Card {
            id: Id::unique("dialogedit"),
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
            |ui, width| self.body(ui, width, env),
        );
        match action {
            None => true,
            Some(Action::Cancel | Action::Button(0)) => false,
            Some(Action::Button(_)) => !self.save(env),
        }
    }

    fn body(&mut self, ui: &mut Ui, width: f32, env: &Env<'_>) {
        let (look, t) = (env.look, &*env.snapshot.translator);
        let single = self.state.targets.len() == 1;
        let mut edited = false;
        // A field, with the name above it. The hint or the message that
        // belongs to it is drawn by the caller.
        let mut field = |ui: &mut Ui, id: Id, name: &str, text: &mut String, disabled, invalid| {
            label(ui, width, name, look);
            ui.add_space(SPACE_2);
            let field = Field {
                id,
                width,
                placeholder: "",
                name,
                invalid,
                disabled,
            };
            edited |= parts::text_field(ui, text, &field, look).changed();
        };
        // The gap under a field to the sentence that belongs to it.
        let under = |ui: &mut Ui, text: &str, error: bool| {
            ui.add_space(SPACE_2 + SPACE_1);
            small_line(ui, width, text, error, look);
        };

        if single {
            let name = t.t("gui-edit-file-name");
            let locked = !self.state.filename_editable;
            let invalid = self.problem == Some(Problem::FileName);
            field(
                ui,
                name_id(),
                &name,
                &mut self.state.filename.value,
                locked,
                invalid,
            );
            if locked {
                under(ui, &t.t("gui-edit-name-locked"), false);
            } else if invalid {
                under(ui, &t.t("dialog-item-edit-invalid-filename"), true);
            }
            ui.add_space(SPACE_5);
        }

        let name = t.t("dialog-item-edit-save-path");
        field(
            ui,
            path_id(),
            &name,
            &mut self.state.save_path.value,
            false,
            false,
        );
        ui.add_space(SPACE_5);

        let name = t.t("dialog-item-edit-referrer");
        let invalid = self.problem == Some(Problem::Referrer);
        field(
            ui,
            referrer_id(),
            &name,
            &mut self.state.referrer.value,
            false,
            invalid,
        );
        if invalid {
            under(ui, &t.t("dialog-item-edit-invalid-referrer"), true);
        } else {
            under(ui, &t.t("dialog-item-edit-referrer-hint"), false);
        }

        if single && !self.state.other_headers.is_empty() {
            ui.add_space(SPACE_5);
            label(ui, width, &t.t("gui-edit-headers"), look);
            ui.add_space(SPACE_2);
            for (index, (name, value)) in self.state.other_headers.iter().enumerate() {
                if index > 0 {
                    ui.add_space(SPACE_3);
                }
                fact(ui, width, name, value, true, look);
            }
        }
        // A message goes with the next edit of its field.
        if edited {
            self.problem = None;
        }
    }
}
