//! The toolbar: icon buttons for the commands, the number box of the limit and
//! the button of the settings, placed as `.toolbar` of the mock places them.

use super::{Frame, Output};
use crate::gui::command::{self, UiCommand};
use crate::gui::icons::Icon;
use crate::gui::parts;
use crate::gui::selection::Selection;
use crate::gui::style::tokens::{HAIRLINE, ICON_SIZE, NUMBER_BOX_WIDTH, SPACE_2};
use crate::ui::intent::Intent;
use crate::ui::snapshot::Row;
use egui::text::{CCursor, CCursorRange};
use egui::{Align, Align2, Id, Key, Rect, TextEdit, Ui, pos2, vec2};

/// What the toolbar holds from the left; the settings button is at the right
/// end, and the limit follows these.
enum Item {
    Button(UiCommand),
    Separator,
}

const LEFT: [Item; 13] = [
    Item::Button(UiCommand::AddDialog),
    Item::Button(UiCommand::Paste),
    Item::Button(UiCommand::NewFolder),
    Item::Separator,
    Item::Button(UiCommand::ResumeAll),
    Item::Button(UiCommand::PauseAll),
    Item::Separator,
    Item::Button(UiCommand::Toggle),
    Item::Button(UiCommand::Delete),
    Item::Separator,
    Item::Button(UiCommand::MoveUp),
    Item::Button(UiCommand::MoveDown),
    Item::Separator,
];

/// The icon of a command.
fn icon(cmd: UiCommand, rows: &[Row], selection: &Selection) -> Icon {
    match cmd {
        UiCommand::AddDialog => Icon::Add,
        UiCommand::Paste => Icon::Paste,
        UiCommand::NewFolder => Icon::NewFolder,
        UiCommand::ResumeAll => Icon::ResumeAll,
        UiCommand::PauseAll => Icon::PauseAll,
        UiCommand::Toggle => toggle_icon(rows, selection),
        UiCommand::Delete => Icon::Delete,
        UiCommand::MoveUp => Icon::Up,
        UiCommand::MoveDown => Icon::Down,
        UiCommand::OpenSettings => Icon::Settings,
        other => unreachable!("{other:?} has no button in the toolbar"),
    }
}

/// Pause while the focused row is in flight, which includes a row that waits
/// for its next attempt and has the status Paused; start otherwise. It is the
/// rule by which `toggle_tasks` of the engine decides.
pub fn toggle_icon(rows: &[Row], selection: &Selection) -> Icon {
    let in_flight = selection
        .focus()
        .and_then(|id| rows.iter().find(|row| row.id == id))
        .is_some_and(|row| row.in_flight);
    if in_flight { Icon::Pause } else { Icon::Start }
}

pub fn show(ui: &mut Ui, rect: Rect, frame: &mut Frame<'_>) {
    let (snapshot, look) = (frame.snapshot, frame.look);
    let (p, sizes) = (look.palette, &look.sizes);
    let t = &*snapshot.translator;
    let shown = frame.state.shown_rows(snapshot);
    let side = sizes.icon_btn_size;
    let top = rect.center().y - side / 2.0;
    let mut x = rect.left() + sizes.bar_padding;

    let mut clicked = None;
    let mut button = |ui: &mut Ui, cmd: UiCommand, at: Rect, frame: &Frame<'_>| {
        let enabled = command::enabled_for(cmd, snapshot, &shown, &frame.state.selection);
        let icon = icon(cmd, &shown, &frame.state.selection);
        let name = t.t(cmd.label_id());
        let id = Id::unique(("toolbar", cmd));
        if parts::icon_button(ui, id, at, icon, &name, enabled, look).clicked() {
            clicked = Some(cmd);
        }
    };

    for item in &LEFT {
        match item {
            Item::Button(cmd) => {
                button(
                    ui,
                    *cmd,
                    Rect::from_min_size(pos2(x, top), vec2(side, side)),
                    frame,
                );
                x += side + sizes.bar_gap;
            }
            Item::Separator => {
                x += sizes.tool_sep_margin;
                let line = Rect::from_center_size(
                    pos2(x + HAIRLINE / 2.0, rect.center().y),
                    vec2(HAIRLINE, ICON_SIZE),
                );
                ui.painter().rect_filled(line, 0.0, p.border.to_color32());
                x += HAIRLINE + sizes.tool_sep_margin + sizes.bar_gap;
            }
        }
    }

    // The label, then the box.
    let font = parts::body_font(ui);
    let label = ui
        .painter()
        .layout_no_wrap(t.t("gui-limit"), font, p.muted.to_color32());
    x += SPACE_2;
    let label_area = Rect::from_min_size(pos2(x, rect.top()), vec2(label.size().x, rect.height()));
    parts::paint_text(ui.painter(), label, label_area, Align::Min);
    x += label_area.width() + sizes.tool_label_margin + sizes.bar_gap;
    let field = Rect::from_min_size(
        pos2(x, rect.center().y - sizes.control_height / 2.0),
        vec2(NUMBER_BOX_WIDTH, sizes.control_height),
    );
    limit_box(ui, field, frame);

    let settings = Rect::from_min_size(
        pos2(rect.right() - sizes.bar_padding - side, top),
        vec2(side, side),
    );
    button(ui, UiCommand::OpenSettings, settings, frame);

    if let Some(cmd) = clicked {
        frame.state.run(cmd, snapshot, ui.ctx(), frame.out);
    }
}

/// The number box of the simultaneous downloads. Typing is the user's: no
/// snapshot touches the text while the box has the focus. The value applies on
/// Enter and when the box loses the focus, if it changed; text that is no
/// number from 1 up goes back to the limit, and so does Escape.
fn limit_box(ui: &mut Ui, rect: Rect, frame: &mut Frame<'_>) {
    let (snapshot, state) = (frame.snapshot, &mut *frame.state);
    let tip = snapshot.translator.t("gui-limit-tip");
    let id = Id::unique("limitbox");
    let limit = snapshot.limit as u32;
    // What was sent is shown until the snapshot has it.
    let current = state.limit.sent.unwrap_or(limit);
    if !ui.memory(|memory| memory.has_focus(id)) {
        state.limit.text = current.to_string();
    }
    let response = ui.put(
        rect,
        TextEdit::singleline(&mut state.limit.text)
            .id(id)
            .font(parts::body_font(ui))
            .align(Align2::RIGHT_CENTER)
            .margin(parts::field_margin(0.0))
            .desired_width(rect.width()),
    );
    let response = response.accessible_name(&tip).on_hover_text(&tip);

    if response.gained_focus() {
        // A new number replaces the old one.
        let mut edit = egui::text_edit::TextEditState::load(ui.ctx(), id).unwrap_or_default();
        let end = CCursor::new(state.limit.text.chars().count());
        edit.cursor
            .set_char_range(Some(CCursorRange::two(CCursor::new(0), end)));
        edit.store(ui.ctx(), id);
    }
    if response.lost_focus() {
        let escaped = ui.input(|input| input.key_pressed(Key::Escape));
        let value = state
            .limit
            .text
            .trim()
            .parse::<u32>()
            .ok()
            .filter(|value| *value >= 1);
        match value {
            Some(value) if !escaped && value != current => {
                state.notice = None;
                state.limit.sent = Some(value);
                state.limit.sent_from = snapshot.limit;
                state.limit.text = value.to_string();
                frame
                    .out
                    .push(Output::Intent(Intent::SetMaxConcurrent(value)));
            }
            _ => state.limit.text = current.to_string(),
        }
    }
}
