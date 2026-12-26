//! `design/mock/tokens.css` in Rust, by the same names: the mock is the source,
//! and `tests/gui_style.rs` fails when a value, a token or a mirror row is
//! missing or different in either file. Sizes are logical pixels, points in egui.

use super::colour::Oklch;
use crate::app::config::{DEFAULT_FONT_SIZE, Density, Gui};

/// A token of the `:root` block that is the same in every density.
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
    Px WINDOW_MIN_HEIGHT "window-min-height" 512.0;
    Px CAPTION_BUTTON_WIDTH "caption-button-width" 46.0;
    Px ICON_SIZE "icon-size" 16.0;
    Px NUMBER_BOX_WIDTH "number-box-width" 56.0;
    Px SPLITTER_SIZE "splitter-size" 5.0;
    Px PROGRESS_HEIGHT "progress-height" 10.0;
    Px SCROLLBAR_WIDTH "scrollbar-width" 10.0;
    Px CHECK_SIZE "check-size" 14.0;
    Px FIELD_WIDTH "field-width" 240.0;
    Px LOG_ROW_HEIGHT "log-row-height" 18.0;
    Px LOG_PADDING "log-padding" 6.0;
    Px DIALOG_WIDTH "dialog-width" 480.0;
    Px DIALOG_WIDE_WIDTH "dialog-wide-width" 640.0;
    Px SETTINGS_WIDTH "settings-width" 800.0;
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

/// The sizes that the density sets, for one density and font size. Each is a
/// token of `tokens.css`, which writes a size again in its density block unless
/// it is the same in `both`, as those of a menu are; the heights that hold a line of
/// text grow with the interface font (`line`, and `menu` for the menus, which
/// grow only from the default font size on) and the others keep the token's
/// value.
macro_rules! sizes {
    (@grown line $by:expr, $menu_by:expr) => { $by };
    (@grown menu $by:expr, $menu_by:expr) => { $menu_by };
    (@grown fixed $by:expr, $menu_by:expr) => { 0.0 };
    ($($grows:ident $field:ident $css:literal
        $(comfortable $comfortable:literal, compact $compact:literal)? $(both $both:literal)?;)*) => {
        #[derive(Debug, Clone, Copy, PartialEq)]
        pub struct Sizes {
            $(pub $field: f32,)*
            /// The height of an item of the menu bar: a control that grows as
            /// the menu bar does, so the space above and below it stays whole.
            pub menu_bar_item_height: f32,
            /// The row height of the log: the line of the terminal-like log
            /// (`log-row-height`) grown by the log font alone.
            pub log_row_height: f32,
        }

        const COMFORTABLE: Sizes = Sizes {
            $($field: $($comfortable)? $($both)?,)*
            // Set by `Sizes::new`.
            menu_bar_item_height: 0.0,
            log_row_height: LOG_ROW_HEIGHT,
        };

        const COMPACT: Sizes = Sizes {
            $($field: $($compact)? $($both)?,)*
            // Set by `Sizes::new`.
            menu_bar_item_height: 0.0,
            log_row_height: LOG_ROW_HEIGHT,
        };

        impl Sizes {
            /// The tokens tell the sizes for text of `TEXT_MD`. A larger font
            /// adds the difference to every height that holds a line, so text is
            /// never cut; the lower pane keeps its height and scrolls, and
            /// paddings, gaps and widths keep their values. The menus have room
            /// to spare, so at the default font size they are as high as the
            /// tokens say.
            pub fn new(gui: &Gui) -> Self {
                let base = match gui.density() {
                    Density::Compact => COMPACT,
                    Density::Comfortable => COMFORTABLE,
                };
                let grown = gui.font_size() - TEXT_MD;
                let menu_grown = grown - grown.clamp(0.0, DEFAULT_FONT_SIZE as f32 - TEXT_MD);
                Self {
                    $($field: base.$field + sizes!(@grown $grows grown, menu_grown),)*
                    menu_bar_item_height: base.control_height + menu_grown,
                    log_row_height: LOG_ROW_HEIGHT + (gui.log_font_size() - TEXT_MD),
                }
            }

            /// Every one of these sizes with its name in `tokens.css`.
            pub fn tokens(&self) -> Vec<(&'static str, f32)> {
                vec![$(($css, self.$field)),*]
            }
        }
    };
}

sizes! {
    menu menu_bar_height "menu-bar-height" comfortable 40.0, compact 32.0;
    line toolbar_height "toolbar-height" comfortable 48.0, compact 36.0;
    line icon_btn_size "icon-btn-size" comfortable 36.0, compact 28.0;
    line control_height "control-height" comfortable 28.0, compact 24.0;
    line row_height "row-height" comfortable 30.0, compact 22.0;
    line header_height "header-height" comfortable 32.0, compact 24.0;
    line summary_height "summary-height" comfortable 36.0, compact 24.0;
    line status_bar_height "status-bar-height" comfortable 32.0, compact 24.0;
    line tab_height "tab-height" comfortable 36.0, compact 28.0;
    fixed tree_width "tree-width" comfortable 216.0, compact 200.0;
    fixed lower_height "lower-height" comfortable 264.0, compact 200.0;
    menu menu_item_height "menu-item-height" both 32.0;
    fixed menu_width "menu-width" both 288.0;
    fixed menu_padding "menu-padding" both 6.0;
    fixed menu_item_padding "menu-item-padding" both 16.0;
    fixed menu_item_gap "menu-item-gap" both 12.0;
    fixed menu_sep_inset "menu-sep-inset" both 0.0;
    fixed menu_drop "menu-drop" both 4.0;
    fixed submenu_offset "submenu-offset" both 8.0;
    fixed bar_padding "bar-padding" comfortable 8.0, compact 4.0;
    fixed bar_gap "bar-gap" comfortable 4.0, compact 2.0;
    fixed menu_bar_item_padding "menu-bar-item-padding" comfortable 12.0, compact 8.0;
    fixed tool_sep_margin "tool-sep-margin" comfortable 8.0, compact 4.0;
    fixed tool_label_margin "tool-label-margin" comfortable 6.0, compact 2.0;
    fixed pane_padding "pane-padding" comfortable 12.0, compact 6.0;
    fixed cell_padding "cell-padding" comfortable 10.0, compact 6.0;
    fixed cell_gap "cell-gap" comfortable 10.0, compact 6.0;
    fixed detail_padding_y "detail-padding-y" comfortable 8.0, compact 4.0;
    fixed detail_column_gap "detail-column-gap" comfortable 16.0, compact 8.0;
    fixed status_gap "status-gap" comfortable 12.0, compact 8.0;
    fixed dialog_padding "dialog-padding" comfortable 24.0, compact 16.0;
    line dialog_control_height "dialog-control-height" comfortable 32.0, compact 28.0;
    line dialog_button_height "dialog-button-height" comfortable 32.0, compact 28.0;
    fixed col_size "col-size" comfortable 88.0, compact 80.0;
    fixed col_downloaded "col-downloaded" comfortable 120.0, compact 88.0;
    fixed col_progress "col-progress" comfortable 124.0, compact 120.0;
    fixed col_elapsed "col-elapsed" comfortable 80.0, compact 72.0;
    fixed col_remaining "col-remaining" comfortable 84.0, compact 76.0;
    fixed col_speed "col-speed" comfortable 88.0, compact 80.0;
    fixed col_retries "col-retries" comfortable 68.0, compact 56.0;
    fixed settings_height "settings-height" comfortable 652.0, compact 620.0;
}

impl Sizes {
    /// The widths of the columns of the list after Name: Size, Downloaded,
    /// Progress, Elapsed, Remaining, Speed and Retries.
    pub fn columns(&self) -> [f32; 7] {
        [
            self.col_size,
            self.col_downloaded,
            self.col_progress,
            self.col_elapsed,
            self.col_remaining,
            self.col_speed,
            self.col_retries,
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
        caption_close,
        on_caption_close,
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
    caption_close: ok(0.536, 0.191, 30.0),
    on_caption_close: ok(1.0, 0.0, 0.0),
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
    caption_close: ok(0.536, 0.191, 30.0),
    on_caption_close: ok(1.0, 0.0, 0.0),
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
