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

    // The scrolled area is a whole number of rows high, so that no line is cut
    // at either end when the bar is at the end. A log that fills it hangs from
    // the bottom of the pane, and the rest of the height, less than a row, is
    // above it: the lines keep their place while the pane is resized, and only
    // the one that appears at the top comes and goes. A shorter log starts under
    // the title.
    let room = (body.height() - 2.0 * LOG_PADDING).max(0.0);
    let height = if room >= row {
        (room / row).floor() * row
    } else {
        room
    };
    let top = if lines.len() as f32 * row > height {
        body.bottom() - LOG_PADDING - height
    } else {
        body.top() + LOG_PADDING
    };
    let view = Rect::from_min_size(pos2(body.left(), top), vec2(body.width(), height));

    // The place of the bar and the height of the area, from the last frame.
    let memory = Id::unique(("logview", task.id));
    let before: Option<(f32, f32, bool)> = ui.data(|data| data.get_temp(memory));
    ui.scope_builder(UiBuilder::new().max_rect(view), |ui| {
        // The state of the bar is kept for each task, and a bar that has not
        // been touched sticks to the end. So the log of a task that comes
        // into focus starts at its end, and one that the user scrolled up
        // keeps its place while lines are added.
        let mut area = ScrollArea::vertical()
            .id_salt(("logscroll", task.id))
            .auto_shrink(false)
            .stick_to_bottom(true);
        // The area hangs from the bottom, so its top moves when its height
        // changes. A bar that is not at the end keeps the line at the bottom
        // where it is, and so keeps every line where it is.
        if let Some((was, offset, at_end)) = before
            && !at_end
            && (height - was).abs() > 0.5
        {
            area = area.vertical_scroll_offset((offset - (height - was)).max(0.0));
        }
        let mut painted_from = 0.0;
        let scrolled = area.show_viewport(ui, |ui, viewport| {
            painted_from = viewport.min.y;
            let origin = ui.max_rect().min;
            let width = ui.max_rect().width();
            ui.expand_to_include_rect(Rect::from_min_size(
                origin,
                vec2(width, lines.len() as f32 * row),
            ));
            let first = ((viewport.min.y / row).floor().max(0.0) as usize).min(lines.len());
            let last = ((viewport.max.y / row).ceil().max(0.0) as usize).min(lines.len());
            for (offset, line) in lines[first..last.max(first)].iter().enumerate() {
                let at = Rect::from_min_size(
                    pos2(origin.x, origin.y + (first + offset) as f32 * row),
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
        let offset = scrolled.state.clamped_offset().y;
        if (offset - painted_from).abs() > 0.5 {
            ui.ctx().request_discard("the log follows its end");
        }
        let at_end = offset >= lines.len() as f32 * row - height - 0.5;
        ui.data_mut(|data| data.insert_temp(memory, (height, offset, at_end)));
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
