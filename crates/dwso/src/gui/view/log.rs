//! The log pane: the lines of the focused download in the log font, one row
//! for each, laid out by hand so that a log of thousands of lines costs the
//! rows that are visible.

use super::Frame;
use crate::download::task::{DownloadTask, LogEntry, LogLevel};
use crate::gui::parts;
use crate::gui::style::tokens::{LOG_PADDING, SPACE_4};
use egui::{
    Align, Color32, FontFamily, FontId, Id, Painter, Rect, ScrollArea, Ui, UiBuilder, pos2, vec2,
};

/// The task whose log is shown: the focused one of the snapshot, as long as it
/// is also the focus of the list (see the details pane).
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
        Id::unique(("pane", "log")),
        title,
        look,
        &t.t("gui-log"),
        &t.t("gui-hide-log"),
    ) {
        frame.state.panes.log = false;
    }

    let Some(task) = shown_task(frame) else {
        return;
    };
    let body = Rect::from_min_max(title.left_bottom(), rect.max);
    let font = FontId::new(frame.snapshot.gui.log_font_size(), FontFamily::Monospace);
    let row = look.sizes.log_row_height;
    let lift = digit_lift(ui.painter(), &font);
    // The padding is measured from the edge of the pane, as in the mock, whose
    // bar floats over the lines; here the bar has a lane of its own, which is
    // part of that padding.
    let pane_end = rect.right() - look.sizes.pane_padding;
    let lines = task.logs.as_slice();
    ui.scope_builder(UiBuilder::new().max_rect(body), |ui| {
        // The state of the bar is kept for each task, and a bar that has not
        // been touched sticks to the end. So the log of a task that comes
        // into focus starts at its end, and one that the user scrolled up
        // keeps its place while lines are added.
        let mut painted_from = 0.0;
        let scrolled = ScrollArea::vertical()
            .id_salt(("logscroll", task.id))
            .auto_shrink(false)
            .stick_to_bottom(true)
            .show_viewport(ui, |ui, viewport| {
                painted_from = viewport.min.y;
                let origin = ui.max_rect().min;
                let width = ui.max_rect().width();
                // The padding is part of the content, so the last line stays clear
                // of the edge when the bar is at the end.
                ui.expand_to_include_rect(Rect::from_min_size(
                    origin,
                    vec2(width, lines.len() as f32 * row + 2.0 * LOG_PADDING),
                ));
                let first = (((viewport.min.y - LOG_PADDING) / row).floor().max(0.0) as usize)
                    .min(lines.len());
                let last = (((viewport.max.y - LOG_PADDING) / row).ceil().max(0.0) as usize)
                    .min(lines.len());
                for (offset, line) in lines[first..last.max(first)].iter().enumerate() {
                    let at = Rect::from_min_size(
                        pos2(
                            origin.x,
                            origin.y + LOG_PADDING + (first + offset) as f32 * row,
                        ),
                        vec2(width, row),
                    );
                    paint_line(
                        ui,
                        frame.look,
                        &font,
                        line,
                        at.translate(vec2(0.0, lift)),
                        pane_end,
                        first + offset,
                    );
                }
            });
        // The bar moves to the end after the rows are laid out, when a line
        // was added or the pointer scrolled, so the rows of this pass are
        // those of the old place. A second pass draws the right ones.
        if (scrolled.state.clamped_offset().y - painted_from).abs() > 0.5 {
            ui.ctx().request_discard("the log follows its end");
        }
    });
}

/// How far below the middle of its row the text of `font` is to be drawn so
/// that its digits are in the middle. A font with a line gap (Consolas has
/// one) has its glyphs in the upper part of the height that egui centres, and
/// the mock, drawn by a browser, centres the glyphs.
fn digit_lift(painter: &Painter, font: &FontId) -> f32 {
    let galley = painter.layout_no_wrap("0".to_owned(), font.clone(), Color32::WHITE);
    let Some(glyph) = galley.rows.first().and_then(|row| row.glyphs.first()) else {
        return 0.0;
    };
    let ink_middle = glyph.pos.y + glyph.uv_rect.offset.y + glyph.uv_rect.size.y / 2.0;
    galley.size().y / 2.0 - ink_middle
}

/// One line: the time, the level in a box of five characters, the message.
fn paint_line(
    ui: &Ui,
    look: &crate::gui::style::Look,
    font: &FontId,
    line: &LogEntry,
    at: Rect,
    pane_end: f32,
    index: usize,
) {
    let p = look.palette;
    let painter = ui.painter();
    let (level, colour) = match line.level {
        LogLevel::Info => ("INFO", p.log_info),
        LogLevel::Warn => ("WARN", p.log_warn),
        LogLevel::Error => ("ERROR", p.log_error),
    };
    let colour = colour.to_color32();

    let time = line
        .timestamp
        .with_timezone(&chrono::Local)
        .format("%H:%M:%S")
        .to_string();
    let galley = painter.layout_no_wrap(time, font.clone(), p.muted.to_color32());
    let time_width = galley.size().x;
    let mut x = at.left() + look.sizes.pane_padding;
    parts::paint_text(
        painter,
        galley,
        Rect::from_min_max(pos2(x, at.top()), at.right_bottom()),
        Align::Min,
    );
    x += time_width + SPACE_4;

    // `ch` of the CSS is the width of a zero.
    let ch = painter
        .layout_no_wrap("0".to_owned(), font.clone(), colour)
        .size()
        .x;
    let galley = painter.layout_no_wrap(level.to_owned(), font.clone(), colour);
    parts::paint_text(
        painter,
        galley,
        Rect::from_min_max(pos2(x, at.top()), at.right_bottom()),
        Align::Min,
    );
    x += 5.0 * ch + SPACE_4;

    // A message of several lines is one line here.
    let message = line.message.replace(['\r', '\n'], " ");
    let area = Rect::from_min_max(
        pos2(x, at.top()),
        pos2(pane_end.min(at.right()), at.bottom()),
    );
    parts::tipped_text(
        ui,
        Id::unique(("logline", index)),
        &message,
        font.clone(),
        colour,
        area,
        Align::Min,
    );
}
