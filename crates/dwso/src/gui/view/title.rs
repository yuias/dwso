//! The two ends of the title bar: the icon of dwso and the buttons of the
//! window. The menu bar is between them. The pointer never reaches the view on
//! these parts: Windows asks `title_bar` what they are, and tells it what the
//! pointer does there.

use super::Frame;
use crate::gui::icons::{self, Icon};
use crate::gui::parts;
use crate::gui::style::tokens::{CAPTION_BUTTON_WIDTH, HAIRLINE, Sizes};
use crate::gui::title_bar::{CaptionButton, Zones};
use egui::{Rect, Ui, pos2, vec2};

/// The room of the icon. Its picture is above that of the first button of the
/// toolbar.
pub fn icon_rect(bar: Rect, sizes: &Sizes) -> Rect {
    Rect::from_min_size(
        pos2(bar.left() + sizes.bar_padding, bar.top()),
        vec2(sizes.icon_btn_size, bar.height()),
    )
}

/// Whether the menus are drawn as text that does nothing: the window is not in
/// use, or a dialog is over it.
pub fn is_muted(ui: &Ui, frame: &Frame<'_>) -> bool {
    !ui.input(|input| input.focused)
        || frame.state.dialog.is_some()
        || frame.state.closing.is_some()
}

fn button_rects(bar: Rect) -> [Rect; 3] {
    [3.0, 2.0, 1.0].map(|from_right| {
        Rect::from_min_size(
            pos2(bar.right() - from_right * CAPTION_BUTTON_WIDTH, bar.top()),
            vec2(CAPTION_BUTTON_WIDTH, bar.height()),
        )
    })
}

pub fn show(ui: &Ui, bar: Rect, frame: &Frame<'_>) {
    let (p, shown) = (frame.look.palette, frame.state.title);
    let painter = ui.painter();
    let focused = ui.input(|input| input.focused);
    icons::paint(
        painter,
        Icon::Downloading,
        parts::icon_rect(icon_rect(bar, &frame.look.sizes).center()),
        if focused { p.accent } else { p.faint }.to_color32(),
    );
    for (button, rect) in CaptionButton::ALL.into_iter().zip(button_rects(bar)) {
        let hovered = shown.hovered == Some(button);
        let pressed = shown.pressed == Some(button);
        let mut tint = if focused || hovered { p.text } else { p.faint };
        if hovered && button == CaptionButton::Close {
            painter.rect_filled(rect, 0.0, p.caption_close.to_color32());
            tint = p.on_caption_close;
        }
        if pressed {
            painter.rect_filled(rect, 0.0, p.press.to_color32());
        } else if hovered && button != CaptionButton::Close {
            painter.rect_filled(rect, 0.0, p.hover.to_color32());
        }
        let icon = match button {
            CaptionButton::Minimise => Icon::Minimise,
            CaptionButton::Maximise if shown.maximised => Icon::Restore,
            CaptionButton::Maximise => Icon::Maximise,
            CaptionButton::Close => Icon::CloseWindow,
        };
        icons::paint(
            painter,
            icon,
            parts::icon_rect(rect.center()),
            tint.to_color32(),
        );
    }
    if shown.top_line {
        let line = Rect::from_min_size(bar.min, vec2(bar.width(), HAIRLINE));
        painter.rect_filled(line, 0.0, p.border.to_color32());
    }
}

/// Where the parts of the row are after this frame.
pub fn zones(bar: Rect, frame: &Frame<'_>) -> Zones {
    let state = &*frame.state;
    Zones {
        bar,
        icon: icon_rect(bar, &frame.look.sizes),
        buttons: button_rects(bar),
        items: state.bar_rects,
        menu_open: state.menu.is_some(),
        dialog_open: state.dialog.is_some() || state.closing.is_some(),
    }
}
