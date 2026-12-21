//! `design/mock/tokens.css` in Rust, by the same names: the mock is the source,
//! and `tests/gui_style.rs` fails when a value, a token or a mirror row is
//! missing or different in either file. Sizes are logical pixels, points in egui.

use super::colour::Oklch;
use crate::app::config::{Density, Gui};

/// A token of the `:root` block that does not change with the density.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Shared {
    Px(f32),
    Weight(u16),
    /// The first two families of a font stack; the rest is the browser's fallback.
    Fonts([&'static str; 2]),
}

/// Each line is one token: its kind, the constant, the name in `tokens.css` and the value.
macro_rules! shared {
    (@ty Px) => { f32 };
    (@ty Weight) => { u16 };
    (@ty Fonts) => { [&'static str; 2] };
    ($($kind:ident $name:ident $css:literal $value:expr;)*) => {
        $(pub const $name: shared!(@ty $kind) = $value;)*
        /// Every shared token with its name in `tokens.css`.
        pub const SHARED: &[(&str, Shared)] = &[$(($css, Shared::$kind($name))),*];
    };
}

shared! {
    Fonts FONT_UI "font-ui" ["Segoe UI", "Yu Gothic UI"];
    Fonts FONT_LOG "font-log" ["Consolas", "MS Gothic"];
    Px TEXT_SM "text-sm" 11.0;
    Px TEXT_MD "text-md" 12.0;
    Px TEXT_LG "text-lg" 14.0;
    Px LEADING_MD "leading-md" 16.0;
    Weight WEIGHT_REGULAR "weight-regular" 400;
    Weight WEIGHT_STRONG "weight-strong" 600;
    Px SPACE_1 "space-1" 2.0;
    Px SPACE_2 "space-2" 4.0;
    Px SPACE_3 "space-3" 6.0;
    Px SPACE_4 "space-4" 8.0;
    Px SPACE_5 "space-5" 12.0;
    Px SPACE_6 "space-6" 16.0;
    Px RADIUS_SM "radius-sm" 3.0;
    Px RADIUS_MD "radius-md" 4.0;
    Px RADIUS_LG "radius-lg" 8.0;
    Px HAIRLINE "hairline" 1.0;
    Px FOCUS_RING "focus-ring" 2.0;
    Px SELECTION_BAR "selection-bar" 3.0;
    Px PAGE_WIDTH "page-width" 1120.0;
    Px PAGE_HEIGHT "page-height" 700.0;
    Px WINDOW_MIN_WIDTH "window-min-width" 720.0;
    Px WINDOW_MIN_HEIGHT "window-min-height" 480.0;
    Px ICON_SIZE "icon-size" 16.0;
    Px NUMBER_BOX_WIDTH "number-box-width" 56.0;
    Px TREE_WIDTH "tree-width" 200.0;
    Px SPLITTER_SIZE "splitter-size" 5.0;
    Px PROGRESS_HEIGHT "progress-height" 10.0;
    Px SCROLLBAR_WIDTH "scrollbar-width" 10.0;
    Px CHECK_SIZE "check-size" 14.0;
    Px MENU_WIDTH "menu-width" 240.0;
    Px DIALOG_WIDTH "dialog-width" 480.0;
    Px DIALOG_WIDE_WIDTH "dialog-wide-width" 640.0;
    Px DIALOG_PADDING "dialog-padding" 16.0;
    Px SETTINGS_WIDTH "settings-width" 800.0;
    Px SETTINGS_HEIGHT "settings-height" 620.0;
}

/// The width of one `ch` of the CSS, in points for the default font. The mock
/// writes some widths in `ch`; text of another size or font does not scale them.
pub const CH: f32 = 6.5;

// Widths that parts.css writes in `ch`.
/// `.progress-cell .percent`
pub const PERCENT_WIDTH: f32 = 5.0 * CH;
/// `.log-level`
pub const LOG_LEVEL_WIDTH: f32 = 5.0 * CH;
/// `.fact-grid`, the label column
pub const FACT_LABEL_WIDTH: f32 = 12.0 * CH;
/// `.key-row`, the column of the key
pub const KEY_COLUMN_WIDTH: f32 = 15.0 * CH;
/// `.setting`, the label column
pub const SETTING_LABEL_WIDTH: f32 = 26.0 * CH;
/// `.settings-card .setting`, the label column inside a card
pub const SETTING_CARD_LABEL_WIDTH: f32 = 26.0 * CH - SPACE_4;
/// `.setting-slot`
pub const SETTING_SLOT_WIDTH: f32 = 10.0 * CH;
/// `.settings-folders`, the list of folders
pub const SETTINGS_FOLDERS_WIDTH: f32 = 24.0 * CH;
/// `.row-notes[data-size='list']`
pub const ROW_NOTES_WIDTH: f32 = 22.0 * CH;

// The columns of the download list, after Name, as `--x-cols` of main.html.
pub const COLUMN_SIZE: f32 = 80.0;
pub const COLUMN_DOWNLOADED: f32 = 80.0;
pub const COLUMN_PROGRESS: f32 = 120.0;
pub const COLUMN_ELAPSED: f32 = 72.0;
pub const COLUMN_REMAINING: f32 = 72.0;
pub const COLUMN_SPEED: f32 = 80.0;
pub const COLUMN_RETRIES: f32 = 56.0;

/// The sizes that the density sets, for one density and font size. The heights
/// that hold a line of text grow with the interface font; the rest is the
/// token's own.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Sizes {
    pub menu_bar_height: f32,
    pub toolbar_height: f32,
    pub icon_btn_size: f32,
    pub control_height: f32,
    pub row_height: f32,
    pub header_height: f32,
    pub summary_height: f32,
    pub status_bar_height: f32,
    pub tab_height: f32,
    pub lower_height: f32,
    pub menu_item_height: f32,
    pub dialog_control_height: f32,
    pub dialog_button_height: f32,
    /// The row height of the log: `row_height` with the log font in place of
    /// the interface font. Not a token.
    pub log_row_height: f32,
}

const COMPACT: Sizes = Sizes {
    menu_bar_height: 28.0,
    toolbar_height: 36.0,
    icon_btn_size: 28.0,
    control_height: 24.0,
    row_height: 22.0,
    header_height: 24.0,
    summary_height: 24.0,
    status_bar_height: 24.0,
    tab_height: 28.0,
    lower_height: 200.0,
    menu_item_height: 24.0,
    dialog_control_height: 28.0,
    dialog_button_height: 28.0,
    log_row_height: 22.0,
};

const COMFORTABLE: Sizes = Sizes {
    menu_bar_height: 32.0,
    toolbar_height: 40.0,
    icon_btn_size: 32.0,
    control_height: 28.0,
    row_height: 26.0,
    header_height: 28.0,
    summary_height: 28.0,
    status_bar_height: 28.0,
    tab_height: 32.0,
    lower_height: 236.0,
    menu_item_height: 28.0,
    dialog_control_height: 32.0,
    dialog_button_height: 32.0,
    log_row_height: 26.0,
};

impl Sizes {
    /// The tokens tell the heights for text of `TEXT_MD`. A larger font adds
    /// the difference to every height that holds a line, so text is never cut;
    /// the lower pane keeps its height and scrolls.
    pub fn new(gui: &Gui) -> Self {
        let base = match gui.density() {
            Density::Compact => COMPACT,
            Density::Comfortable => COMFORTABLE,
        };
        let grown = gui.font_size() - TEXT_MD;
        let log_grown = gui.log_font_size() - TEXT_MD;
        Self {
            menu_bar_height: base.menu_bar_height + grown,
            toolbar_height: base.toolbar_height + grown,
            icon_btn_size: base.icon_btn_size + grown,
            control_height: base.control_height + grown,
            row_height: base.row_height + grown,
            header_height: base.header_height + grown,
            summary_height: base.summary_height + grown,
            status_bar_height: base.status_bar_height + grown,
            tab_height: base.tab_height + grown,
            lower_height: base.lower_height,
            menu_item_height: base.menu_item_height + grown,
            dialog_control_height: base.dialog_control_height + grown,
            dialog_button_height: base.dialog_button_height + grown,
            log_row_height: base.row_height + log_grown,
        }
    }

    /// The thirteen tokens of the density block with their names in `tokens.css`.
    pub fn tokens(&self) -> [(&'static str, f32); 13] {
        let Self {
            menu_bar_height,
            toolbar_height,
            icon_btn_size,
            control_height,
            row_height,
            header_height,
            summary_height,
            status_bar_height,
            tab_height,
            lower_height,
            menu_item_height,
            dialog_control_height,
            dialog_button_height,
            log_row_height: _,
        } = *self;
        [
            ("menu-bar-height", menu_bar_height),
            ("toolbar-height", toolbar_height),
            ("icon-btn-size", icon_btn_size),
            ("control-height", control_height),
            ("row-height", row_height),
            ("header-height", header_height),
            ("summary-height", summary_height),
            ("status-bar-height", status_bar_height),
            ("tab-height", tab_height),
            ("lower-height", lower_height),
            ("menu-item-height", menu_item_height),
            ("dialog-control-height", dialog_control_height),
            ("dialog-button-height", dialog_button_height),
        ]
    }
}

/// A shadow token: one layer, offsets and blur in whole pixels.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Shadow {
    pub x: i8,
    pub y: i8,
    pub blur: u8,
    pub colour: Oklch,
}

macro_rules! palette {
    (colours { $($colour:ident),* $(,)? } shadows { $($shadow:ident),* $(,)? }) => {
        /// The colour and shadow tokens of one theme.
        #[derive(Debug, Clone, Copy, PartialEq)]
        pub struct Palette {
            $(pub $colour: Oklch,)*
            $(pub $shadow: Shadow,)*
        }

        impl Palette {
            /// Every colour with its name in `tokens.css`.
            pub fn colours(&self) -> Vec<(String, Oklch)> {
                vec![$((stringify!($colour).replace('_', "-"), self.$colour)),*]
            }

            /// Every shadow with its name in `tokens.css`.
            pub fn shadows(&self) -> Vec<(String, Shadow)> {
                vec![$((stringify!($shadow).replace('_', "-"), self.$shadow)),*]
            }
        }
    };
}

palette! {
    colours {
        frame,
        chrome,
        surface,
        field,
        well,
        popup,
        control,
        selected,
        drop_target,
        line,
        border,
        input_border,
        scrollbar,
        progress_track,
        text,
        muted,
        faint,
        accent,
        accent_text,
        on_accent,
        status_pending,
        status_downloading,
        status_paused,
        status_completed,
        status_error,
        status_deleted,
        log_info,
        log_warn,
        log_error,
        error,
        error_soft,
        hover,
        press,
        scrim
    }
    shadows { shadow_popup, shadow_dialog }
}

const fn ok(l: f32, c: f32, h: f32) -> Oklch {
    Oklch::new(l, c, h)
}

const fn oka(l: f32, c: f32, h: f32, a: f32) -> Oklch {
    Oklch::with_alpha(l, c, h, a)
}

pub static DARK: Palette = Palette {
    frame: ok(0.145, 0.0, 0.0),
    chrome: ok(0.26, 0.0, 0.0),
    surface: ok(0.225, 0.0, 0.0),
    field: ok(0.19, 0.0, 0.0),
    well: ok(0.27, 0.0, 0.0),
    popup: ok(0.25, 0.0, 0.0),
    control: ok(0.30, 0.0, 0.0),
    selected: ok(0.325, 0.055, 255.0),
    drop_target: ok(0.29, 0.09, 255.0),
    line: ok(0.29, 0.0, 0.0),
    border: ok(0.37, 0.0, 0.0),
    input_border: ok(0.62, 0.0, 0.0),
    scrollbar: ok(0.55, 0.0, 0.0),
    progress_track: ok(0.32, 0.0, 0.0),
    text: ok(0.93, 0.0, 0.0),
    muted: ok(0.74, 0.0, 0.0),
    faint: ok(0.58, 0.0, 0.0),
    accent: ok(0.70, 0.13, 255.0),
    accent_text: ok(0.80, 0.10, 255.0),
    on_accent: ok(0.17, 0.03, 255.0),
    status_pending: ok(0.72, 0.0, 0.0),
    status_downloading: ok(0.74, 0.12, 240.0),
    status_paused: ok(0.76, 0.14, 65.0),
    status_completed: ok(0.72, 0.17, 150.0),
    status_error: ok(0.74, 0.15, 25.0),
    status_deleted: ok(0.72, 0.12, 320.0),
    log_info: ok(0.80, 0.0, 0.0),
    log_warn: ok(0.78, 0.13, 75.0),
    log_error: ok(0.74, 0.15, 22.0),
    error: ok(0.74, 0.15, 22.0),
    error_soft: ok(0.30, 0.07, 25.0),
    hover: oka(1.0, 0.0, 0.0, 0.07),
    press: oka(1.0, 0.0, 0.0, 0.12),
    scrim: oka(0.0, 0.0, 0.0, 0.5),
    shadow_popup: Shadow {
        x: 0,
        y: 8,
        blur: 24,
        colour: oka(0.0, 0.0, 0.0, 0.45),
    },
    shadow_dialog: Shadow {
        x: 0,
        y: 16,
        blur: 44,
        colour: oka(0.0, 0.0, 0.0, 0.55),
    },
};

pub static LIGHT: Palette = Palette {
    frame: ok(0.86, 0.0, 0.0),
    chrome: ok(0.95, 0.0, 0.0),
    surface: ok(0.97, 0.0, 0.0),
    field: ok(1.0, 0.0, 0.0),
    well: ok(0.93, 0.0, 0.0),
    popup: ok(1.0, 0.0, 0.0),
    control: ok(1.0, 0.0, 0.0),
    selected: ok(0.885, 0.05, 255.0),
    drop_target: ok(0.93, 0.034, 255.0),
    line: ok(0.89, 0.0, 0.0),
    border: ok(0.84, 0.0, 0.0),
    input_border: ok(0.58, 0.0, 0.0),
    scrollbar: ok(0.62, 0.0, 0.0),
    progress_track: ok(0.90, 0.0, 0.0),
    text: ok(0.21, 0.0, 0.0),
    muted: ok(0.47, 0.0, 0.0),
    faint: ok(0.60, 0.0, 0.0),
    accent: ok(0.52, 0.15, 255.0),
    accent_text: ok(0.47, 0.14, 255.0),
    on_accent: ok(1.0, 0.0, 0.0),
    status_pending: ok(0.48, 0.0, 0.0),
    status_downloading: ok(0.47, 0.105, 245.0),
    status_paused: ok(0.48, 0.10, 70.0),
    status_completed: ok(0.47, 0.11, 150.0),
    status_error: ok(0.50, 0.20, 25.0),
    status_deleted: ok(0.49, 0.13, 315.0),
    log_info: ok(0.40, 0.0, 0.0),
    log_warn: ok(0.47, 0.10, 65.0),
    log_error: ok(0.50, 0.17, 28.0),
    error: ok(0.50, 0.17, 22.0),
    error_soft: ok(0.94, 0.03, 25.0),
    hover: oka(0.0, 0.0, 0.0, 0.05),
    press: oka(0.0, 0.0, 0.0, 0.09),
    scrim: oka(0.25, 0.0, 0.0, 0.3),
    shadow_popup: Shadow {
        x: 0,
        y: 8,
        blur: 24,
        colour: oka(0.25, 0.0, 0.0, 0.18),
    },
    shadow_dialog: Shadow {
        x: 0,
        y: 10,
        blur: 30,
        colour: oka(0.25, 0.0, 0.0, 0.18),
    },
};
