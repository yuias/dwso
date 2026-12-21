//! The folder tree: one row for each folder, then History. It also tells which
//! folder a drop at a place goes to.

use super::menu::Menu;
use super::{Frame, Output};
use crate::gui::icons::Icon;
use crate::gui::parts;
use crate::gui::style::tokens::{ICON_SIZE, SELECTION_BAR};
use crate::ui::intent::Intent;
use crate::ui::queue_view::QueueView;
use egui::{Align, Id, Pos2, Rect, Role, ScrollArea, Sense, Ui, UiBuilder, WidgetInfo, pos2, vec2};
use std::path::Path;

/// The id of a folder's row. It follows the folder, not its place, so a
/// folder that comes or goes does not move the state of the others.
fn folder_row_id(folder: &str) -> Id {
    Id::unique(("folderrow", folder))
}

fn history_row_id() -> Id {
    Id::unique("historyrow")
}

/// The folder of the row that shows `pos`, if one does. History is no row
/// of a folder, and a row that is scrolled out of the tree is none.
pub fn row_at(pos: Pos2, rows: &[(Rect, String)]) -> Option<&str> {
    rows.iter()
        .find(|(rect, _)| rect.contains(pos))
        .map(|(_, folder)| folder.as_str())
}

/// The folder that a drop at `pos` goes to: the folder whose row is there, else
/// `selected`, which is also what a pointer over History or over the list
/// means. `rows` are the visible rows of the last frame, so a tree that was
/// scrolled gives the row that is seen there now.
pub fn drop_folder(pos: Pos2, rows: &[(Rect, String)], selected: &str) -> String {
    row_at(pos, rows).unwrap_or(selected).to_string()
}

/// Draws the tree in `rect` and handles clicks on its rows.
pub fn show(ui: &mut Ui, rect: Rect, frame: &mut Frame<'_>) {
    let look = frame.look;
    let sizes = &look.sizes;
    let t = &*frame.snapshot.translator;
    ui.painter()
        .rect_filled(rect, 0.0, look.palette.surface.to_color32());

    let title = Rect::from_min_size(rect.min, vec2(rect.width(), sizes.header_height));
    parts::pane_title(
        ui.painter(),
        title,
        look,
        parts::strong_font(ui),
        &t.t("gui-folders"),
    );

    let rows = Rect::from_min_max(title.left_bottom(), rect.max);
    frame.state.folder_rows.clear();
    ui.scope_builder(UiBuilder::new().max_rect(rows), |ui| {
        ScrollArea::vertical()
            .id_salt("tree")
            .auto_shrink(false)
            .show_viewport(ui, |ui, _| {
                let origin = ui.max_rect().min;
                let width = ui.max_rect().width();
                let count = frame.snapshot.folders.len() + 1;
                ui.expand_to_include_rect(Rect::from_min_size(
                    origin,
                    vec2(width, count as f32 * sizes.row_height),
                ));
                let mut place = 0.0;
                let mut next = || {
                    let rect = Rect::from_min_size(
                        origin + vec2(0.0, place),
                        vec2(width, sizes.row_height),
                    );
                    place += sizes.row_height;
                    rect
                };

                for folder in &frame.snapshot.folders {
                    let selected =
                        matches!(&frame.state.view, QueueView::Folder(id) if id == &folder.id);
                    let place = next();
                    // The part of the row that the tree shows; a row that is
                    // scrolled away is no drop target.
                    let shown = place.intersect(rows);
                    if shown.is_positive() {
                        frame.state.folder_rows.push((shown, folder.id.clone()));
                    }
                    let dropping = frame
                        .state
                        .drag
                        .as_ref()
                        .is_some_and(|drag| drag.on_row && drag.folder == folder.id);
                    let (clicked, context) = row(
                        ui,
                        place,
                        frame,
                        &Row {
                            dropping,
                            id: folder_row_id(&folder.id),
                            icon: Icon::Folder,
                            name: &folder.name,
                            count: folder.rows.len(),
                            selected,
                            tooltip: Some(&folder.save_path),
                        },
                    );
                    // The menu acts on this folder; the click does not select it.
                    if let Some(at) = context {
                        frame.state.menu = Some(Menu::folder(at, &folder.id));
                    }
                    if clicked && !selected {
                        frame.state.show(QueueView::Folder(folder.id.clone()));
                        frame
                            .out
                            .push(Output::Intent(Intent::SelectFolder(folder.id.clone())));
                    }
                }

                let selected = frame.state.view == QueueView::History;
                let (clicked, context) = row(
                    ui,
                    next(),
                    frame,
                    &Row {
                        id: history_row_id(),
                        icon: Icon::History,
                        name: &t.t("gui-history"),
                        count: frame.snapshot.history.len(),
                        dropping: false,
                        selected,
                        tooltip: None,
                    },
                );
                if let Some(at) = context {
                    frame.state.menu = Some(Menu::history(at));
                }
                if clicked && !selected {
                    frame.state.show(QueueView::History);
                }
            });
    });
}

struct Row<'a> {
    id: Id,
    icon: Icon,
    name: &'a str,
    count: usize,
    selected: bool,
    /// A drag from another program is over the row, which is where it drops.
    dropping: bool,
    tooltip: Option<&'a Path>,
}

/// Draws one row and tells whether it was clicked, and where it was
/// right-clicked. The row takes no keyboard focus: the keys of the tree are
/// the window's, not egui's.
fn row(ui: &mut Ui, rect: Rect, frame: &Frame<'_>, row: &Row<'_>) -> (bool, Option<Pos2>) {
    let look = frame.look;
    let p = look.palette;
    let response = ui.interact(rect, row.id, Sense::CLICK);
    response.widget_info(|| WidgetInfo::selected(Role::TreeItem, true, row.selected, row.name));
    let painter = ui.painter_at(rect);
    if row.dropping {
        // An opaque fill, so that the text keeps its contrast; the edge bar
        // of a selected row stays.
        painter.rect_filled(rect, 0.0, p.drop_target.to_color32());
        if row.selected {
            let bar = Rect::from_min_size(rect.min, vec2(SELECTION_BAR, rect.height()));
            painter.rect_filled(bar, 0.0, p.accent.to_color32());
        }
    } else {
        parts::row_background(&painter, rect, look, row.selected, &response);
    }

    let font = parts::body_font(ui);
    let icon_colour = if row.selected { p.text } else { p.muted };
    let sizes = &look.sizes;
    let icon_at = rect.left() + sizes.pane_padding + ICON_SIZE / 2.0;
    crate::gui::icons::paint(
        &painter,
        row.icon,
        parts::icon_rect(pos2(icon_at, rect.center().y)),
        icon_colour.to_color32(),
    );

    // The count at the end, then the name in what is left.
    let count = painter.layout_no_wrap(row.count.to_string(), font.clone(), p.muted.to_color32());
    let name_left = rect.left() + sizes.pane_padding + ICON_SIZE + sizes.cell_gap;
    let count_left = rect.right() - sizes.pane_padding - count.size().x;
    parts::paint_text(
        &painter,
        count,
        Rect::from_min_max(
            pos2(name_left, rect.top()),
            pos2(rect.right() - sizes.pane_padding, rect.bottom()),
        ),
        Align::Max,
    );
    let name = parts::elided(
        &painter,
        row.name,
        font,
        p.text.to_color32(),
        count_left - sizes.cell_gap - name_left,
    );
    parts::paint_text(
        &painter,
        name,
        Rect::from_min_max(pos2(name_left, rect.top()), pos2(count_left, rect.bottom())),
        Align::Min,
    );

    if row.dropping {
        parts::drop_outline(&painter, rect, look);
    }
    let clicked = response.clicked();
    let context = response
        .secondary_clicked()
        .then(|| response.interact_pointer_pos())
        .flatten();
    if let Some(path) = row.tooltip {
        response.on_hover_ui(|ui| {
            ui.label(path.display().to_string());
        });
    }
    (clicked, context)
}
