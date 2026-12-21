//! The frame that every dialog has: a scrim over the window, a card with a
//! title and a close button, a body that the dialog draws, and a footer of
//! buttons with the default one. It also decides which key does what while a
//! dialog is open: Enter runs the default button, Escape and the close button
//! cancel, Tab stays among the controls of the dialog, and a click on the
//! scrim does nothing.

use crate::gui::fonts::STRONG;
use crate::gui::icons::Icon;
use crate::gui::parts;
use crate::gui::style::Look;
use crate::gui::style::tokens::{
    DIALOG_PADDING, DIALOG_WIDE_WIDTH, DIALOG_WIDTH, HAIRLINE, RADIUS_LG, SPACE_2, SPACE_4,
    SPACE_6, TEXT_LG, TEXT_MD,
};
use egui::{
    Align, Context, CornerRadius, Event, FontFamily, FontId, Frame, Id, ImeEvent, Key, Margin,
    Modal, Modifiers, Rect, Stroke, Ui, pos2, vec2,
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

fn button_id(card: Id, index: usize) -> Id {
    Id::unique(("dialogbutton", card, index))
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
    let (p, sizes) = (look.palette, &look.sizes);
    // The width of the card is its outside; the border and the padding are in it.
    let outer = if card.wide {
        DIALOG_WIDE_WIDTH
    } else {
        DIALOG_WIDTH
    };
    let inside = outer - 2.0 * (DIALOG_PADDING + HAIRLINE);

    // A button of the footer that has the keyboard focus takes Enter itself.
    let button_focused = ctx.memory(|memory| {
        (0..buttons.len()).any(|index| memory.has_focus(button_id(card.id, index)))
    });
    let own_keys = composition.owns_keys();
    let (enter, escape) = ctx.input_mut(|input| {
        (
            input.consume_key(Modifiers::NONE, Key::Enter),
            input.consume_key(Modifiers::NONE, Key::Escape),
        )
    });
    let mut action = None;
    if !own_keys {
        if escape {
            action = Some(Action::Cancel);
        } else if enter && !button_focused {
            action = default
                .filter(|index| buttons.get(*index).is_some_and(|button| button.enabled))
                .map(Action::Button);
        }
    }

    // The header reaches over the top and right padding by the width of the
    // close button's margin, as in the mock.
    let frame = Frame::NONE
        .fill(p.popup.to_color32())
        .stroke(Stroke::new(HAIRLINE, p.border.to_color32()))
        .corner_radius(CornerRadius::same(RADIUS_LG as u8))
        .shadow(crate::gui::style::shadow(p.shadow_dialog))
        .inner_margin(Margin {
            left: DIALOG_PADDING as i8,
            right: DIALOG_PADDING as i8,
            top: (DIALOG_PADDING - SPACE_2) as i8,
            bottom: DIALOG_PADDING as i8,
        });
    // The backdrop's response is ignored: a click beside the card does nothing.
    let shown = Modal::new(card.id)
        .backdrop_color(p.scrim.to_color32())
        .frame(frame)
        .show(ctx, |ui| {
            ui.set_width(inside);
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

            // The gap under a header is 16, of which the header takes back 8.
            ui.add_space(SPACE_6 - SPACE_4);
            body(ui, inside);
            ui.add_space(SPACE_6);

            // The footer: right-aligned, in the order given.
            ui.allocate_ui_with_layout(
                vec2(inside, sizes.dialog_button_height),
                egui::Layout::right_to_left(Align::Center),
                |ui| {
                    ui.spacing_mut().item_spacing.x = SPACE_4;
                    for (index, button) in buttons.iter().enumerate().rev() {
                        let id = button_id(card.id, index);
                        let response = parts::button(
                            ui,
                            id,
                            button.label,
                            button.primary,
                            button.enabled,
                            look,
                        );
                        if response.clicked() {
                            result = Some(Action::Button(index));
                        }
                    }
                },
            );
            result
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
    shown.inner.or(action)
}
