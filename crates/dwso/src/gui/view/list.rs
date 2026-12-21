//! The download list: a header with the columns of the mock, then one row for
//! each download of the shown folder or of History. The rows are laid out by
//! hand and only the visible ones are drawn, so a list of thousands costs no
//! more than one that fits the window.

use super::Frame;
use super::menu::Menu;
use crate::download::task::format_duration;
use crate::gui::icons;
use crate::gui::parts;
use crate::gui::style::Look;
use crate::gui::style::tokens::{
    FOCUS_RING, HAIRLINE, ICON_SIZE, PERCENT_WIDTH, PROGRESS_HEIGHT, SPACE_2, SPACE_3, SPACE_6,
    SPLITTER_SIZE, Sizes,
};
use crate::ui::queue_view::QueueView;
use crate::ui::snapshot::Row;
use crate::util::format::{format_size, format_speed};
use egui::{
    Align, CursorIcon, FontId, Id, Painter, Rect, Role, ScrollArea, Sense, Ui, UiBuilder,
    WidgetInfo, pos2, vec2,
};
use uuid::Uuid;

/// The name column keeps this much, and the list scrolls sideways where the
/// others do not leave it more.
pub const NAME_MIN_WIDTH: f32 = 160.0;

/// No other column is dragged narrower than this, the narrowest column of the
/// compact density, so a width that an earlier version saved is still in range.
pub const COLUMN_MIN_WIDTH: f32 = 56.0;

/// A cell without a value.
pub(super) const DASH: &str = "\u{2013}";

/// The ids of the header texts, in the order of the columns.
const LABELS: [&str; 8] = [
    "gui-column-name",
    "gui-column-size",
    "gui-column-downloaded",
    "gui-column-progress",
    "gui-column-elapsed",
    "gui-column-remaining",
    "gui-column-speed",
    "gui-column-retries",
];

/// Numbers end at the right edge of their column; the texts begin at the left.
const ALIGNS: [Align; 8] = [
    Align::Min,
    Align::Max,
    Align::Max,
    Align::Min,
    Align::Max,
    Align::Max,
    Align::Max,
    Align::Max,
];

/// The widths of the columns. The name takes what the others leave, until
/// the user drags its edge; a column that was not dragged has the width that the
/// density gives, so a change of density changes it too.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Columns {
    pub name: Option<f32>,
    /// Size, Downloaded, Progress, Elapsed, Remaining, Speed and Retries; `None`
    /// is the width of the density.
    pub widths: [Option<f32>; 7],
}

impl Columns {
    /// The width of each column, the name first, for a list that is
    /// `available` wide. Their sum is more than `available` only where the
    /// list scrolls sideways.
    pub fn layout(&self, available: f32, sizes: &Sizes) -> [f32; 8] {
        let mut all = [0.0; 8];
        for (slot, (dragged, default)) in all[1..]
            .iter_mut()
            .zip(self.widths.iter().zip(sizes.columns()))
        {
            *slot = dragged.unwrap_or(default).max(COLUMN_MIN_WIDTH);
        }
        let others: f32 = all[1..].iter().sum();
        all[0] = self.name.unwrap_or(available - others).max(NAME_MIN_WIDTH);
        all
    }

    /// Drags the right edge of `column` by `by`.
    fn drag(&mut self, column: usize, current: f32, by: f32) {
        if column == 0 {
            self.name = Some((current + by).max(NAME_MIN_WIDTH));
        } else {
            self.widths[column - 1] = Some((current + by).max(COLUMN_MIN_WIDTH));
        }
    }
}

/// The id of a row follows the download, not its place, so a row that comes or
/// goes does not move the state of the others.
pub fn row_id(row: Uuid) -> Id {
    Id::unique(("listrow", row))
}

/// The whole percent of a download, rounded down so that 100 appears only
/// when it is complete. `None` where the size is not known.
pub fn percent(row: &Row) -> Option<u64> {
    percent_of(row.downloaded, row.size)
}

/// [`percent`] for a download that is not a row, such as the focused task.
pub fn percent_of(downloaded: u64, size: Option<u64>) -> Option<u64> {
    let size = u128::from(size.filter(|size| *size > 0)?);
    Some((u128::from(downloaded).min(size) * 100 / size) as u64)
}

/// What a row shows in each column after the name, as the mock writes them.
pub fn cells(row: &Row) -> [String; 6] {
    let dash = || DASH.to_string();
    [
        row.size.map_or_else(dash, format_size),
        format_size(row.downloaded),
        percent(row).map_or_else(dash, |percent| format!("{percent}%")),
        row.elapsed.map_or_else(dash, format_duration),
        row.remaining.map_or_else(dash, format_duration),
        row.speed.map_or_else(dash, format_speed),
    ]
}

/// What the name cell of a row painted, for a tooltip.
struct NameCell {
    rect: Rect,
    elided: bool,
}

/// The left edge of each column and the right edge of the last.
fn edges(origin: f32, widths: &[f32; 8]) -> [f32; 9] {
    let mut edges = [origin; 9];
    for (i, width) in widths.iter().enumerate() {
        edges[i + 1] = edges[i] + width;
    }
    edges
}

/// Draws the list in `rect` and handles clicks on its rows and drags of the
/// edges of its columns.
pub fn show(ui: &mut Ui, rect: Rect, frame: &mut Frame<'_>) {
    let (snapshot, look) = (frame.snapshot, frame.look);
    let (p, sizes) = (look.palette, &look.sizes);
    let t = &*snapshot.translator;
    let shown = frame.state.shown_rows(snapshot);
    let rows = &*shown;
    ui.painter().rect_filled(rect, 0.0, p.field.to_color32());

    // Each view keeps where it was scrolled to.
    let scroll_id = match &frame.state.view {
        QueueView::Folder(id) => Id::unique(("listscroll", id.as_str())),
        QueueView::History => Id::unique("listscroll"),
    };
    let font = parts::body_font(ui);
    ui.scope_builder(UiBuilder::new().max_rect(rect), |ui| {
        ScrollArea::both()
            .id_salt(scroll_id)
            .auto_shrink(false)
            .show_viewport(ui, |ui, viewport| {
                let origin = ui.max_rect().min;
                let header = Rect::from_min_size(
                    pos2(origin.x, origin.y + viewport.min.y),
                    vec2(0.0, sizes.header_height),
                );

                // The edges first: a drag changes the widths that the rows use.
                let mut widths = frame.state.columns.layout(viewport.width(), sizes);
                let mut states = [EdgeState::Idle; 7];
                let mut x = origin.x;
                for column in 0..7 {
                    x += widths[column];
                    let edge = Rect::from_center_size(
                        pos2(x, header.center().y),
                        vec2(SPLITTER_SIZE, header.height()),
                    );
                    let response =
                        ui.interact(edge, Id::unique(("columnedge", column)), Sense::DRAG);
                    response.widget_info(|| {
                        WidgetInfo::labeled(Role::Splitter, true, t.t(LABELS[column]))
                    });
                    if response.dragged() {
                        states[column] = EdgeState::Grabbed;
                    } else if response.hovered() {
                        states[column] = EdgeState::Hovered;
                    }
                    if states[column] != EdgeState::Idle {
                        ui.ctx().set_cursor_icon(CursorIcon::ResizeColumn);
                    }
                    if response.dragged() {
                        frame
                            .state
                            .columns
                            .drag(column, widths[column], response.drag_delta().x);
                        widths = frame.state.columns.layout(viewport.width(), sizes);
                        x = origin.x + widths[..=column].iter().sum::<f32>();
                    }
                }
                let edges = edges(origin.x, &widths);
                let total = edges[8] - origin.x;
                let header = Rect::from_min_size(header.min, vec2(total, sizes.header_height));
                ui.expand_to_include_rect(Rect::from_min_size(
                    origin,
                    vec2(
                        total,
                        sizes.header_height + rows.len() as f32 * sizes.row_height,
                    ),
                ));

                // The rows under the header are not drawn again, and what is
                // visible of a row that is partly under it takes the clicks.
                let body_top = header.bottom();
                let first = (viewport.min.y / sizes.row_height).floor().max(0.0) as usize;
                let last = (((viewport.max.y - sizes.header_height) / sizes.row_height)
                    .ceil()
                    .max(0.0) as usize)
                    .min(rows.len());
                let first = first.min(last);
                for (offset, row) in rows[first..last].iter().enumerate() {
                    let index = first + offset;
                    let row_rect = Rect::from_min_size(
                        pos2(
                            origin.x,
                            origin.y + sizes.header_height + index as f32 * sizes.row_height,
                        ),
                        vec2(total, sizes.row_height),
                    );
                    let hit = Rect::from_min_max(
                        pos2(row_rect.left(), row_rect.top().max(body_top)),
                        row_rect.max,
                    );
                    // No keyboard focus: the keys of the list are the window's.
                    let response = ui.interact(hit, row_id(row.id), Sense::CLICK);
                    let selection = &mut frame.state.selection;
                    if response.clicked() || response.secondary_clicked() {
                        let modifiers = ui.input(|input| input.modifiers);
                        if response.secondary_clicked() {
                            selection.right_click(rows, row.id);
                            if let Some(at) = response.interact_pointer_pos() {
                                frame.state.menu = Some(Menu::row(at, row.id));
                            }
                        } else if modifiers.shift {
                            selection.extend_to(rows, row.id);
                        } else if modifiers.command {
                            selection.toggle(rows, row.id);
                        } else {
                            selection.click(rows, row.id);
                        }
                    }
                    let selected = selection.contains(row.id);
                    // The focus ring tells which of several selected rows has
                    // the focus, and where it is when nothing is selected.
                    // An open dialog has the keyboard, so the list shows no ring.
                    let ringed = selection.focus() == Some(row.id)
                        && (selection.len() > 1 || !selected)
                        && frame.state.dialog.is_none();
                    response.widget_info(|| {
                        WidgetInfo::selected(Role::ListBoxOption, true, selected, &row.name)
                    });

                    let painter = ui.painter();
                    parts::row_background(painter, row_rect, look, selected, &response);
                    let name = paint_row(painter, look, &font, row, row_rect, &edges, selected);
                    if ringed {
                        parts::focus_ring(painter, row_rect, look);
                    }
                    if name.elided
                        && let Some(pointer) = response.hover_pos()
                        && name.rect.contains(pointer)
                    {
                        response.on_hover_text(&row.name);
                    }
                }

                // A key moved the focus: bring its row into view. Rows scroll
                // under the header, so the room above the row counts as well.
                frame.state.page_rows = (((viewport.height() - sizes.header_height)
                    / sizes.row_height)
                    .floor()
                    .max(1.0)) as usize;
                if std::mem::take(&mut frame.state.reveal_focus)
                    && let Some(focus) = frame.state.selection.focus()
                    && let Some(index) = rows.iter().position(|row| row.id == focus)
                {
                    let top = origin.y + sizes.header_height + index as f32 * sizes.row_height;
                    let at = pos2(origin.x + viewport.min.x, top - sizes.header_height);
                    ui.scroll_to_rect(
                        Rect::from_min_max(at, pos2(at.x + 1.0, top + sizes.row_height)),
                        None,
                    );
                }

                paint_header(ui.painter(), look, &font, t, header, &edges, states);
            });
    });

    // An empty folder says what to do; an empty History says nothing.
    if rows.is_empty() && matches!(frame.state.view, QueueView::Folder(_)) {
        let below = Rect::from_min_max(
            pos2(rect.left(), rect.top() + sizes.header_height),
            rect.max,
        );
        let painter = ui.painter_at(below);
        let galley = painter.layout(
            t.t("gui-list-empty"),
            font,
            p.muted.to_color32(),
            (below.width() - 2.0 * SPACE_6).max(0.0),
        );
        let at = Rect::from_center_size(below.center(), galley.size());
        painter.galley(at.min, galley, p.muted.to_color32());
    }
}

/// Draws the cells of a row and tells where the name is.
fn paint_row(
    painter: &Painter,
    look: &Look,
    font: &FontId,
    row: &Row,
    rect: Rect,
    edges: &[f32; 9],
    selected: bool,
) -> NameCell {
    let (p, sizes) = (look.palette, &look.sizes);
    let status = row.shown_status();
    // The name has the padding of the pane on both sides, the others that of a cell.
    let cell = |column: usize| {
        let padding = if column == 0 {
            sizes.pane_padding
        } else {
            sizes.cell_padding
        };
        Rect::from_min_max(
            pos2(edges[column] + padding, rect.top()),
            pos2(edges[column + 1] - padding, rect.bottom()),
        )
    };

    // Name: the status icon, then the name in what is left.
    let name_area = cell(0);
    icons::paint(
        painter,
        parts::status_icon(status),
        parts::icon_rect(pos2(name_area.left() + ICON_SIZE / 2.0, rect.center().y)),
        parts::status_colour(look, status).to_color32(),
    );
    let text_area = Rect::from_min_max(
        pos2(name_area.left() + ICON_SIZE + sizes.cell_gap, rect.top()),
        pos2(name_area.right(), rect.bottom()),
    );
    let name = parts::elided(
        painter,
        &row.name,
        font.clone(),
        p.text.to_color32(),
        text_area.width(),
    );
    let elided = name.elided;
    let rect_of_name = parts::paint_text(painter, name, text_area, Align::Min);

    // The numbers are muted, and as bright as the name on a selected row.
    let number = if selected { p.text } else { p.muted }.to_color32();
    let [size, downloaded, percent_text, elapsed, remaining, speed] = cells(row);
    let numbers = [
        (1, size),
        (2, downloaded),
        (4, elapsed),
        (5, remaining),
        (6, speed),
        (7, row.retries.to_string()),
    ];
    for (column, text) in numbers {
        let area = cell(column);
        let galley = parts::elided(painter, &text, font.clone(), number, area.width());
        parts::paint_text(painter, galley, area, Align::Max);
    }

    // Progress: the bar, then the percentage in a box of five digits.
    let area = cell(3);
    let percent_box = Rect::from_min_max(
        pos2((area.right() - PERCENT_WIDTH).max(area.left()), rect.top()),
        pos2(area.right(), rect.bottom()),
    );
    let galley = painter.layout_no_wrap(percent_text, font.clone(), p.text.to_color32());
    parts::paint_text(painter, galley, percent_box, Align::Max);
    let bar = Rect::from_min_max(
        pos2(area.left(), rect.center().y - PROGRESS_HEIGHT / 2.0),
        pos2(
            (percent_box.left() - SPACE_3).max(area.left()),
            rect.center().y + PROGRESS_HEIGHT / 2.0,
        ),
    );
    // The exact share, so that a bar is full only when the file is.
    let share = row
        .size
        .filter(|size| *size > 0)
        .map(|size| (row.downloaded.min(size) as f64 / size as f64) as f32);
    parts::progress_bar(painter, bar, look, share, selected);

    NameCell {
        rect: rect_of_name,
        elided,
    }
}

/// What the pointer does to the edge after a column.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum EdgeState {
    Idle,
    Hovered,
    Grabbed,
}

/// The header, over the rows that scrolled under it. `states` are those of the
/// edges after the columns 0 to 6.
fn paint_header(
    painter: &Painter,
    look: &Look,
    font: &FontId,
    t: &crate::util::i18n::Translator,
    header: Rect,
    edges: &[f32; 9],
    states: [EdgeState; 7],
) {
    let (p, sizes) = (look.palette, &look.sizes);
    painter.rect_filled(header, 0.0, p.surface.to_color32());
    for column in 0..8 {
        // The first header starts at the left edge of the pane.
        let left = if column == 0 {
            sizes.pane_padding
        } else {
            sizes.cell_padding
        };
        let area = Rect::from_min_max(
            pos2(edges[column] + left, header.top()),
            pos2(edges[column + 1] - sizes.cell_padding, header.bottom()),
        );
        let galley = parts::elided(
            painter,
            &t.t(LABELS[column]),
            font.clone(),
            p.muted.to_color32(),
            area.width(),
        );
        parts::paint_text(painter, galley, area, ALIGNS[column]);
    }
    let line = Rect::from_min_max(pos2(header.left(), header.bottom() - HAIRLINE), header.max);
    painter.rect_filled(line, 0.0, p.line.to_color32());

    // The edge between two headers is a short line; it grows to the full
    // height under the pointer and while it is dragged.
    for column in 0..7 {
        let x = edges[column + 1];
        let (width, inset, colour) = match states[column] {
            EdgeState::Grabbed => (FOCUS_RING, 0.0, p.accent),
            EdgeState::Hovered => (FOCUS_RING, 0.0, p.scrollbar),
            EdgeState::Idle => (HAIRLINE, SPACE_2, p.border),
        };
        let edge = Rect::from_min_max(
            pos2(x - width / 2.0, header.top() + inset),
            pos2(x + width / 2.0, header.bottom() - inset),
        );
        painter.rect_filled(edge, 0.0, colour.to_color32());
    }
}
