//! Where the regions of the main window are. Pure: a window rectangle, the
//! sizes of the panes that the user dragged and the sizes of the density give
//! rectangles, as `window.css` places them.

use crate::gui::style::tokens::{HAIRLINE, Sizes};
use egui::{Rect, pos2};

/// The narrowest folder tree: its icon, a short name and a count of two digits
/// still fit with the paddings of a row.
pub const TREE_MIN_WIDTH: f32 = 120.0;

/// The narrowest pane of the lower area: a title, its close button and a few
/// characters of text.
pub const LOWER_PANE_MIN_WIDTH: f32 = 160.0;

/// The narrowest column beside the tree: the lower area keeps room for two
/// panes and the line between them. The list keeps its name column at 160
/// points and scrolls sideways, so it needs no more.
pub const MAIN_MIN_WIDTH: f32 = 2.0 * LOWER_PANE_MIN_WIDTH + HAIRLINE;

/// How many rows of the list stay visible at any size.
const LIST_MIN_ROWS: f32 = 5.0;

/// How many rows the lower area keeps under its title.
const LOWER_MIN_ROWS: f32 = 2.0;

/// What the user dragged, and which lower panes are shown.
#[derive(Debug, Clone, PartialEq)]
pub struct Panes {
    /// `None` is the width that the density gives.
    pub tree_width: Option<f32>,
    /// `None` is the height that the density gives.
    pub lower_height: Option<f32>,
    /// The part of the lower width that the details take when both are shown.
    pub details_share: f32,
    pub details: bool,
    pub log: bool,
}

impl Default for Panes {
    fn default() -> Self {
        Self {
            tree_width: None,
            lower_height: None,
            details_share: 0.5,
            details: true,
            log: true,
        }
    }
}

/// `value` within `lo..=hi`, or `default` where it is no number.
pub fn within(value: f32, lo: f32, hi: f32, default: f32) -> f32 {
    if value.is_finite() {
        value.clamp(lo, hi)
    } else {
        default
    }
}

impl Panes {
    /// The sizes moved into what a window can show, at most `max` points. A
    /// size that is no number gets its default. Every layout clamps again to
    /// the room it has, so this only keeps a value that was read from a file
    /// within reason.
    pub fn clamped(self, max: f32) -> Self {
        let defaults = Self::default();
        Self {
            tree_width: self
                .tree_width
                .map(|width| within(width, TREE_MIN_WIDTH, max, TREE_MIN_WIDTH)),
            lower_height: self
                .lower_height
                .map(|height| within(height, 0.0, max, 0.0)),
            details_share: within(self.details_share, 0.0, 1.0, defaults.details_share),
            ..self
        }
    }
}

/// The rectangles of the window. A splitter is the hairline between its two
/// neighbours; its hit area is wider and is made by the part that draws it.
#[derive(Debug, Clone, PartialEq)]
pub struct Regions {
    /// The title bar of the window, with the menus in it.
    pub menu_bar: Rect,
    pub toolbar: Rect,
    pub tree: Rect,
    pub tree_splitter: Rect,
    pub summary: Rect,
    pub list: Rect,
    /// Between the list and the lower area; `None` while both lower panes are hidden.
    pub lower_splitter: Option<Rect>,
    pub lower: Option<Rect>,
    pub details: Option<Rect>,
    /// Between the details and the log; only while both are shown.
    pub details_splitter: Option<Rect>,
    pub log: Option<Rect>,
    pub status_bar: Rect,
}

/// `value` within `lo..=hi`; where the room is too small for `lo`, `lo` wins.
fn between(value: f32, lo: f32, hi: f32) -> f32 {
    value.clamp(lo, hi.max(lo))
}

/// The part of the window that dialogs and menus may cover. The title bar stays
/// free, so the window can always be moved and closed.
pub fn below_title_bar(window: Rect, sizes: &Sizes) -> Rect {
    Rect::from_min_max(
        pos2(window.left(), window.top() + sizes.menu_bar_height),
        window.max,
    )
}

pub fn regions(window: Rect, panes: &Panes, sizes: &Sizes) -> Regions {
    let (left, right) = (window.left(), window.right());
    let menu_bar = Rect::from_min_max(
        window.min,
        pos2(right, window.top() + sizes.menu_bar_height),
    );
    let toolbar = Rect::from_min_max(
        menu_bar.left_bottom(),
        pos2(right, menu_bar.bottom() + sizes.toolbar_height),
    );
    let status_bar = Rect::from_min_max(
        pos2(left, window.bottom() - sizes.status_bar_height),
        window.max,
    );
    let (top, bottom) = (toolbar.bottom(), status_bar.top());

    let tree_width = between(
        panes.tree_width.unwrap_or(sizes.tree_width).round(),
        TREE_MIN_WIDTH,
        window.width() - HAIRLINE - MAIN_MIN_WIDTH,
    );
    let tree = Rect::from_min_max(pos2(left, top), pos2(left + tree_width, bottom));
    let tree_splitter = Rect::from_min_max(tree.right_top(), pos2(tree.right() + HAIRLINE, bottom));
    let main_left = tree_splitter.right();

    let summary = Rect::from_min_max(
        pos2(main_left, top),
        pos2(right, top + sizes.summary_height),
    );

    let lower_shown = panes.details || panes.log;
    let mut list = Rect::from_min_max(summary.left_bottom(), pos2(right, bottom));
    let mut out = Regions {
        menu_bar,
        toolbar,
        tree,
        tree_splitter,
        summary,
        list,
        lower_splitter: None,
        lower: None,
        details: None,
        details_splitter: None,
        log: None,
        status_bar,
    };
    if !lower_shown {
        return out;
    }

    let available = bottom - summary.bottom();
    let list_min = sizes.header_height + LIST_MIN_ROWS * sizes.row_height;
    let lower_min = sizes.header_height + LOWER_MIN_ROWS * sizes.row_height;
    let lower_height = between(
        panes.lower_height.unwrap_or(sizes.lower_height).round(),
        lower_min,
        available - HAIRLINE - list_min,
    );
    let lower = Rect::from_min_max(pos2(main_left, bottom - lower_height), pos2(right, bottom));
    let lower_splitter = Rect::from_min_max(
        pos2(main_left, lower.top() - HAIRLINE),
        pos2(right, lower.top()),
    );
    list.max.y = lower_splitter.top();

    match (panes.details, panes.log) {
        (true, true) => {
            let room = lower.width() - HAIRLINE;
            let details_width = between(
                (room * panes.details_share).round(),
                LOWER_PANE_MIN_WIDTH,
                room - LOWER_PANE_MIN_WIDTH,
            );
            let split = lower.left() + details_width;
            out.details = Some(Rect::from_min_max(lower.min, pos2(split, lower.bottom())));
            out.details_splitter = Some(Rect::from_min_max(
                pos2(split, lower.top()),
                pos2(split + HAIRLINE, lower.bottom()),
            ));
            out.log = Some(Rect::from_min_max(
                pos2(split + HAIRLINE, lower.top()),
                lower.max,
            ));
        }
        (true, false) => out.details = Some(lower),
        _ => out.log = Some(lower),
    }
    out.list = list;
    out.lower = Some(lower);
    out.lower_splitter = Some(lower_splitter);
    out
}
