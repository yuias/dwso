//! What several regions of the window share: the background of a row in its
//! states, a pane title, a splitter, a button that holds an icon, and text that
//! is cut at a width. Each paints from the tokens of the look it is given.

use crate::download::task::DownloadStatus;
use crate::gui::fonts::STRONG;
use crate::gui::icons::{self, Icon};
use crate::gui::style::Look;
use crate::gui::style::colour::Oklch;
use crate::gui::style::tokens::{
    FOCUS_RING, HAIRLINE, ICON_SIZE, RADIUS_MD, RADIUS_SM, SELECTION_BAR, SPACE_3, SPLITTER_SIZE,
};
use egui::emath::GuiRounding;
use egui::text::{LayoutJob, TextWrapping};
use egui::{
    Align, Color32, CornerRadius, CursorIcon, FontFamily, FontId, Galley, Id, Painter, Pos2, Rect,
    Response, Role, Sense, Stroke, StrokeKind, TextStyle, Ui, WidgetInfo, pos2, vec2,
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

/// The title of a pane: bold muted text and a line under it that takes the
/// last pixel row of the rectangle.
pub fn pane_title(painter: &Painter, rect: Rect, look: &Look, font: FontId, text: &str) {
    let p = look.palette;
    let galley = painter.layout_no_wrap(text.to_owned(), font, p.muted.to_color32());
    paint_text(
        painter,
        galley,
        Rect::from_min_max(
            pos2(rect.left() + SPACE_3, rect.top()),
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
    let response = ui.interact(area, id, Sense::drag());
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
