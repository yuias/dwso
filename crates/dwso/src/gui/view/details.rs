//! The details pane: what is known of the focused download. Everything is laid
//! out by hand on the grid of the mock (a label, a value, a second label and
//! its value on the first row, then rows whose value spans the width), and the
//! pane scrolls when its height does not hold the rows.

use super::{Frame, list};
use crate::download::http_errors::HttpErrorInfo;
use crate::download::task::{DownloadStatus, DownloadTask};
use crate::gui::icons::{self, Icon};
use crate::gui::parts;
use crate::gui::style::Look;
use crate::gui::style::tokens::{ICON_SIZE, PROGRESS_HEIGHT, RADIUS_MD, SPACE_1, SPACE_3};
use crate::ui::item_edit::{find_header, masked_headers};
use crate::util::format::format_size;
use crate::util::i18n::Translator;
use egui::text::{ByteIndex, LayoutJob, LayoutSection, TextFormat, TextWrapping};
use egui::{
    Align, CornerRadius, FontId, Galley, Id, Painter, Rect, ScrollArea, Ui, UiBuilder, pos2, vec2,
};
use std::sync::Arc;

/// The width of the bar of the Progress row.
const BAR_WIDTH: f32 = 160.0;

/// The least width of the bar, where the text takes the room.
const BAR_MIN_WIDTH: f32 = 2.0 * ICON_SIZE;

/// The error of a download as the pane shows it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ErrorBox {
    /// `HTTP 404 - Not Found`; none for an error without an HTTP status.
    pub title: Option<String>,
    /// The advice for the status, or the error text itself.
    pub text: String,
}

/// The error box of `task`, if it has an error. The explanation belongs to the
/// last HTTP status, and only an error status (4xx, 5xx) has one: the server
/// answered 200 for a download that later lost its connection, and that
/// status says nothing about the failure, so the error text is shown.
pub fn error_box(task: &DownloadTask) -> Option<ErrorBox> {
    let error = task.error_message.as_ref()?;
    Some(
        match task
            .last_status_code
            .filter(|code| (400..600).contains(code))
        {
            Some(code) => {
                let info = HttpErrorInfo::from_status(code);
                ErrorBox {
                    title: Some(info.format()),
                    text: info.suggestion,
                }
            }
            None => ErrorBox {
                title: None,
                text: error.clone(),
            },
        },
    )
}

/// The lines of the Headers row, one for each header with its value masked
/// where it is sensitive. Every drawn text and tooltip of a header comes from
/// these strings.
pub fn header_lines(task: &DownloadTask) -> Vec<String> {
    masked_headers(task)
        .into_iter()
        .map(|(name, value)| format!("{name}: {value}"))
        .collect()
}

/// The task whose details are shown: the focused one of the snapshot, as long
/// as it is also the focus of the list. The snapshot follows a change of the
/// focus a little later, and meanwhile the old task must not be shown.
fn shown_task<'a>(frame: &'a Frame<'_>) -> Option<&'a DownloadTask> {
    let task = frame.snapshot.focused.as_deref()?;
    (frame.state.selection.focus() == Some(task.id)).then_some(task)
}

/// Draws the pane in `rect`.
pub fn show(ui: &mut Ui, rect: Rect, frame: &mut Frame<'_>) {
    let (look, t) = (frame.look, &*frame.snapshot.translator);
    let title = Rect::from_min_size(rect.min, vec2(rect.width(), look.sizes.header_height));
    if parts::closable_pane_title(
        ui,
        Id::unique(("pane", "details")),
        title,
        look,
        &t.t("gui-details"),
        &t.t("gui-hide-details"),
    ) {
        frame.state.panes.details = false;
    }

    let Some(task) = shown_task(frame) else {
        return;
    };
    let body = Rect::from_min_max(title.left_bottom(), rect.max);
    ui.scope_builder(UiBuilder::new().max_rect(body), |ui| {
        ScrollArea::vertical()
            .id_salt("details")
            .auto_shrink(false)
            .show(ui, |ui| paint(ui, task, look, t));
    });
}

/// The error box as it is laid out: the title, and the text that wraps in the
/// width that is left of the box.
struct ErrorLayout {
    title: Option<Arc<Galley>>,
    text: Arc<Galley>,
    /// The height of the box: a row, or more where the text takes more lines.
    height: f32,
    /// Where the title and the text start, from the top of the box.
    title_top: f32,
    text_top: f32,
}

/// Lays out the error box for a text column of `column` points. The text
/// starts after the title, and the lines that follow start under it, as the
/// mock's inline text does; where not even its first word fits after the
/// title, it starts on the next line.
fn error_layout(
    painter: &Painter,
    error: &ErrorBox,
    fonts: (FontId, FontId),
    look: &Look,
    column: f32,
) -> ErrorLayout {
    let (body, strong) = fonts;
    let p = look.palette;
    let colour = if error.title.is_some() {
        p.muted
    } else {
        p.text
    };
    let title = error
        .title
        .as_ref()
        .map(|title| parts::elided(painter, title, strong, p.text.to_color32(), column));
    let wrapped = |lead: f32| {
        let mut section = LayoutSection::new(
            ByteIndex(0)..ByteIndex(error.text.len()),
            TextFormat::simple(body.clone(), colour.to_color32()),
        );
        section.leading_space = lead;
        let job = LayoutJob {
            text: error.text.clone(),
            sections: vec![section],
            wrap: TextWrapping::wrap_at_width(column.max(0.0)),
            ..LayoutJob::default()
        };
        painter.layout_job(job)
    };
    let mut inline = title.is_some();
    let mut text = wrapped(title.as_ref().map_or(0.0, |title| title.size().x + SPACE_3));
    // A first word that does not fit after the title leaves the first row of
    // the text empty and wraps to the next.
    if inline && text.rows.first().is_none_or(|row| row.glyphs.is_empty()) {
        inline = false;
        text = wrapped(0.0);
    }
    let title_height = title.as_ref().map_or(0.0, |title| title.size().y);
    let first = text.rows.first().map_or(0.0, |row| row.height());
    // The first line of the box: the title, with the text after it when it
    // fits there. A single line fills a row, with the same space above and
    // below it, and each part is in the middle of the line.
    let line = if inline {
        title_height.max(first)
    } else if title.is_some() {
        title_height
    } else {
        first
    };
    let block = if inline {
        text.size().y - first + line
    } else {
        title_height + text.size().y
    };
    let space = ((look.sizes.row_height - line) / 2.0).max(0.0);
    ErrorLayout {
        height: block + 2.0 * space,
        title_top: space + (line - title_height) / 2.0,
        text_top: if inline {
            space + (line - first) / 2.0
        } else {
            space + title_height
        },
        title,
        text,
    }
}

fn paint(ui: &mut Ui, task: &DownloadTask, look: &Look, t: &Translator) {
    let p = look.palette;
    let sizes = &look.sizes;
    let row = sizes.row_height;
    let (pane_padding, column_gap) = (sizes.pane_padding, sizes.detail_column_gap);
    let font = parts::body_font(ui);
    let origin = ui.max_rect().min;
    let width = ui.max_rect().width();
    let error = error_box(task);
    let headers = header_lines(task);
    let painter = ui.painter().clone();

    // The error box takes what its text needs, so its height is known before
    // the rows below it are placed.
    let left = origin.x + pane_padding;
    let inner = (width - 2.0 * pane_padding).max(0.0);
    let text_start = pane_padding + ICON_SIZE + SPACE_3;
    let error = error.map(|error| {
        let column = inner - text_start - pane_padding;
        error_layout(
            &painter,
            &error,
            (font.clone(), parts::strong_font(ui)),
            look,
            column,
        )
    });

    let lines = 5 + headers.len();
    let height = 2.0 * sizes.detail_padding_y
        + row * lines as f32
        + error
            .as_ref()
            .map_or(0.0, |layout| layout.height + 2.0 * SPACE_1);
    ui.expand_to_include_rect(Rect::from_min_size(origin, vec2(width, height)));

    // The grid of the mock: two label columns that are as wide as their
    // labels, and two value columns that share the rest.
    let labels = [
        t.t("gui-detail-status"),
        t.t("gui-column-progress"),
        t.t("dialog-add-download-url"),
        t.t("dialog-item-edit-save-path"),
        t.t("dialog-item-edit-referrer"),
        t.t("settings-folder-headers"),
    ];
    let size_label = t.t("gui-column-size");
    let measure = |text: &str| {
        painter
            .layout_no_wrap(text.to_owned(), font.clone(), p.muted.to_color32())
            .size()
            .x
    };
    let first = labels
        .iter()
        .map(|label| measure(label))
        .fold(0.0, f32::max);
    let second = measure(&size_label);
    let value_1 = left + first + column_gap;
    let share = ((inner - first - second - 3.0 * column_gap) / 2.0).max(0.0);
    let label_2 = value_1 + share + column_gap;
    let value_2 = label_2 + second + column_gap;
    let wide = (left + inner - value_1).max(0.0);

    let cell = |x: f32, y: f32, w: f32| Rect::from_min_size(pos2(x, y), vec2(w.max(0.0), row));
    let mut n = 0;
    let mut tip_id = || {
        n += 1;
        Id::unique(("detail", n))
    };
    let label = |ui: &Ui, id: Id, text: &str, at: Rect| {
        parts::tipped_text(
            ui,
            id,
            text,
            font.clone(),
            p.muted.to_color32(),
            at,
            Align::Min,
        );
    };
    let value = |ui: &Ui, id: Id, text: &str, colour: egui::Color32, at: Rect| {
        parts::tipped_text(ui, id, text, font.clone(), colour, at, Align::Min)
    };

    let mut y = origin.y + sizes.detail_padding_y;

    // Status and size.
    let waiting = task.status == DownloadStatus::Downloading && task.started_at.is_none();
    let status = if waiting {
        DownloadStatus::Pending
    } else {
        task.status
    };
    let status_text = t.t(if waiting {
        "gui-status-waiting"
    } else {
        match status {
            DownloadStatus::Pending => "gui-status-pending",
            DownloadStatus::Downloading => "gui-status-downloading",
            DownloadStatus::Paused => "gui-status-paused",
            DownloadStatus::Completed => "gui-status-completed",
            DownloadStatus::Error => "gui-status-error",
            DownloadStatus::Deleted => "gui-status-deleted",
        }
    });
    let colour = parts::status_colour(look, status).to_color32();
    label(ui, tip_id(), &labels[0], cell(left, y, first));
    icons::paint(
        &painter,
        parts::status_icon(status),
        parts::icon_rect(pos2(value_1 + ICON_SIZE / 2.0, y + row / 2.0)),
        colour,
    );
    let at = value_1 + ICON_SIZE + SPACE_3;
    value(
        ui,
        tip_id(),
        &status_text,
        colour,
        cell(at, y, share - ICON_SIZE - SPACE_3),
    );
    label(ui, tip_id(), &size_label, cell(label_2, y, second));
    let size = task
        .size
        .map_or_else(|| list::DASH.to_string(), format_size);
    value(
        ui,
        tip_id(),
        &size,
        p.text.to_color32(),
        cell(value_2, y, share),
    );
    y += row;

    // The error box spans the width, with a margin above and below.
    if let Some(layout) = &error {
        y += SPACE_1;
        let at = Rect::from_min_size(pos2(left, y), vec2(inner, layout.height));
        painter.rect_filled(
            at,
            CornerRadius::same(RADIUS_MD as u8),
            p.error_soft.to_color32(),
        );
        // The icon is in the middle of the first row, and the text starts as
        // high as a single line would.
        icons::paint(
            &painter,
            Icon::Error,
            parts::icon_rect(pos2(
                at.left() + pane_padding + ICON_SIZE / 2.0,
                at.top() + row / 2.0,
            )),
            p.status_error.to_color32(),
        );
        let x = at.left() + text_start;
        let put = |galley: &Arc<Galley>, top: f32| {
            parts::paint_text(
                &painter,
                galley.clone(),
                Rect::from_min_size(pos2(x, at.top() + top), galley.size()),
                Align::Min,
            );
        };
        if let Some(title) = &layout.title {
            put(title, layout.title_top);
        }
        put(&layout.text, layout.text_top);
        y += layout.height + SPACE_1;
    }

    // Progress: the bar, then the share and what is downloaded.
    label(ui, tip_id(), &labels[1], cell(left, y, first));
    let done = list::percent_of(task.downloaded, task.size);
    let progress = match done {
        Some(done) => format!("{done}% ({})", format_size(task.downloaded)),
        None => format_size(task.downloaded),
    };
    // The bar gives way to the text, down to a short one, so that a narrow
    // pane still shows how much is done.
    let bar_width = BAR_WIDTH
        .min(wide - measure(&progress) - SPACE_3)
        .max(BAR_MIN_WIDTH)
        .min(wide);
    let bar = Rect::from_center_size(
        pos2(value_1 + bar_width / 2.0, y + row / 2.0),
        vec2(bar_width, PROGRESS_HEIGHT),
    );
    let fraction = task
        .size
        .filter(|size| *size > 0)
        .map(|size| (task.downloaded.min(size) as f64 / size as f64) as f32);
    parts::progress_bar(&painter, bar, look, fraction, false);
    let at = bar.right() + SPACE_3;
    value(
        ui,
        tip_id(),
        &progress,
        p.text.to_color32(),
        cell(at, y, left + inner - at),
    );
    y += row;

    // URL, save path and referrer. An empty referrer is the policy's.
    let save_path = task.save_path.to_string_lossy();
    for (name, text) in [(&labels[2], task.url.as_str()), (&labels[3], &*save_path)] {
        label(ui, tip_id(), name, cell(left, y, first));
        value(
            ui,
            tip_id(),
            text,
            p.text.to_color32(),
            cell(value_1, y, wide),
        );
        y += row;
    }
    label(ui, tip_id(), &labels[4], cell(left, y, first));
    match find_header(task, "Referer").filter(|value| !value.is_empty()) {
        Some(referrer) => value(
            ui,
            tip_id(),
            referrer,
            p.text.to_color32(),
            cell(value_1, y, wide),
        ),
        None => value(
            ui,
            tip_id(),
            &t.t("details-referrer-policy"),
            p.muted.to_color32(),
            cell(value_1, y, wide),
        ),
    };
    y += row;

    // One line for each header, under the one label.
    for (index, line) in headers.iter().enumerate() {
        if index == 0 {
            label(ui, tip_id(), &labels[5], cell(left, y, first));
        }
        value(
            ui,
            tip_id(),
            line,
            p.muted.to_color32(),
            cell(value_1, y, wide),
        );
        y += row;
    }
}
