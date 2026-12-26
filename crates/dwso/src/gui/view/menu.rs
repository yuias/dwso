//! The menus: the five of the menu bar and the three that open at a right
//! click. They are drawn by dwso on egui areas, not by Windows, and built from
//! the same commands as the toolbar and the keys, so an item is disabled by
//! the rule that disables its button and prints the key that runs it.
//!
//! One menu is open at most. Its state is `ViewState::menu`; a frame draws it
//! after the window, over a layer that takes the clicks beside it.

use super::{Frame, Output, ViewState, layout, title};
use crate::gui::command::{self, CHANGE_FOLDER_LABEL, UiCommand};
use crate::gui::icons::{self, Icon};
use crate::gui::keys::{self, Shortcut};
use crate::gui::parts;
use crate::gui::style::Look;
use crate::gui::style::tokens::{HAIRLINE, ICON_SIZE, RADIUS_LG, RADIUS_MD, Sizes};
use crate::ui::queue_view::QueueView;
use crate::ui::snapshot::{Row, Snapshot};
use egui::{
    Align, Area, Context, CornerRadius, Id, Key, Modifiers, Order, Pos2, Rect, Role, Sense, Stroke,
    StrokeKind, TextStyle, Ui, WidgetInfo, pos2, vec2,
};
use uuid::Uuid;

/// The items of the menu bar, in order.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Bar {
    File,
    Edit,
    View,
    Run,
    Help,
}

impl Bar {
    pub const ALL: [Bar; 5] = [Bar::File, Bar::Edit, Bar::View, Bar::Run, Bar::Help];

    fn label_id(self) -> &'static str {
        match self {
            Bar::File => "gui-menu-file",
            Bar::Edit => "gui-menu-edit",
            Bar::View => "gui-menu-view",
            Bar::Run => "gui-menu-run",
            Bar::Help => "gui-menu-help",
        }
    }

    fn index(self) -> usize {
        Self::ALL.iter().position(|bar| *bar == self).unwrap_or(0)
    }

    fn entries(self) -> &'static [Entry] {
        match self {
            Bar::File => FILE,
            Bar::Edit => EDIT,
            Bar::View => VIEW,
            Bar::Run => RUN,
            Bar::Help => HELP,
        }
    }
}

/// Which menu is open. A context menu holds what was right-clicked, so it
/// acts on that and not on whatever is under the pointer later.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Kind {
    Bar(Bar),
    /// A row of the list.
    Row(Uuid),
    /// A folder of the tree, which the click did not select.
    Folder(String),
    History,
}

#[derive(Debug, Clone, Copy)]
enum Entry {
    Command(UiCommand),
    /// The submenu with the folders to move the selected downloads to.
    ChangeFolder,
    Separator,
}

use Entry::{ChangeFolder as Change, Command as C, Separator as Sep};

const FILE: &[Entry] = &[
    C(UiCommand::AddDialog),
    C(UiCommand::Paste),
    C(UiCommand::NewFolder),
    Sep,
    C(UiCommand::OpenSettings),
    Sep,
    C(UiCommand::Quit),
];
const EDIT: &[Entry] = &[
    C(UiCommand::Undo),
    Sep,
    C(UiCommand::Edit),
    C(UiCommand::CopyUrl),
    C(UiCommand::OpenFolder),
    Change,
    C(UiCommand::Delete),
    Sep,
    C(UiCommand::MoveUp),
    C(UiCommand::MoveDown),
    C(UiCommand::MoveTop),
    C(UiCommand::MoveBottom),
    Sep,
    C(UiCommand::SelectAll),
    C(UiCommand::ClearSelection),
];
const VIEW: &[Entry] = &[C(UiCommand::ToggleDetails), C(UiCommand::ToggleLog)];
const RUN: &[Entry] = &[
    C(UiCommand::Toggle),
    C(UiCommand::Retry),
    Sep,
    C(UiCommand::ResumeAll),
    C(UiCommand::PauseAll),
];
const HELP: &[Entry] = &[C(UiCommand::Shortcuts), C(UiCommand::About)];
const ROW: &[Entry] = &[
    C(UiCommand::Toggle),
    C(UiCommand::Retry),
    Sep,
    C(UiCommand::Edit),
    Change,
    C(UiCommand::CopyUrl),
    C(UiCommand::OpenFolder),
    Sep,
    C(UiCommand::Delete),
];
const FOLDER: &[Entry] = &[
    C(UiCommand::StartFolder),
    C(UiCommand::StopFolder),
    Sep,
    C(UiCommand::NewFolder),
    Sep,
    C(UiCommand::DeleteFolderTasks),
];
const HISTORY: &[Entry] = &[C(UiCommand::ClearHistory)];

#[derive(Debug, Clone)]
pub struct Menu {
    pub kind: Kind,
    /// Where a context menu opened.
    at: Pos2,
    /// The item that a key would run, as an index into the entries.
    highlight: Option<usize>,
    /// The folders of "Change folder" are shown, and the one under the keys.
    sub_open: bool,
    sub_highlight: Option<usize>,
    /// The highlight comes from a key, so it shows a ring.
    keyboard: bool,
}

impl Menu {
    fn new(kind: Kind, at: Pos2) -> Self {
        Self {
            kind,
            at,
            highlight: None,
            sub_open: false,
            sub_highlight: None,
            keyboard: false,
        }
    }

    pub fn bar(bar: Bar) -> Self {
        Self::new(Kind::Bar(bar), Pos2::ZERO)
    }

    pub fn row(at: Pos2, row: Uuid) -> Self {
        Self::new(Kind::Row(row), at)
    }

    pub fn folder(at: Pos2, folder: &str) -> Self {
        Self::new(Kind::Folder(folder.to_string()), at)
    }

    pub fn history(at: Pos2) -> Self {
        Self::new(Kind::History, at)
    }

    /// The same menu with "Change folder" open and its item highlighted.
    pub fn with_submenu(mut self) -> Self {
        self.sub_open = true;
        self.highlight = self
            .entries()
            .iter()
            .position(|entry| matches!(entry, Entry::ChangeFolder));
        self
    }

    fn entries(&self) -> &'static [Entry] {
        match &self.kind {
            Kind::Bar(bar) => bar.entries(),
            Kind::Row(_) => ROW,
            Kind::Folder(_) => FOLDER,
            Kind::History => HISTORY,
        }
    }

    /// The items of the View menu carry a check mark slot; no other menu does.
    fn has_marks(&self) -> bool {
        matches!(self.kind, Kind::Bar(Bar::View))
    }
}

/// What one item is at this moment.
struct Item {
    entry: Entry,
    enabled: bool,
}

/// Whether what the menu was opened for is still there. A menu whose row or
/// folder is gone stays, so that the click that was aimed at it hits the
/// menu and not the list below, but nothing in it runs.
fn alive(menu: &Menu, snapshot: &Snapshot, shown: &[Row]) -> bool {
    match &menu.kind {
        Kind::Row(id) => shown.iter().any(|row| row.id == *id),
        Kind::Folder(id) => snapshot.folders.iter().any(|f| &f.id == id),
        Kind::Bar(_) | Kind::History => true,
    }
}

fn items(menu: &Menu, state: &ViewState, snapshot: &Snapshot, shown: &[Row]) -> Vec<Item> {
    let alive = alive(menu, snapshot, shown);
    let selection = &state.selection;
    menu.entries()
        .iter()
        .map(|entry| {
            let enabled = alive
                && match (entry, &menu.kind) {
                    (Entry::Separator, _) => false,
                    (Entry::Command(cmd), Kind::Folder(folder)) => {
                        command::folder_enabled(*cmd, snapshot, folder)
                    }
                    // The two panes are always there to show or hide.
                    (Entry::Command(cmd), _) => {
                        command::enabled_for(*cmd, snapshot, shown, selection)
                    }
                    (Entry::ChangeFolder, _) => {
                        command::change_folder_enabled(snapshot, shown, selection)
                    }
                };
            Item {
                entry: *entry,
                enabled,
            }
        })
        .collect()
}

/// One line of a panel as it is drawn.
struct Line {
    label: String,
    key: String,
    /// `Some` where the line has a slot for a check mark, checked or not.
    mark: Option<bool>,
    enabled: bool,
    separator: bool,
    submenu: bool,
    role: Role,
}

fn separator() -> Line {
    Line {
        label: String::new(),
        key: String::new(),
        mark: None,
        enabled: false,
        separator: true,
        submenu: false,
        role: Role::Unknown,
    }
}

fn lines(menu: &Menu, items: &[Item], frame: &Frame<'_>) -> Vec<Line> {
    let t = &*frame.snapshot.translator;
    let marks = menu.has_marks();
    items
        .iter()
        .map(|item| match item.entry {
            Entry::Separator => separator(),
            Entry::ChangeFolder => Line {
                label: t.t(CHANGE_FOLDER_LABEL),
                key: String::new(),
                mark: None,
                enabled: item.enabled,
                separator: false,
                submenu: true,
                role: Role::MenuItem,
            },
            Entry::Command(cmd) => {
                let mut label = t.t(cmd.label_id());
                if cmd.opens_dialog() {
                    label.push('\u{2026}');
                }
                let checked = match cmd {
                    UiCommand::ToggleDetails => Some(frame.state.panes.details),
                    UiCommand::ToggleLog => Some(frame.state.panes.log),
                    _ => None,
                };
                Line {
                    label,
                    key: keys::shortcut_of(cmd)
                        .map(Shortcut::label)
                        .unwrap_or_default(),
                    mark: marks.then_some(checked.unwrap_or(false)),
                    enabled: item.enabled,
                    separator: false,
                    submenu: false,
                    role: if checked.is_some() {
                        Role::MenuItemCheckBox
                    } else {
                        Role::MenuItem
                    },
                }
            }
        })
        .collect()
}

/// The folders to choose from, the one that holds the selection checked.
fn folder_lines(snapshot: &Snapshot, current: &QueueView, enabled: bool) -> Vec<Line> {
    snapshot
        .folders
        .iter()
        .map(|folder| Line {
            label: folder.name.clone(),
            key: String::new(),
            mark: Some(matches!(current, QueueView::Folder(id) if id == &folder.id)),
            enabled,
            separator: false,
            submenu: false,
            role: Role::MenuItemRadio,
        })
        .collect()
}

/// The height of a panel that shows `lines`: the rows, the separators with their
/// space, the padding and the border.
fn panel_height(lines: &[Line], sizes: &Sizes) -> f32 {
    lines_height(lines, sizes) + 2.0 * (HAIRLINE + sizes.menu_padding)
}

/// The height of `lines` inside the padding of a panel.
fn lines_height(lines: &[Line], sizes: &Sizes) -> f32 {
    lines
        .iter()
        .map(|line| {
            if line.separator {
                HAIRLINE + 2.0 * sizes.menu_padding
            } else {
                sizes.menu_item_height
            }
        })
        .sum()
}

/// Where a context menu goes: at the pointer, on the side of it that has the
/// room, and always inside `window`.
fn place(at: Pos2, size: egui::Vec2, window: Rect) -> Pos2 {
    let fit = |start: f32, length: f32, low: f32, high: f32| {
        if start + length <= high {
            start
        } else if start - length >= low {
            start - length
        } else {
            (high - length).max(low)
        }
    };
    pos2(
        fit(at.x, size.x, window.left(), window.right()),
        fit(at.y, size.y, window.top(), window.bottom()),
    )
}

/// What a panel reports back for the frame.
#[derive(Default)]
struct Reply {
    hovered: Option<usize>,
    clicked: Option<usize>,
}

/// What a panel shows.
#[derive(Clone, Copy)]
struct Panel<'a> {
    /// Tells the items of this panel from those of the other.
    salt: &'a str,
    rect: Rect,
    lines: &'a [Line],
    highlight: Option<usize>,
    keyboard: bool,
    expanded: Option<usize>,
}

/// Draws one panel of lines in `rect` and finds the line that the pointer is
/// on and the one that was clicked. `expanded` is the line whose submenu is
/// open; `highlight` the one that a key is on.
fn draw_panel(ui: &mut Ui, panel: &Panel<'_>, look: &Look) -> Reply {
    let Panel {
        salt,
        rect,
        lines,
        highlight,
        keyboard,
        expanded,
    } = *panel;
    let (p, sizes) = (look.palette, &look.sizes);
    let painter = ui.painter().clone();
    let radius = CornerRadius::same(RADIUS_LG as u8);
    painter.add(crate::gui::style::shadow(p.shadow_popup).as_shape(rect, radius));
    painter.rect_filled(rect, radius, p.popup.to_color32());
    painter.rect_stroke(
        rect,
        radius,
        Stroke::new(HAIRLINE, p.border.to_color32()),
        StrokeKind::Inside,
    );

    let font = parts::body_font(ui);
    let small = TextStyle::Small.resolve(ui.style());
    let marks = lines.iter().any(|line| line.mark.is_some());
    let left = rect.left() + HAIRLINE + sizes.menu_padding;
    let right = rect.right() - HAIRLINE - sizes.menu_padding;
    let mut y = rect.top() + HAIRLINE + sizes.menu_padding;
    let mut reply = Reply::default();
    for (index, line) in lines.iter().enumerate() {
        if line.separator {
            y += sizes.menu_padding;
            // The inset is measured from inside the border, so a separator of a
            // roomy menu is wider than the rows and their hover fill.
            let rule = Rect::from_min_max(
                pos2(rect.left() + HAIRLINE + sizes.menu_sep_inset, y),
                pos2(rect.right() - HAIRLINE - sizes.menu_sep_inset, y + HAIRLINE),
            );
            painter.rect_filled(rule, 0.0, p.border.to_color32());
            y += HAIRLINE + sizes.menu_padding;
            continue;
        }
        let item = Rect::from_min_max(pos2(left, y), pos2(right, y + sizes.menu_item_height));
        y += sizes.menu_item_height;
        let id = Id::unique(("menuitem", salt, index));
        let sense = if line.enabled {
            Sense::CLICK
        } else {
            Sense::hover()
        };
        let response = ui.interact(item, id, sense);
        response.widget_info(|| match line.mark {
            Some(checked) => WidgetInfo::selected(line.role, line.enabled, checked, &line.label),
            None => WidgetInfo::labeled(line.role, line.enabled, &line.label),
        });
        if response.hovered() {
            reply.hovered = Some(index);
        }
        if response.clicked() {
            reply.clicked = Some(index);
        }

        let radius = CornerRadius::same(RADIUS_MD as u8);
        if line.enabled && (response.is_pointer_button_down_on() || expanded == Some(index)) {
            painter.rect_filled(item, radius, p.press.to_color32());
        } else if line.enabled && highlight == Some(index) {
            painter.rect_filled(item, radius, p.hover.to_color32());
            if keyboard {
                parts::focus_ring(&painter, item, look);
            }
        }

        let (text, key, mark) = if line.enabled {
            (p.text, p.muted, p.muted)
        } else {
            (p.faint, p.faint, p.faint)
        };
        let mut start = item.left() + sizes.menu_item_padding;
        if marks {
            if line.mark == Some(true) {
                icons::paint(
                    &painter,
                    Icon::Check,
                    parts::icon_rect(pos2(start + ICON_SIZE / 2.0, item.center().y)),
                    mark.to_color32(),
                );
            }
            start += ICON_SIZE + sizes.menu_item_gap;
        }
        let mut end = item.right() - sizes.menu_item_padding;
        if line.submenu {
            icons::paint(
                &painter,
                Icon::ChevronRight,
                parts::icon_rect(pos2(end - ICON_SIZE / 2.0, item.center().y)),
                p.muted.to_color32(),
            );
            end -= ICON_SIZE + sizes.menu_item_gap;
        }
        if !line.key.is_empty() {
            let galley = painter.layout_no_wrap(line.key.clone(), small.clone(), key.to_color32());
            let width = galley.size().x;
            parts::paint_text(
                &painter,
                galley,
                Rect::from_min_max(pos2(end - width, item.top()), pos2(end, item.bottom())),
                Align::Min,
            );
            end -= width + sizes.menu_item_gap;
        }
        let galley = parts::elided(
            &painter,
            &line.label,
            font.clone(),
            text.to_color32(),
            end - start,
        );
        parts::paint_text(
            &painter,
            galley,
            Rect::from_min_max(pos2(start, item.top()), pos2(end.max(start), item.bottom())),
            Align::Min,
        );
    }
    reply
}

/// The menu bar: the five items in `rect`. A click opens a menu; while one
/// is open, the pointer moving to another item opens that one.
pub fn bar(ui: &mut Ui, rect: Rect, frame: &mut Frame<'_>) {
    let (look, t) = (frame.look, &*frame.snapshot.translator);
    let (p, sizes) = (look.palette, &look.sizes);
    let font = parts::body_font(ui);
    let top = rect.center().y - sizes.menu_bar_item_height / 2.0;
    let open = match frame.state.menu.as_ref().map(|menu| &menu.kind) {
        Some(Kind::Bar(bar)) => Some(*bar),
        _ => None,
    };
    let (pointer, buttons) = ui.input(|input| {
        (
            input.pointer.hover_pos(),
            input.pointer.any_pressed() || input.pointer.any_released(),
        )
    });
    let ink = if title::is_muted(ui, frame) {
        p.faint
    } else {
        p.text
    };
    let mut x = title::icon_rect(rect, sizes).right() + sizes.bar_gap;
    for bar in Bar::ALL {
        let label = t.t(bar.label_id());
        let galley = ui
            .painter()
            .layout_no_wrap(label.clone(), font.clone(), ink.to_color32());
        let item = Rect::from_min_size(
            pos2(x, top),
            vec2(
                galley.size().x + 2.0 * sizes.menu_bar_item_padding,
                sizes.menu_bar_item_height,
            ),
        );
        x += item.width() + sizes.bar_gap;
        frame.state.bar_rects[bar.index()] = item;

        let response = ui.interact(item, Id::unique(("menubar", bar.index())), Sense::CLICK);
        response.widget_info(|| WidgetInfo::labeled(Role::MenuItem, true, &label));
        let radius = CornerRadius::same(RADIUS_MD as u8);
        if open == Some(bar) || response.is_pointer_button_down_on() {
            ui.painter().rect_filled(item, radius, p.press.to_color32());
            ui.painter().rect_stroke(
                item,
                radius,
                Stroke::new(HAIRLINE, p.muted.to_color32()),
                StrokeKind::Inside,
            );
        } else if response.hovered() {
            ui.painter().rect_filled(item, radius, p.hover.to_color32());
        }
        parts::paint_text(
            ui.painter(),
            galley,
            item.shrink2(vec2(sizes.menu_bar_item_padding, 0.0)),
            Align::Min,
        );

        let opened = response.clicked() && frame.state.menu.is_none();
        let switched = open.is_some_and(|open| open != bar)
            && frame.state.pointer_moved
            && !buttons
            && pointer.is_some_and(|pointer| item.contains(pointer));
        if opened || switched {
            frame.state.menu = Some(Menu::bar(bar));
        }
    }
}

/// Opens the menu of the bar with the first enabled item highlighted, for the
/// keys that open it.
pub(super) fn open_by_key(state: &mut ViewState, snapshot: &Snapshot, bar: Bar) {
    let shown = state.shown_rows(snapshot);
    let mut menu = Menu::bar(bar);
    menu.keyboard = true;
    menu.highlight = step(&items(&menu, state, snapshot, &shown), None, 1);
    state.menu = Some(menu);
}

/// The enabled item after (`direction` 1) or before (-1) `from`, wrapping
/// around; `None` when no item is enabled.
fn step(items: &[Item], from: Option<usize>, direction: isize) -> Option<usize> {
    let count = items.len() as isize;
    let mut at = from.map_or(if direction > 0 { -1 } else { count }, |from| from as isize);
    for _ in 0..count {
        at = (at + direction).rem_euclid(count);
        if items[at as usize].enabled {
            return Some(at as usize);
        }
    }
    None
}

/// Closes the menu, for what was done with it.
fn close(state: &mut ViewState, ctx: &Context) {
    state.menu = None;
    ctx.request_repaint();
}

/// Runs the command of an item for the menu it is in. The menu closes first,
/// so a command that opens a dialog finds nothing above it.
fn run_item(
    state: &mut ViewState,
    snapshot: &Snapshot,
    out: &mut Vec<Output>,
    menu: &Menu,
    cmd: UiCommand,
    ctx: &Context,
) {
    match &menu.kind {
        Kind::Folder(folder) => state.run_in_folder(cmd, snapshot, folder, ctx, out),
        _ => state.run(cmd, snapshot, ctx, out),
    }
}

/// Moves the selected downloads to `folder`, from the submenu.
fn run_change_folder(
    state: &mut ViewState,
    snapshot: &Snapshot,
    out: &mut Vec<Output>,
    folder: &str,
    ctx: &Context,
) {
    let shown = state.shown_rows(snapshot);
    let effect = command::change_folder(snapshot, &shown, &state.selection, folder);
    state.carry_out(effect, snapshot, &shown, None, ctx, out);
}

/// Draws the open menu, the layer that takes the clicks beside it, and the
/// submenu, and carries out what was clicked.
pub fn overlay(ctx: &Context, frame: &mut Frame<'_>) {
    let Some(mut menu) = frame.state.menu.take() else {
        return;
    };
    let (snapshot, look) = (frame.snapshot, frame.look);
    let sizes = &look.sizes;
    let window = ctx.content_rect();
    let shown = frame.state.shown_rows(snapshot);
    let items = items(&menu, frame.state, snapshot, &shown);
    let lines = lines(&menu, &items, frame);

    // Beside the menu is anything that is not on it: the click that closes it
    // must not reach what is below, so a layer between takes it.
    let beside = Area::new(Id::unique(("menu", "beside")))
        .order(Order::Middle)
        .movable(false)
        .constrain(false)
        .fade_in(false)
        .fixed_pos(window.min)
        .sense(Sense::hover())
        .show(ctx, |ui| {
            let response = ui.allocate_rect(window, Sense::CLICK);
            response.widget_info(|| WidgetInfo::labeled(Role::GenericContainer, false, ""));
            response
        })
        .inner;
    if beside.clicked() || beside.secondary_clicked() || beside.middle_clicked() {
        let at = beside.interact_pointer_pos();
        let on_bar = at.and_then(|at| {
            Bar::ALL
                .into_iter()
                .find(|bar| frame.state.bar_rects[bar.index()].contains(at))
        });
        match (on_bar, &menu.kind) {
            // The open item again closes it; another item opens its menu.
            (Some(bar), Kind::Bar(open)) if bar != *open => {
                frame.state.menu = Some(Menu::bar(bar));
            }
            (Some(bar), Kind::Bar(open)) if bar == *open => {}
            _ => {}
        }
        ctx.request_repaint();
        return;
    }

    // The layer above covers the title bar too, but a menu does not.
    let window = layout::below_title_bar(window, sizes);
    let size = vec2(sizes.menu_width, panel_height(&lines, sizes));
    let at = match &menu.kind {
        Kind::Bar(bar) => {
            let item = frame.state.bar_rects[bar.index()];
            pos2(item.left(), item.bottom() + sizes.menu_drop)
        }
        _ => menu.at,
    };
    let top_left = match &menu.kind {
        // Under its item, shifted left only where the window ends.
        Kind::Bar(_) => pos2(
            at.x.min(window.right() - size.x).max(window.left()),
            at.y.min(window.bottom() - size.y).max(window.top()),
        ),
        _ => place(at, size, window),
    };
    let mut panel_rect = Rect::from_min_size(top_left, size);
    let expanded = menu
        .sub_open
        .then(|| {
            menu.entries()
                .iter()
                .position(|e| matches!(e, Entry::ChangeFolder))
        })
        .flatten();
    let reply = Area::new(Id::unique(("menu", "panel")))
        .order(Order::Foreground)
        .movable(false)
        .constrain(false)
        .fade_in(false)
        .fixed_pos(top_left)
        .sense(Sense::hover())
        .show(ctx, |ui| {
            let (rect, _) = ui.allocate_exact_size(size, Sense::hover());
            panel_rect = rect;
            let panel = Panel {
                salt: "main",
                rect,
                lines: &lines,
                highlight: menu.highlight,
                keyboard: menu.keyboard,
                expanded,
            };
            draw_panel(ui, &panel, look)
        })
        .inner;

    // The pointer moving onto an item highlights it; resting on one that a
    // key moved away from does not.
    let moved = frame.state.pointer_moved;
    if moved && let Some(hovered) = reply.hovered {
        menu.highlight = Some(hovered);
        menu.keyboard = false;
        let is_sub = matches!(items[hovered].entry, Entry::ChangeFolder);
        if items[hovered].enabled && is_sub {
            menu.sub_open = true;
        } else if menu.sub_open && items[hovered].enabled {
            menu.sub_open = false;
            menu.sub_highlight = None;
        }
    }

    // The submenu: to the right of its item, to the left where the window ends.
    let mut chosen = None;
    if menu.sub_open
        && let Some(parent) = expanded
    {
        let enabled = items[parent].enabled;
        let current = frame.state.selection.view().clone();
        let folders = folder_lines(snapshot, &current, enabled);
        let height = panel_height(&folders, sizes).min(window.height());
        let sub_size = vec2(sizes.menu_width, height);
        let row_top = panel_rect.top()
            + HAIRLINE
            + sizes.menu_padding
            + lines_height(&lines[..parent], sizes);
        // The offset from the item's right edge, which is inside the border and
        // the padding.
        let beside = panel_rect.right() - HAIRLINE - sizes.menu_padding + sizes.submenu_offset;
        let x = if beside + sub_size.x <= window.right() {
            beside
        } else {
            (panel_rect.left() + HAIRLINE + sizes.menu_padding - sizes.submenu_offset - sub_size.x)
                .max(window.left())
        };
        let y = (row_top - (sizes.menu_padding + HAIRLINE))
            .min(window.bottom() - sub_size.y)
            .max(window.top());
        let sub = Area::new(Id::unique(("menu", "sub")))
            .order(Order::Foreground)
            .movable(false)
            .constrain(false)
            .fade_in(false)
            .fixed_pos(pos2(x, y))
            .sense(Sense::hover())
            .show(ctx, |ui| {
                let (rect, _) = ui.allocate_exact_size(sub_size, Sense::hover());
                let panel = Panel {
                    salt: "sub",
                    rect,
                    lines: &folders,
                    highlight: menu.sub_highlight,
                    keyboard: menu.keyboard,
                    expanded: None,
                };
                draw_panel(ui, &panel, look)
            })
            .inner;
        if moved && let Some(hovered) = sub.hovered {
            menu.sub_highlight = Some(hovered);
            menu.keyboard = false;
        }
        chosen = sub.clicked;
    }

    // What was clicked.
    if let Some(index) = chosen {
        let id = snapshot.folders.get(index).map(|folder| folder.id.clone());
        close(frame.state, ctx);
        if let Some(id) = id {
            run_change_folder(frame.state, snapshot, frame.out, &id, ctx);
        }
        return;
    }
    if let Some(index) = reply.clicked {
        match items[index].entry {
            // Resting on the item opens the submenu already; a click keeps it.
            Entry::ChangeFolder => {
                menu.sub_open = true;
                menu.highlight = Some(index);
            }
            Entry::Command(cmd) => {
                close(frame.state, ctx);
                run_item(frame.state, snapshot, frame.out, &menu, cmd, ctx);
                return;
            }
            Entry::Separator => {}
        }
    }
    frame.state.menu = Some(menu);
}

/// A key press that the open menu may use.
pub(super) struct Press {
    pub key: Key,
    pub alt: bool,
    pub ctrl: bool,
    pub shift: bool,
}

/// Keys while a menu is open: they go to the menu and to nothing else. A key
/// that is no menu key is dropped.
pub(super) fn keys(
    state: &mut ViewState,
    snapshot: &Snapshot,
    out: &mut Vec<Output>,
    ctx: &Context,
    presses: &[Press],
    tapped: bool,
) {
    // The menu uses these keys, so nobody else may see them again in this
    // frame: a dialog that an item opens reads Enter and Escape in the same
    // frame, and would take the key that opened it for its own answer.
    ctx.input_mut(|input| {
        for press in presses {
            let modifiers = Modifiers {
                alt: press.alt,
                ctrl: press.ctrl,
                shift: press.shift,
                ..Modifiers::NONE
            };
            input.consume_key(modifiers, press.key);
        }
    });
    for press in presses {
        let Some(mut menu) = state.menu.take() else {
            return;
        };
        let shown = state.shown_rows(snapshot);
        let items = items(&menu, state, snapshot, &shown);
        let plain = !press.alt && !press.ctrl && !press.shift;
        let in_sub = menu.sub_open && menu.sub_highlight.is_some();
        let change = menu
            .entries()
            .iter()
            .position(|entry| matches!(entry, Entry::ChangeFolder));
        let folder_count = snapshot.folders.len();
        if !plain {
            state.menu = Some(menu);
            continue;
        }
        match press.key {
            keys::MENU_KEY => {
                close(state, ctx);
                return;
            }
            Key::Escape => {
                if menu.sub_open {
                    menu.sub_open = false;
                    menu.sub_highlight = None;
                } else {
                    close(state, ctx);
                    return;
                }
            }
            Key::ArrowDown | Key::ArrowUp => {
                let direction = if press.key == Key::ArrowDown { 1 } else { -1 };
                menu.keyboard = true;
                if menu.sub_open && folder_count > 0 {
                    let at = menu.sub_highlight.unwrap_or(if direction > 0 {
                        folder_count - 1
                    } else {
                        0
                    });
                    menu.sub_highlight =
                        Some((at as isize + direction).rem_euclid(folder_count as isize) as usize);
                } else {
                    menu.highlight = step(&items, menu.highlight, direction);
                }
            }
            Key::Home | Key::End => {
                menu.keyboard = true;
                let direction = if press.key == Key::Home { 1 } else { -1 };
                if menu.sub_open && folder_count > 0 {
                    menu.sub_highlight = Some(if direction > 0 { 0 } else { folder_count - 1 });
                } else {
                    menu.highlight = step(&items, None, direction);
                }
            }
            Key::ArrowRight => {
                menu.keyboard = true;
                let on_change = menu.highlight.is_some() && menu.highlight == change;
                if on_change && items[menu.highlight.unwrap_or(0)].enabled && !menu.sub_open {
                    menu.sub_open = true;
                    menu.sub_highlight = (folder_count > 0).then_some(0);
                } else if let Kind::Bar(bar) = menu.kind
                    && !menu.sub_open
                {
                    let next = Bar::ALL[(bar.index() + 1) % Bar::ALL.len()];
                    drop(menu);
                    open_by_key(state, snapshot, next);
                    continue;
                }
            }
            Key::ArrowLeft => {
                menu.keyboard = true;
                if menu.sub_open {
                    menu.sub_open = false;
                    menu.sub_highlight = None;
                } else if let Kind::Bar(bar) = menu.kind {
                    let count = Bar::ALL.len();
                    let previous = Bar::ALL[(bar.index() + count - 1) % count];
                    drop(menu);
                    open_by_key(state, snapshot, previous);
                    continue;
                }
            }
            Key::Enter | Key::Space => {
                if in_sub {
                    let folder = menu
                        .sub_highlight
                        .and_then(|at| snapshot.folders.get(at))
                        .map(|folder| folder.id.clone());
                    let enabled = change.is_some_and(|at| items[at].enabled);
                    close(state, ctx);
                    if let (Some(folder), true) = (folder, enabled) {
                        run_change_folder(state, snapshot, out, &folder, ctx);
                    }
                    return;
                }
                let Some(at) = menu.highlight else {
                    state.menu = Some(menu);
                    continue;
                };
                if !items[at].enabled {
                    state.menu = Some(menu);
                    continue;
                }
                match items[at].entry {
                    Entry::ChangeFolder => {
                        menu.sub_open = true;
                        menu.sub_highlight = (folder_count > 0).then_some(0);
                        menu.keyboard = true;
                    }
                    Entry::Command(cmd) => {
                        close(state, ctx);
                        run_item(state, snapshot, out, &menu, cmd, ctx);
                        return;
                    }
                    Entry::Separator => {}
                }
            }
            _ => {}
        }
        state.menu = Some(menu);
    }
    // A tap on Alt closes a menu that is open, as it opens the first one.
    if tapped {
        close(state, ctx);
    }
    if tapped || !presses.is_empty() {
        ctx.request_repaint();
    }
}
