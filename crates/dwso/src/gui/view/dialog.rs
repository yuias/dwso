//! The frame that every dialog has: a scrim over the window, a card with a
//! title and a close button, a body that the dialog draws, and a footer of
//! buttons with the default one. It also decides which key does what while a
//! dialog is open: Enter runs the default button unless a widget other than a
//! text field has the focus, Escape and the close button
//! cancel, Tab stays among the controls of the dialog, and a click on the
//! scrim does nothing.

use super::layout::below_title_bar;
use crate::gui::fonts::STRONG;
use crate::gui::icons::Icon;
use crate::gui::parts;
use crate::gui::style::Look;
use crate::gui::style::tokens::{
    DIALOG_WIDE_WIDTH, DIALOG_WIDTH, HAIRLINE, RADIUS_LG, SPACE_2, SPACE_4, SPACE_5, SPACE_6,
    TEXT_LG, TEXT_MD,
};
use egui::{
    Align, Context, CornerRadius, Event, FontFamily, FontId, Frame, Id, ImeEvent, Key, Margin,
    Modal, Modifiers, Rect, Stroke, Ui, Vec2, pos2, vec2,
};

/// What an input method is doing, from the events of the frames. A key that
/// ends or cancels a composition belongs to the input method; the dialog
/// must not take it for its own Enter or Escape.
#[derive(Debug)]
pub struct Composition {
    /// Text is being composed: a preedit was seen and no commit has ended it.
    composing: bool,
    /// Frames since the last event of the input method, counted up to two.
    quiet: u8,
}

impl Default for Composition {
    /// Nothing is composed, and no event of the input method is recent.
    fn default() -> Self {
        Self {
            composing: false,
            quiet: 2,
        }
    }
}

impl Composition {
    /// Reads the events of one frame.
    pub fn feed(&mut self, events: &[Event]) {
        self.quiet = self.quiet.saturating_add(1).min(2);
        for event in events {
            if let Event::Ime(ime) = event {
                self.quiet = 0;
                match ime {
                    ImeEvent::Preedit { text, .. } => self.composing = !text.is_empty(),
                    ImeEvent::Commit(_) => self.composing = false,
                    _ => {}
                }
            }
        }
    }

    /// Whether Enter or Escape of this frame is the input method's. The frame
    /// of a commit and the next one count: the key that confirmed the text
    /// can reach the window in either.
    pub fn owns_keys(&self) -> bool {
        self.composing || self.quiet < 2
    }
}

/// One button of the footer, from the left.
pub struct Button<'a> {
    pub label: &'a str,
    /// Drawn with the accent fill. The default button is the primary one.
    pub primary: bool,
    pub enabled: bool,
}

/// What the user asked of a dialog in a frame.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Action {
    /// The button at this index of the footer, by click or by Enter.
    Button(usize),
    /// Escape or the close button.
    Cancel,
}

pub struct Card<'a> {
    pub id: Id,
    pub title: &'a str,
    /// The name of the close button, which is also its tooltip.
    pub close: &'a str,
    pub wide: bool,
}

pub fn button_id(card: Id, index: usize) -> Id {
    Id::unique(("dialogbutton", card, index))
}

/// What Enter and Escape did in this frame. Enter is the default button's only
/// when no widget has the keyboard focus, or the one that has it is a text
/// field. Any other focused widget (a button, a tab, a check box, a select)
/// does something with Enter itself, and must still see the key. Escape and
/// the Enter that the default takes are consumed, so no other part of the
/// window sees them.
fn read_keys(ctx: &Context, composition: &Composition, default: Option<usize>) -> Option<Action> {
    let widget_focused =
        ctx.memory(|memory| memory.focused().is_some()) && !ctx.text_edit_focused();
    let (enter, escape) = ctx.input_mut(|input| {
        (
            !widget_focused && input.consume_key(Modifiers::NONE, Key::Enter),
            input.consume_key(Modifiers::NONE, Key::Escape),
        )
    });
    if composition.owns_keys() {
        None
    } else if escape {
        Some(Action::Cancel)
    } else if enter {
        default.map(Action::Button)
    } else {
        None
    }
}

/// The card over the scrim, with its title and close button. `body` draws
/// what follows the header and gives what the user did in it, which takes
/// the place of a click on the close button. `min_height` is the least height
/// of the inside of the card.
fn modal(
    ctx: &Context,
    look: &Look,
    card: &Card<'_>,
    inside: f32,
    min_height: Option<f32>,
    body: impl FnOnce(&mut Ui) -> Option<Action>,
) -> Option<Action> {
    let (p, sizes) = (look.palette, &look.sizes);
    // The header reaches over the top and right padding by the width of the
    // close button's margin, as in the mock.
    let frame = Frame::NONE
        .fill(p.popup.to_color32())
        .stroke(Stroke::new(HAIRLINE, p.border.to_color32()))
        .corner_radius(CornerRadius::same(RADIUS_LG as u8))
        .shadow(crate::gui::style::shadow(p.shadow_dialog))
        .inner_margin(Margin {
            left: sizes.dialog_padding as i8,
            right: sizes.dialog_padding as i8,
            top: (sizes.dialog_padding - SPACE_2) as i8,
            bottom: sizes.dialog_padding as i8,
        });
    // The backdrop's response is ignored: a click beside the card does nothing.
    // The title bar stays free, so that the window can be moved and closed.
    let room = below_title_bar(ctx.content_rect(), sizes);
    let shown = Modal::new(card.id)
        .area(Modal::default_area(card.id).constrain_to(room))
        .backdrop_color(p.scrim.to_color32())
        .frame(frame)
        .show(ctx, |ui| {
            ui.set_width(inside);
            if let Some(height) = min_height {
                ui.set_min_height(height);
            }
            ui.spacing_mut().item_spacing = vec2(0.0, 0.0);
            let mut result = None;

            // Title and close button on one line.
            let (row, _) =
                ui.allocate_exact_size(vec2(inside, sizes.icon_btn_size), egui::Sense::hover());
            let grown = parts::body_font(ui).size - TEXT_MD;
            let font = FontId::new(TEXT_LG + grown, FontFamily::Name(STRONG.into()));
            let galley =
                ui.painter()
                    .layout_no_wrap(card.title.to_owned(), font, p.text.to_color32());
            parts::paint_text(ui.painter(), galley, row, Align::Min);
            let close = Rect::from_min_size(
                pos2(row.right() + SPACE_2 - sizes.icon_btn_size, row.top()),
                vec2(sizes.icon_btn_size, sizes.icon_btn_size),
            );
            let id = Id::unique(("dialogclose", card.id));
            if parts::icon_button(ui, id, close, Icon::Close, card.close, true, look).clicked() {
                result = Some(Action::Cancel);
            }
            body(ui).or(result)
        });
    // The card is centred by the size it had in the last frame, so a card
    // that changed its size is in the wrong place until another frame is
    // drawn, and egui draws none by itself.
    let size = shown.response.rect.size();
    let key = card.id.with("size");
    let last: Option<egui::Vec2> = ctx.data_mut(|data| data.get_temp(key));
    ctx.data_mut(|data| data.insert_temp(key, size));
    if last != Some(size) {
        ctx.request_repaint();
    }
    shown.inner
}

/// Draws the dialog over the window and gives what the user did. `default`
/// is the button that Enter runs. `body` draws between the title and the
/// footer into a ui that is as wide as the card's inside.
pub fn show(
    ctx: &Context,
    look: &Look,
    composition: &Composition,
    card: &Card<'_>,
    buttons: &[Button<'_>],
    default: Option<usize>,
    body: impl FnOnce(&mut Ui, f32),
) -> Option<Action> {
    let sizes = &look.sizes;
    // The width of the card is its outside; the border and the padding are in it.
    let outer = if card.wide {
        DIALOG_WIDE_WIDTH
    } else {
        DIALOG_WIDTH
    };
    let inside = outer - 2.0 * (sizes.dialog_padding + HAIRLINE);
    let default = default.filter(|index| buttons.get(*index).is_some_and(|button| button.enabled));
    let key = read_keys(ctx, composition, default);
    let clicked = modal(ctx, look, card, inside, None, |ui| {
        // The gap under a header is 16, of which the header takes back 8.
        ui.add_space(SPACE_6 - SPACE_4);
        body(ui, inside);
        ui.add_space(SPACE_6);

        // The footer: right-aligned, in the order given.
        let mut result = None;
        ui.allocate_ui_with_layout(
            vec2(inside, sizes.dialog_button_height),
            egui::Layout::right_to_left(Align::Center),
            |ui| {
                ui.spacing_mut().item_spacing.x = SPACE_4;
                for (index, button) in buttons.iter().enumerate().rev() {
                    let id = button_id(card.id, index);
                    let response =
                        parts::button(ui, id, button.label, button.primary, button.enabled, look);
                    if response.clicked() {
                        result = Some(Action::Button(index));
                    }
                }
            },
        );
        result
    });
    clicked.or(key)
}

/// A dialog of a set size, such as the settings: the card is `size` outside,
/// and `body` gets all the room under the header, for its own sections and
/// footer.
pub struct Fixed {
    pub size: Vec2,
    /// The button that Enter runs, if it can run.
    pub default: Option<usize>,
    /// Whether Enter and Escape are this dialog's. They are not while another
    /// dialog or a popup is on top of it, which reads them itself.
    pub keys: bool,
}

/// The room that [`show_fixed`] gives its body.
#[derive(Debug, Clone, Copy)]
pub struct Room {
    pub width: f32,
    pub height: f32,
}

/// The gap between the sections of a dialog of a set size.
pub const FIXED_GAP: f32 = SPACE_5;

pub fn show_fixed(
    ctx: &Context,
    look: &Look,
    composition: &Composition,
    card: &Card<'_>,
    fixed: &Fixed,
    body: impl FnOnce(&mut Ui, Room) -> Option<Action>,
) -> Option<Action> {
    let sizes = &look.sizes;
    let inside = fixed.size.x - 2.0 * (sizes.dialog_padding + HAIRLINE);
    let height =
        fixed.size.y - 2.0 * HAIRLINE - (sizes.dialog_padding - SPACE_2) - sizes.dialog_padding;
    let key = fixed
        .keys
        .then(|| read_keys(ctx, composition, fixed.default))
        .flatten();
    let clicked = modal(ctx, look, card, inside, Some(height), |ui| {
        // The header takes back 8 of the gap under it.
        let gap = FIXED_GAP - SPACE_4;
        ui.add_space(gap);
        let room = Room {
            width: inside,
            height: height - sizes.icon_btn_size - gap,
        };
        body(ui, room)
    });
    clicked.or(key)
}
