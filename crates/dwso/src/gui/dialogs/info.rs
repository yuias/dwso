//! The two dialogs that only tell: the keyboard shortcuts and the version.

use super::{Env, fact};
use crate::gui::command::UiCommand;
use crate::gui::keys::shortcut_of;
use crate::gui::parts;
use crate::gui::style::tokens::{KEY_COLUMN_WIDTH, SPACE_1, SPACE_3, SPACE_6};
use crate::gui::view::dialog::{self, Button, Card};
use crate::util::i18n::Translator;
use egui::{Align, Id, Rect, Sense, TextStyle, Ui, pos2, vec2};

/// A line of the list of shortcuts, in the order of the dialog: the first
/// half is the left column. The commands show the key of `keys::SHORTCUTS`;
/// the rest are the movement keys, which are no commands.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Line {
    Command(UiCommand),
    /// Escape is Clear selection in the table, and closes a dialog first.
    Escape,
    Tab,
    Arrows,
    HomeEnd,
    Page,
}

pub const LINES: [Line; 18] = [
    Line::Command(UiCommand::AddDialog),
    Line::Command(UiCommand::Paste),
    Line::Command(UiCommand::Toggle),
    Line::Command(UiCommand::Delete),
    Line::Command(UiCommand::Undo),
    Line::Command(UiCommand::Edit),
    Line::Command(UiCommand::CopyUrl),
    Line::Command(UiCommand::MoveUp),
    Line::Command(UiCommand::MoveDown),
    Line::Command(UiCommand::SelectAll),
    Line::Escape,
    Line::Tab,
    Line::Command(UiCommand::OpenSettings),
    Line::Command(UiCommand::Shortcuts),
    Line::Command(UiCommand::Quit),
    Line::Arrows,
    Line::HomeEnd,
    Line::Page,
];

/// The key and what it does, for each line.
fn texts(t: &Translator) -> Vec<(String, String)> {
    let key_of = |command| shortcut_of(command).map_or_else(String::new, |key| key.label());
    LINES
        .iter()
        .map(|line| match line {
            Line::Command(command) => (key_of(*command), t.t(command.label_id())),
            Line::Escape => (key_of(UiCommand::ClearSelection), t.t("gui-key-escape")),
            Line::Tab => ("Tab".to_string(), t.t("gui-key-tab")),
            Line::Arrows => (t.t("gui-key-arrows-name"), t.t("gui-key-arrows")),
            Line::HomeEnd => ("Home, End".to_string(), t.t("gui-key-home-end")),
            Line::Page => ("Page Up, Down".to_string(), t.t("gui-key-page")),
        })
        .collect()
}

/// Shows a dialog with one button, Close, which is also what Enter and
/// Escape do.
fn show_info(
    env: &mut Env<'_>,
    id: &str,
    title: &str,
    wide: bool,
    body: impl FnOnce(&mut Ui, f32),
) -> bool {
    let t = &*env.snapshot.translator;
    let close = t.t("gui-close");
    let buttons = [Button {
        label: &close,
        primary: true,
        enabled: true,
    }];
    let card = Card {
        id: Id::unique(id),
        title,
        close: &close,
        wide,
    };
    dialog::show(
        env.ctx,
        env.look,
        env.composition,
        &card,
        &buttons,
        Some(0),
        body,
    )
    .is_none()
}

/// The list of shortcuts.
#[derive(Debug, Default)]
pub struct Shortcuts;

impl Shortcuts {
    /// Draws a frame of the dialog. False when it was closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        let t = &*env.snapshot.translator;
        let title = t.t(UiCommand::Shortcuts.label_id());
        let lines = texts(t);
        let look = env.look;
        show_info(env, "dialogshortcuts", &title, true, |ui, width| {
            let p = look.palette;
            let row_height = look.sizes.row_height;
            let rows = lines.len().div_ceil(2);
            let column = (width - SPACE_6) / 2.0;
            let height = rows as f32 * row_height + (rows - 1) as f32 * SPACE_1;
            let (rect, _) = ui.allocate_exact_size(vec2(width, height), Sense::hover());
            let small = TextStyle::Small.resolve(ui.style());
            let font = parts::body_font(ui);
            for (index, (key, text)) in lines.iter().enumerate() {
                let (left, top) = (
                    rect.left() + (index / rows) as f32 * (column + SPACE_6),
                    rect.top() + (index % rows) as f32 * (row_height + SPACE_1),
                );
                let row = Rect::from_min_size(pos2(left, top), vec2(column, row_height));
                let cap = Rect::from_min_size(row.min, vec2(KEY_COLUMN_WIDTH, row_height));
                parts::tipped_text(
                    ui,
                    Id::unique(("keycap", index)),
                    key,
                    small.clone(),
                    p.muted.to_color32(),
                    cap,
                    Align::Min,
                );
                let area = Rect::from_min_max(pos2(left + KEY_COLUMN_WIDTH, top), row.max);
                parts::tipped_text(
                    ui,
                    Id::unique(("keytext", index)),
                    text,
                    font.clone(),
                    p.text.to_color32(),
                    area,
                    Align::Min,
                );
            }
        })
    }
}

/// The version of dwso and the pipe that it serves.
#[derive(Debug)]
pub struct About {
    version: String,
    pipe: String,
}

impl About {
    pub fn open(version: String, pipe: String) -> Self {
        Self { version, pipe }
    }

    /// Draws a frame of the dialog. False when it was closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        let t = &*env.snapshot.translator;
        let title = t.t(UiCommand::About.label_id());
        let rows = [
            (t.t("gui-about-version"), &self.version),
            (t.t("gui-about-pipe"), &self.pipe),
        ];
        let look = env.look;
        show_info(env, "dialogabout", &title, false, |ui, width| {
            for (index, (name, value)) in rows.iter().enumerate() {
                if index > 0 {
                    ui.add_space(SPACE_3);
                }
                fact(ui, width, name, value, false, look);
            }
        })
    }
}
