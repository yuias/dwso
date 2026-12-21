//! What several regions of the window share: the background of a row in its
//! states, a pane title, a splitter, a button that holds an icon, and text that
//! is cut at a width. Each paints from the tokens of the look it is given.

use crate::download::task::DownloadStatus;
use crate::gui::fonts::STRONG;
use crate::gui::icons::{self, Icon};
use crate::gui::style::Look;
use crate::gui::style::colour::Oklch;
use crate::gui::style::tokens::{
    CHECK_SIZE, FOCUS_RING, HAIRLINE, ICON_SIZE, RADIUS_MD, RADIUS_SM, SELECTION_BAR, SPACE_3,
    SPACE_5, SPLITTER_SIZE,
};
use egui::emath::GuiRounding;
use egui::text::{LayoutJob, TextWrapping};
use egui::{
    Align, Align2, Color32, CornerRadius, CursorIcon, FontFamily, FontId, Galley, Id, Painter,
    Pos2, Rect, Response, Role, Sense, Shape, Stroke, StrokeKind, TextEdit, TextStyle, Ui,
    WidgetInfo, pos2, vec2,
};
use std::sync::Arc;

/// The font of normal text, at the size of the settings.
pub fn body_font(ui: &Ui) -> FontId {
    TextStyle::Body.resolve(ui.style())
}

/// The bold face of the same family and size, for titles.
pub fn strong_font(ui: &Ui) -> FontId {
    FontId::new(body_font(ui).size, FontFamily::Name(STRONG.into()))
}

/// One line of text; what does not fit in `max_width` is replaced by an
/// ellipsis, which `Galley::elided` reports.
pub fn elided(
    painter: &Painter,
    text: &str,
    font: FontId,
    colour: Color32,
    max_width: f32,
) -> Arc<Galley> {
    let mut job = LayoutJob::simple(text.to_owned(), font, colour, f32::INFINITY);
    job.wrap = TextWrapping::truncate_at_width(max_width.max(0.0));
    painter.layout_job(job)
}

/// Paints `galley` in `area`, at its start or end edge and in the middle of
/// its height, and gives the rectangle that the text takes.
pub fn paint_text(painter: &Painter, galley: Arc<Galley>, area: Rect, align: Align) -> Rect {
    let ppp = painter.pixels_per_point();
    let x = if align == Align::Max {
        area.right() - galley.size().x
    } else {
        area.left()
    };
    let y = area.center().y - galley.size().y / 2.0;
    let pos = pos2(x, y).round_to_pixels(ppp);
    let rect = Rect::from_min_size(pos, galley.size());
    painter.galley(pos, galley, Color32::PLACEHOLDER);
    rect
}

/// A square of the icon grid, centred on `centre`.
pub fn icon_rect(centre: Pos2) -> Rect {
    Rect::from_center_size(centre, vec2(ICON_SIZE, ICON_SIZE))
}

/// The fill of a row of the tree or the list: the selected tint with the
/// edge bar, or the hover or press layer. A selected row draws no layer, so
/// its text keeps its contrast.
pub fn row_background(painter: &Painter, rect: Rect, look: &Look, selected: bool, row: &Response) {
    let p = look.palette;
    if selected {
        painter.rect_filled(rect, 0.0, p.selected.to_color32());
        let bar = Rect::from_min_size(rect.min, vec2(SELECTION_BAR, rect.height()));
        painter.rect_filled(bar, 0.0, p.accent.to_color32());
    } else if row.is_pointer_button_down_on() {
        painter.rect_filled(rect, 0.0, p.press.to_color32());
    } else if row.hovered() {
        painter.rect_filled(rect, 0.0, p.hover.to_color32());
    }
}

/// The symbol of a status; each has its own shape, so that colour is not the
/// only cue.
pub fn status_icon(status: DownloadStatus) -> Icon {
    match status {
        DownloadStatus::Pending => Icon::Pending,
        DownloadStatus::Downloading => Icon::Downloading,
        DownloadStatus::Paused => Icon::Paused,
        DownloadStatus::Completed => Icon::Completed,
        DownloadStatus::Error => Icon::Error,
        DownloadStatus::Deleted => Icon::Deleted,
    }
}

pub fn status_colour(look: &Look, status: DownloadStatus) -> Oklch {
    let p = look.palette;
    match status {
        DownloadStatus::Pending => p.status_pending,
        DownloadStatus::Downloading => p.status_downloading,
        DownloadStatus::Paused => p.status_paused,
        DownloadStatus::Completed => p.status_completed,
        DownloadStatus::Error => p.status_error,
        DownloadStatus::Deleted => p.status_deleted,
    }
}

/// The ring of a part that has the keyboard focus, drawn inside it.
pub fn focus_ring(painter: &Painter, rect: Rect, look: &Look) {
    painter.rect_stroke(
        rect,
        0.0,
        Stroke::new(FOCUS_RING, look.palette.accent.to_color32()),
        StrokeKind::Inside,
    );
}

/// The dashed accent outline of a drop target, drawn inside `rect`. The dashes
/// tell it from the solid ring of the keyboard focus. A dash is as long as two
/// widths of the line, and a gap as long as one.
pub fn drop_outline(painter: &Painter, rect: Rect, look: &Look) {
    let inset = FOCUS_RING / 2.0;
    let rect = rect.shrink(inset);
    let path = [
        rect.left_top(),
        rect.right_top(),
        rect.right_bottom(),
        rect.left_bottom(),
        rect.left_top(),
    ];
    painter.extend(Shape::dashed_line(
        &path,
        Stroke::new(FOCUS_RING, look.palette.accent.to_color32()),
        2.0 * FOCUS_RING,
        FOCUS_RING,
    ));
}

/// The title of a pane: bold muted text and a line under it that takes the
/// last pixel row of the rectangle.
pub fn pane_title(painter: &Painter, rect: Rect, look: &Look, font: FontId, text: &str) {
    let p = look.palette;
    let galley = painter.layout_no_wrap(text.to_owned(), font, p.muted.to_color32());
    paint_text(
        painter,
        galley,
        Rect::from_min_max(
            pos2(rect.left() + look.sizes.pane_padding, rect.top()),
            pos2(rect.right() - SPACE_3, rect.bottom()),
        ),
        Align::Min,
    );
    let line = Rect::from_min_max(pos2(rect.left(), rect.bottom() - HAIRLINE), rect.max);
    painter.rect_filled(line, 0.0, p.line.to_color32());
}

/// The title of a lower pane with its close button at the end. Gives whether
/// the button was clicked. `close` names the button, which is also its tooltip.
pub fn closable_pane_title(
    ui: &mut Ui,
    id: Id,
    rect: Rect,
    look: &Look,
    title: &str,
    close: &str,
) -> bool {
    pane_title(ui.painter(), rect, look, strong_font(ui), title);
    let side = look.sizes.control_height;
    let button = Rect::from_center_size(
        pos2(rect.right() - SPACE_3 - side / 2.0, rect.center().y),
        vec2(side, side),
    );
    icon_button(ui, id, button, Icon::Close, close, true, look).clicked()
}

/// The padding of the text inside a field, as the mock has it: `space-3` and
/// the border, where egui's margin does not count the border. `icon` is the
/// room that an icon takes at the start.
pub fn field_margin(icon: f32) -> egui::Margin {
    let side = (SPACE_3 + HAIRLINE) as i8;
    egui::Margin {
        left: side + icon as i8,
        right: side,
        top: 0,
        bottom: 0,
    }
}

/// The bar of a download: the track, and over it the share that is done. A bar
/// on a selected row has an overlay for a track, because the usual track is as
/// light as that row's fill.
pub fn progress_bar(
    painter: &Painter,
    rect: Rect,
    look: &Look,
    share: Option<f32>,
    on_selected: bool,
) {
    let p = look.palette;
    let radius = CornerRadius::same(RADIUS_SM as u8);
    let track = if on_selected {
        p.press
    } else {
        p.progress_track
    };
    painter.rect_filled(rect, radius, track.to_color32());
    if let Some(share) = share {
        let fill = Rect::from_min_size(rect.min, vec2(rect.width() * share, rect.height()));
        painter.rect_filled(fill, radius, p.accent.to_color32());
    }
}

/// One line of text in `area`, cut with an ellipsis. The whole text is the
/// tooltip of a text that was cut, and only then a part is made for the pointer.
pub fn tipped_text(
    ui: &Ui,
    id: Id,
    text: &str,
    font: FontId,
    colour: Color32,
    area: Rect,
    align: Align,
) -> Rect {
    let galley = elided(ui.painter(), text, font, colour, area.width());
    let cut = galley.elided;
    let rect = paint_text(ui.painter(), galley, area, align);
    if cut {
        ui.interact(rect, id, Sense::hover()).on_hover_text(text);
    }
    rect
}

/// The direction of a splitter's line.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Axis {
    /// A vertical line between two regions side by side; dragged sideways.
    Vertical,
    /// A horizontal line between two regions on top of each other.
    Horizontal,
}

/// A splitter on the hairline `line`. Its hit area is `SPLITTER_SIZE` wide
/// and reaches over its neighbours, so it is made after them, and it shows a
/// ring under the pointer and while it is dragged. While it is dragged it
/// gives the edge that the line is to have: the left edge of a vertical line,
/// the top edge of a horizontal one. `name` is what the control is called.
pub fn splitter(
    ui: &mut Ui,
    id: Id,
    line: Rect,
    axis: Axis,
    name: &str,
    look: &Look,
) -> Option<f32> {
    let reach = (SPLITTER_SIZE - HAIRLINE) / 2.0;
    let (area, coordinate, cursor): (Rect, fn(Pos2) -> f32, CursorIcon) = match axis {
        Axis::Vertical => (
            line.expand2(vec2(reach, 0.0)),
            |pos| pos.x,
            CursorIcon::ResizeColumn,
        ),
        Axis::Horizontal => (
            line.expand2(vec2(0.0, reach)),
            |pos| pos.y,
            CursorIcon::ResizeRow,
        ),
    };
    let response = ui.interact(area, id, Sense::DRAG);
    response.widget_info(|| WidgetInfo::labeled(Role::Splitter, true, name));
    if response.hovered() || response.dragged() {
        ui.ctx().set_cursor_icon(cursor);
    }

    let edge = coordinate(line.min);
    let mut wanted = None;
    if response.drag_started()
        && let Some(pointer) = response.interact_pointer_pos()
    {
        // Where the line was grabbed, so that it does not jump to the pointer.
        let grip = coordinate(pointer) - edge;
        ui.data_mut(|data| data.insert_temp(id, grip));
    }
    if response.dragged()
        && let Some(pointer) = response.interact_pointer_pos()
    {
        let grip = ui.data(|data| data.get_temp::<f32>(id)).unwrap_or(0.0);
        wanted = Some(coordinate(pointer) - grip);
    }

    if response.hovered() || response.dragged() {
        let p = look.palette;
        let colour = if response.dragged() {
            p.accent
        } else {
            p.scrollbar
        };
        let ring = match axis {
            Axis::Vertical => {
                Rect::from_center_size(line.center(), vec2(FOCUS_RING, line.height()))
            }
            Axis::Horizontal => {
                Rect::from_center_size(line.center(), vec2(line.width(), FOCUS_RING))
            }
        };
        ui.painter().rect_filled(ring, 0.0, colour.to_color32());
    }
    wanted
}

/// A button of `rect` that holds one icon and is named by `name`, which is
/// also its tooltip. A disabled one is dimmed and sends nothing.
pub fn icon_button(
    ui: &mut Ui,
    id: Id,
    rect: Rect,
    icon: Icon,
    name: &str,
    enabled: bool,
    look: &Look,
) -> Response {
    let p = look.palette;
    let sense = if enabled {
        Sense::click()
    } else {
        Sense::hover()
    };
    let response = ui.interact(rect, id, sense);
    response.widget_info(|| WidgetInfo::labeled(Role::Button, enabled, name));
    let radius = CornerRadius::same(RADIUS_MD as u8);
    if enabled && response.is_pointer_button_down_on() {
        let painter = ui.painter();
        painter.rect_filled(rect, radius, p.press.to_color32());
        painter.rect_stroke(
            rect,
            radius,
            Stroke::new(HAIRLINE, p.muted.to_color32()),
            StrokeKind::Inside,
        );
    } else if enabled && response.hovered() {
        ui.painter().rect_filled(rect, radius, p.hover.to_color32());
    }
    let tint = if enabled { p.text } else { p.faint };
    icons::paint(
        ui.painter(),
        icon,
        icon_rect(rect.center()),
        tint.to_color32(),
    );
    response.on_hover_text(name)
}

/// A button of a dialog: the text between paddings, in the height of a dialog
/// button. A primary one has the accent fill. It takes the keyboard focus, so
/// Tab reaches it and Space or Enter on it clicks it.
pub fn button(
    ui: &mut Ui,
    id: Id,
    label: &str,
    primary: bool,
    enabled: bool,
    look: &Look,
) -> Response {
    button_shaped(
        ui,
        id,
        label,
        primary,
        enabled,
        look.sizes.dialog_button_height,
        None,
        look,
    )
}

/// [`button`] with its own height, and with `width` where the button is not as
/// wide as its text and paddings: a button of a form is as high as a control.
#[allow(clippy::too_many_arguments)]
pub fn button_shaped(
    ui: &mut Ui,
    id: Id,
    label: &str,
    primary: bool,
    enabled: bool,
    height: f32,
    width: Option<f32>,
    look: &Look,
) -> Response {
    let p = look.palette;
    let font = body_font(ui);
    let (text, fill, border) = match (primary, enabled) {
        (_, false) => (p.faint, None, p.line),
        (true, true) => (p.on_accent, Some(p.accent), p.accent),
        (false, true) => (p.text, Some(p.control), p.border),
    };
    let galley = ui
        .painter()
        .layout_no_wrap(label.to_owned(), font, text.to_color32());
    // The padding and the border are both outside the text, as in the mock.
    let size = vec2(
        width.unwrap_or(galley.size().x + 2.0 * (SPACE_5 + HAIRLINE)),
        height,
    );
    let (rect, _) = ui.allocate_exact_size(size, Sense::hover());
    let sense = if enabled {
        Sense::click()
    } else {
        Sense::hover()
    };
    let response = ui.interact(rect, id, sense);
    response.widget_info(|| WidgetInfo::labeled(Role::Button, enabled, label));

    let painter = ui.painter();
    let radius = CornerRadius::same(RADIUS_MD as u8);
    let pressed = enabled && response.is_pointer_button_down_on();
    let hovered = enabled && response.hovered();
    if let Some(fill) = fill {
        painter.rect_filled(rect, radius, fill.to_color32());
    }
    let mut border = border;
    if hovered || pressed {
        if primary {
            // The accent fill is as light as its own layers, so an inner ring
            // in the ink colour shows the state: one line, then two.
            let width = if pressed { FOCUS_RING } else { HAIRLINE };
            painter.rect_stroke(
                rect,
                radius,
                Stroke::new(width, p.on_accent.to_color32()),
                StrokeKind::Inside,
            );
        } else {
            let layer = if pressed { p.press } else { p.hover };
            painter.rect_filled(rect, radius, layer.to_color32());
            border = if pressed { p.muted } else { p.input_border };
        }
    }
    if !(primary && (hovered || pressed)) {
        painter.rect_stroke(
            rect,
            radius,
            Stroke::new(HAIRLINE, border.to_color32()),
            StrokeKind::Inside,
        );
    }
    if response.has_focus() {
        // Inside a plain button; outside the accent fill, which would hide it.
        let (ring, kind) = if primary {
            (rect.expand(HAIRLINE), StrokeKind::Inside)
        } else {
            (rect, StrokeKind::Inside)
        };
        painter.rect_stroke(
            ring,
            radius,
            Stroke::new(FOCUS_RING, p.accent.to_color32()),
            kind,
        );
    }
    let at = Rect::from_center_size(rect.center(), galley.size());
    paint_text(painter, galley, at, Align::Min);
    response
}

/// What a text field of a dialog is.
#[derive(Clone, Copy)]
pub struct Field<'a> {
    pub id: Id,
    pub width: f32,
    pub placeholder: &'a str,
    /// What the field is called.
    pub name: &'a str,
    pub invalid: bool,
    /// Shown without a fill, in the faint colour, and takes no input.
    pub disabled: bool,
}

/// How a text field differs from the one of a plain dialog.
#[derive(Clone, Copy)]
pub struct FieldShape {
    pub height: f32,
    /// The text ends at the right edge, as a number does.
    pub end: bool,
    /// The text is shown in the muted colour: a value that the field takes from
    /// somewhere else.
    pub muted: bool,
}

/// A one-line text field of a dialog, `width` wide. While it has no focus it
/// shows its text cut with an ellipsis, which a text edit cannot do; with the
/// focus it is the text edit. `name` is what the field is called, and what
/// the placeholder says. An invalid field has the error colour on its border.
pub fn text_field(ui: &mut Ui, text: &mut String, field: &Field<'_>, look: &Look) -> Response {
    let shape = FieldShape {
        height: look.sizes.dialog_control_height,
        end: false,
        muted: false,
    };
    text_field_shaped(ui, text, field, shape, look)
}

/// [`text_field`] with the height, the alignment and the colour of the text
/// of `shape`.
pub fn text_field_shaped(
    ui: &mut Ui,
    text: &mut String,
    field: &Field<'_>,
    shape: FieldShape,
    look: &Look,
) -> Response {
    let Field {
        id,
        width,
        placeholder,
        name,
        invalid,
        disabled,
    } = *field;
    let p = look.palette;
    let height = shape.height;
    let ink = if shape.muted { p.muted } else { p.text };
    let (edge, side) = if shape.end {
        (Align2::RIGHT_CENTER, Align::Max)
    } else {
        (Align2::LEFT_CENTER, Align::Min)
    };
    let (rect, _) = ui.allocate_exact_size(vec2(width, height), Sense::hover());
    let inner = rect.shrink2(vec2(SPACE_3 + HAIRLINE, 0.0));
    let font = body_font(ui);
    let focused = !disabled && ui.memory(|memory| memory.has_focus(id));
    let radius = CornerRadius::same(RADIUS_MD as u8);
    let hovered = !disabled && !focused && ui.rect_contains_pointer(rect);
    if !disabled {
        ui.painter().rect_filled(rect, radius, p.field.to_color32());
    }
    if hovered {
        ui.painter().rect_filled(rect, radius, p.hover.to_color32());
    }

    let response = if disabled {
        let response = ui.interact(rect, id, Sense::hover());
        response.widget_info(|| text_input_info(false, name, text));
        let galley = elided(
            ui.painter(),
            text,
            font,
            p.faint.to_color32(),
            inner.width(),
        );
        paint_text(ui.painter(), galley, inner, side);
        response
    } else if focused {
        // The selection keeps the text colour: the accent on the selected
        // fill does not have the contrast of the text.
        let visuals = ui.visuals_mut();
        visuals.selection.bg_fill = p.selected.to_color32();
        visuals.selection.stroke = Stroke::new(HAIRLINE, p.text.to_color32());
        let edit = TextEdit::singleline(text)
            .id(id)
            .font(font.clone())
            .frame(egui::Frame::NONE)
            .margin(egui::Margin::ZERO)
            .text_color(ink.to_color32())
            .hint_text(egui::RichText::new(placeholder).color(p.muted.to_color32()))
            .align(edge)
            .desired_width(inner.width());
        ui.put(inner, edit).accessible_name(name)
    } else {
        let response = ui.interact(rect, id, Sense::click());
        response.widget_info(|| text_input_info(true, name, text));
        if response.clicked() {
            response.request_focus();
        }
        let (shown, colour) = if text.is_empty() {
            (placeholder, p.muted)
        } else {
            (text.as_str(), ink)
        };
        let galley = elided(
            ui.painter(),
            shown,
            font,
            colour.to_color32(),
            inner.width(),
        );
        paint_text(ui.painter(), galley, inner, side);
        response
    };

    // The border, over the text: nothing of the text reaches it. A field that
    // got the focus in this frame has the ring from the next one on.
    let painter = ui.painter();
    let border = if disabled {
        p.line
    } else if invalid {
        p.error
    } else if focused {
        p.accent
    } else if hovered {
        p.muted
    } else {
        p.input_border
    };
    painter.rect_stroke(
        rect,
        radius,
        Stroke::new(HAIRLINE, border.to_color32()),
        StrokeKind::Inside,
    );
    if focused {
        painter.rect_stroke(
            rect,
            radius,
            Stroke::new(FOCUS_RING, p.accent.to_color32()),
            StrokeKind::Inside,
        );
    }
    response
}

/// What a field that is not being edited tells: its name and its text.
fn text_input_info(enabled: bool, name: &str, text: &str) -> WidgetInfo {
    let mut info = WidgetInfo::labeled(Role::TextInput, enabled, name);
    info.current_text_value = Some(text.to_owned());
    info
}

/// A message that belongs to a dialog's task and does not stop it: the error
/// icon and the text on the error fill, `width` wide.
pub fn note(ui: &mut Ui, width: f32, text: &str, look: &Look) {
    let p = look.palette;
    let font = body_font(ui);
    let text_width = width - 2.0 * SPACE_3 - ICON_SIZE - SPACE_3;
    let galley = ui
        .painter()
        .layout(text.to_owned(), font, p.text.to_color32(), text_width);
    let height = galley.size().y.max(ICON_SIZE) + 2.0 * SPACE_3;
    let (rect, _) = ui.allocate_exact_size(vec2(width, height), Sense::hover());
    let painter = ui.painter();
    painter.rect_filled(
        rect,
        CornerRadius::same(RADIUS_MD as u8),
        p.error_soft.to_color32(),
    );
    icons::paint(
        painter,
        Icon::Error,
        icon_rect(pos2(
            rect.left() + SPACE_3 + ICON_SIZE / 2.0,
            rect.top() + SPACE_3 + galley.rows.first().map_or(ICON_SIZE, |row| row.height()) / 2.0,
        )),
        p.status_error.to_color32(),
    );
    painter.galley(
        pos2(
            rect.left() + 2.0 * SPACE_3 + ICON_SIZE,
            rect.top() + SPACE_3,
        ),
        galley,
        Color32::PLACEHOLDER,
    );
}

/// A message of a dialog that tells what happened and is no error: the text
/// in the muted colour, without the fill and the icon of [`note`].
pub fn info_note(ui: &mut Ui, width: f32, text: &str, look: &Look) {
    let galley = ui.painter().layout(
        text.to_owned(),
        body_font(ui),
        look.palette.muted.to_color32(),
        width,
    );
    let (rect, _) =
        ui.allocate_exact_size(vec2(width, galley.size().y.max(ICON_SIZE)), Sense::hover());
    paint_text(ui.painter(), galley, rect, Align::Min);
}

/// A check box. It has no text of its own: `name` is what the row calls it,
/// and what a screen reader says. The hit area is as high as a control.
pub fn check_box(
    ui: &mut Ui,
    id: Id,
    checked: bool,
    name: &str,
    enabled: bool,
    look: &Look,
) -> Response {
    let p = look.palette;
    let (rect, _) =
        ui.allocate_exact_size(vec2(CHECK_SIZE, look.sizes.control_height), Sense::hover());
    let sense = if enabled {
        Sense::click()
    } else {
        Sense::hover()
    };
    let response = ui.interact(rect, id, sense);
    response.widget_info(|| WidgetInfo::selected(Role::CheckBox, enabled, checked, name));

    let square = Rect::from_center_size(rect.center(), vec2(CHECK_SIZE, CHECK_SIZE));
    let radius = CornerRadius::same(RADIUS_SM as u8);
    let hovered = enabled && response.hovered();
    let pressed = enabled && response.is_pointer_button_down_on();
    let painter = ui.painter();
    let (fill, mut border) = match (enabled, checked) {
        (false, true) => (None, p.faint),
        (false, false) => (None, p.line),
        (true, true) => (Some(p.accent), p.accent),
        (true, false) => (Some(p.field), p.input_border),
    };
    if let Some(fill) = fill {
        painter.rect_filled(square, radius, fill.to_color32());
    }
    if pressed || hovered {
        let layer = if pressed { p.press } else { p.hover };
        painter.rect_filled(square, radius, layer.to_color32());
        border = p.text;
    }
    painter.rect_stroke(
        square,
        radius,
        Stroke::new(HAIRLINE, border.to_color32()),
        StrokeKind::Inside,
    );
    if checked {
        let mark = if enabled { p.on_accent } else { p.faint };
        icons::paint(
            painter,
            Icon::Check,
            square.shrink(HAIRLINE),
            mark.to_color32(),
        );
    }
    if response.has_focus() {
        painter.rect_stroke(
            square,
            radius,
            Stroke::new(FOCUS_RING, p.accent.to_color32()),
            StrokeKind::Inside,
        );
    }
    response
}

/// The closed state of a select: the chosen value and an arrow, in `rect`. A
/// click opens the list, which the caller draws. `open` marks the select whose
/// list is open. A value that is cut has its whole text as a tooltip.
#[allow(clippy::too_many_arguments)]
pub fn select_button(
    ui: &mut Ui,
    id: Id,
    rect: Rect,
    value: &str,
    name: &str,
    open: bool,
    enabled: bool,
    muted: bool,
    look: &Look,
) -> Response {
    let p = look.palette;
    let sense = if enabled {
        Sense::click()
    } else {
        Sense::hover()
    };
    let response = ui.interact(rect, id, sense);
    response.widget_info(|| {
        let mut info = WidgetInfo::labeled(Role::ComboBox, enabled, name);
        info.current_text_value = Some(value.to_owned());
        info
    });
    let radius = CornerRadius::same(RADIUS_MD as u8);
    let hovered = enabled && !open && response.hovered();
    let pressed = enabled && (open || response.is_pointer_button_down_on());
    let painter = ui.painter().clone();
    if enabled {
        painter.rect_filled(rect, radius, p.field.to_color32());
    }
    let border = if !enabled {
        p.line
    } else if pressed {
        painter.rect_filled(rect, radius, p.press.to_color32());
        p.accent
    } else if hovered {
        painter.rect_filled(rect, radius, p.hover.to_color32());
        p.muted
    } else {
        p.input_border
    };
    painter.rect_stroke(
        rect,
        radius,
        Stroke::new(HAIRLINE, border.to_color32()),
        StrokeKind::Inside,
    );
    let inner = rect.shrink2(vec2(SPACE_3 + HAIRLINE, 0.0));
    let tint = if enabled { p.muted } else { p.faint };
    icons::paint(
        &painter,
        Icon::ChevronDown,
        icon_rect(pos2(inner.right() - ICON_SIZE / 2.0, inner.center().y)),
        tint.to_color32(),
    );
    let ink = if !enabled {
        p.faint
    } else if muted {
        p.muted
    } else {
        p.text
    };
    let area = Rect::from_min_max(
        inner.min,
        pos2(inner.right() - ICON_SIZE - SPACE_3, inner.bottom()),
    );
    tipped_text(
        ui,
        Id::unique((id, "value")),
        value,
        body_font(ui),
        ink.to_color32(),
        area,
        Align::Min,
    );
    if response.has_focus() {
        painter.rect_stroke(
            rect,
            radius,
            Stroke::new(FOCUS_RING, p.accent.to_color32()),
            StrokeKind::Inside,
        );
    }
    response
}

/// Selects all the text of the field `id`, so that what is typed next replaces
/// it. The selection is kept for the frame in which the field is a text edit.
pub fn select_all(ctx: &egui::Context, id: Id, text: &str) {
    let mut state = TextEdit::load_state(ctx, id).unwrap_or_default();
    state
        .cursor
        .set_char_range(Some(egui::text::CCursorRange::two(
            egui::text::CCursor::new(0),
            egui::text::CCursor::new(text.chars().count()),
        )));
    state.store(ctx, id);
}
