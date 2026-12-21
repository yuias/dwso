//! The summary line above the list and the status bar under the window.

use super::Frame;
use crate::download::task::DownloadStatus;
use crate::gui::command::UiCommand;
use crate::gui::icons::{self, Icon};
use crate::gui::notice;
use crate::gui::parts;
use crate::gui::style::tokens::{
    FIELD_WIDTH, HAIRLINE, ICON_SIZE, RADIUS_MD, SPACE_2, SPACE_3, SPACE_6,
};
use crate::ui::queue_view::QueueView;
use crate::ui::snapshot::{Row, Snapshot};
use crate::util::format::format_speed;
use egui::{
    Align, Align2, CornerRadius, Id, Rect, Role, Sense, Stroke, StrokeKind, TextEdit, Ui,
    WidgetInfo, pos2, vec2,
};

/// The narrowest search field of History. Where the line has less room than
/// the usual width, the field is this wide and the counts are cut.
const SEARCH_MIN_WIDTH: f32 = 96.0;

/// The counts of the summary line, each with the id of its label. A row that
/// waits for a slot counts as pending (`shown_status`), so the parts add up to
/// the total of a folder.
pub fn counts(rows: &[Row], history: bool) -> Vec<(&'static str, usize)> {
    let with = |status: DownloadStatus| {
        rows.iter()
            .filter(|row| row.shown_status() == status)
            .count()
    };
    let mut counts = vec![("gui-count-total", rows.len())];
    if history {
        counts.push(("gui-status-completed", with(DownloadStatus::Completed)));
        counts.push(("gui-status-deleted", with(DownloadStatus::Deleted)));
    } else {
        counts.push(("gui-status-downloading", with(DownloadStatus::Downloading)));
        counts.push(("gui-status-pending", with(DownloadStatus::Pending)));
        counts.push(("gui-status-paused", with(DownloadStatus::Paused)));
        counts.push(("gui-count-failed", with(DownloadStatus::Error)));
    }
    counts
}

/// The rows that run: their number and the sum of their speeds. A row that
/// waits for a slot does not run, and no folder is left out.
pub fn running(snapshot: &Snapshot) -> (usize, f64) {
    let rows = snapshot
        .folders
        .iter()
        .flat_map(|folder| &folder.rows)
        .filter(|row| row.shown_status() == DownloadStatus::Downloading);
    rows.fold((0, 0.0), |(count, speed), row| {
        (count + 1, speed + row.speed.unwrap_or(0.0))
    })
}

pub fn summary(ui: &mut Ui, rect: Rect, frame: &mut Frame<'_>) {
    let (snapshot, look) = (frame.snapshot, frame.look);
    let p = look.palette;
    let pane_padding = look.sizes.pane_padding;
    let t = &*snapshot.translator;
    let history = frame.state.view == QueueView::History;
    let font = parts::body_font(ui);
    let painter = ui.painter().clone();
    let shown = frame.state.shown_rows(snapshot);

    let mut x = rect.left() + pane_padding;
    for (label, count) in counts(&shown, history) {
        for (text, colour, gap) in [
            (t.t(label), p.muted, SPACE_2),
            (count.to_string(), p.text, SPACE_6),
        ] {
            let galley = painter.layout_no_wrap(text, font.clone(), colour.to_color32());
            let width = galley.size().x;
            let area = Rect::from_min_max(pos2(x, rect.top()), pos2(x + width, rect.bottom()));
            parts::paint_text(&painter, galley, area, Align::Min);
            x += width + gap;
        }
    }
    if !history {
        return;
    }

    // The search field is at the end of the line, a little lower than the line
    // so that it keeps a gap to the one above and below.
    let right = rect.right() - pane_padding;
    let width = FIELD_WIDTH
        .min(right - x)
        .max(SEARCH_MIN_WIDTH)
        .min(right - rect.left());
    let height = rect.height() - SPACE_2;
    let field = Rect::from_min_size(
        pos2(right - width, rect.center().y - height / 2.0),
        vec2(width, height),
    );
    // The icon sits in the padding of the field, 2 points further out.
    let margin = parts::field_margin(ICON_SIZE + SPACE_3 - 2.0);
    // The height of a field is the least that the style gives a control; this
    // one is lower than the others.
    let hint = t.t("gui-search-history");
    let response = ui
        .scope(|ui| {
            ui.spacing_mut().interact_size.y = height;
            ui.put(
                field,
                TextEdit::singleline(&mut frame.state.search)
                    .id(Id::unique("historysearch"))
                    .font(font)
                    .margin(margin)
                    // The style aligns the text to the top of a control; this
                    // field is lower than the others, so the text is centred,
                    // as a browser centres it.
                    .align(Align2::LEFT_CENTER)
                    .hint_text(&hint)
                    .desired_width(width),
            )
        })
        .inner
        .accessible_name(&hint);
    icons::paint(
        &painter,
        Icon::Search,
        parts::icon_rect(pos2(
            field.left() + HAIRLINE + SPACE_3 - 2.0 + ICON_SIZE / 2.0,
            field.center().y,
        )),
        p.muted.to_color32(),
    );
    if response.changed() {
        // The rows that the search hides leave the selection.
        let rows = frame.state.shown_rows(snapshot);
        frame.state.selection.reconcile(&rows);
    }
}

pub fn status(ui: &mut Ui, rect: Rect, frame: &mut Frame<'_>) {
    let (snapshot, look) = (frame.snapshot, frame.look);
    let p = look.palette;
    let (pane_padding, gap) = (look.sizes.pane_padding, look.sizes.status_gap);
    let t = &*snapshot.translator;
    let font = parts::body_font(ui);
    let painter = ui.painter().clone();

    // The counts are laid out from the right end at their own width; the
    // notice has what is left of the line, so it is the one that is cut.
    let (running, speed) = running(snapshot);
    let mut items = vec![
        (t.t("gui-status-downloading"), running.to_string()),
        (t.t("gui-limit"), snapshot.limit.to_string()),
        (t.t("gui-column-speed"), format_speed(speed)),
    ];
    let undo = snapshot.undo_batches > 0;
    if undo {
        items.insert(
            0,
            (
                t.t(UiCommand::Undo.label_id()),
                snapshot.undo_batches.to_string(),
            ),
        );
    }
    let measure = |text: &str, colour: egui::Color32| {
        painter.layout_no_wrap(text.to_owned(), font.clone(), colour)
    };
    let muted = p.muted.to_color32();
    let text = p.text.to_color32();
    let laid: Vec<_> = items
        .iter()
        .map(|(label, value)| (measure(label, muted), measure(value, text)))
        .collect();
    // The undo button has a padding of its own, which the others do not.
    let width_of = |index: usize| {
        let (label, value) = &laid[index];
        let inner = label.size().x + SPACE_2 + value.size().x;
        if undo && index == 0 {
            inner + 2.0 * SPACE_3
        } else {
            inner
        }
    };
    let separators = laid.len() - 1;
    let total: f32 =
        (0..laid.len()).map(width_of).sum::<f32>() + separators as f32 * (HAIRLINE + 2.0 * gap);
    let mut x = (rect.right() - pane_padding - total).max(rect.left());
    let group_left = x;

    let mut clicked_undo = false;
    for (index, (label, value)) in laid.iter().cloned().enumerate() {
        let width = width_of(index);
        let at = Rect::from_min_size(pos2(x, rect.top()), vec2(width, rect.height()));
        let mut inner = at;
        if undo && index == 0 {
            // The button is two points shorter than the bar on each side.
            let button = Rect::from_center_size(at.center(), vec2(width, rect.height() - SPACE_2));
            let response = ui.interact(button, Id::unique("statusundo"), Sense::CLICK);
            response.widget_info(|| WidgetInfo::labeled(Role::Button, true, &items[0].0));
            let radius = CornerRadius::same(RADIUS_MD as u8);
            if response.is_pointer_button_down_on() {
                painter.rect_filled(button, radius, p.press.to_color32());
                painter.rect_stroke(
                    button,
                    radius,
                    Stroke::new(HAIRLINE, muted),
                    StrokeKind::Inside,
                );
            } else if response.hovered() {
                painter.rect_filled(button, radius, p.hover.to_color32());
            }
            clicked_undo = response.clicked();
            inner = button.shrink2(vec2(SPACE_3, 0.0));
        }
        let label_width = label.size().x;
        parts::paint_text(&painter, label, inner, Align::Min);
        let value_at = Rect::from_min_max(
            pos2(inner.left() + label_width + SPACE_2, inner.top()),
            inner.max,
        );
        parts::paint_text(&painter, value, value_at, Align::Min);
        x += width;
        if index < separators {
            x += gap;
            let line = Rect::from_center_size(
                pos2(x + HAIRLINE / 2.0, rect.center().y),
                vec2(HAIRLINE, ICON_SIZE),
            );
            painter.rect_filled(line, 0.0, p.border.to_color32());
            x += HAIRLINE + gap;
        }
    }

    // While a drag is over the window the bar says where it would drop, in
    // place of the notice of the last action.
    let drop_target = frame.state.drag.as_ref().and_then(|drag| {
        snapshot
            .folders
            .iter()
            .find(|folder| folder.id == drag.folder)
    });
    if let Some(folder) = drop_target {
        let end = group_left - gap;
        let start = rect.left() + pane_padding;
        if end > start + ICON_SIZE + SPACE_3 {
            let colour = p.accent_text.to_color32();
            icons::paint(
                &painter,
                Icon::Add,
                parts::icon_rect(pos2(start + ICON_SIZE / 2.0, rect.center().y)),
                colour,
            );
            let text_start = start + ICON_SIZE + SPACE_3;
            parts::tipped_text(
                ui,
                Id::unique("statusdrop"),
                &t.t_args("gui-drop-target", &[("folder", &folder.name)]),
                font.clone(),
                colour,
                Rect::from_min_max(
                    pos2(text_start, rect.top()),
                    pos2((end - pane_padding).max(text_start), rect.bottom()),
                ),
                Align::Min,
            );
        }
    } else if let Some(notice) = &frame.state.notice {
        let message = notice::text(t, notice);
        let end = group_left - gap;
        if !message.is_empty() && end > rect.left() {
            let error = notice.is_error();
            let mut start = rect.left() + pane_padding;
            let colour = if error { p.error } else { p.text }.to_color32();
            if error {
                // The fill reaches to the edge of the window.
                let band = Rect::from_min_max(rect.left_top(), pos2(end, rect.bottom()));
                painter.rect_filled(band, 0.0, p.error_soft.to_color32());
                icons::paint(
                    &painter,
                    Icon::Error,
                    parts::icon_rect(pos2(start + ICON_SIZE / 2.0, rect.center().y)),
                    colour,
                );
                start += ICON_SIZE + SPACE_3;
            }
            let area = Rect::from_min_max(
                pos2(start, rect.top()),
                pos2((end - pane_padding).max(start), rect.bottom()),
            );
            parts::tipped_text(
                ui,
                Id::unique("statusnotice"),
                &message,
                font,
                colour,
                area,
                Align::Min,
            );
        }
    }

    if clicked_undo {
        frame
            .state
            .run(UiCommand::Undo, snapshot, ui.ctx(), frame.out);
    }
}
