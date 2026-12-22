//! The look of the window: the mirror of the mock's tokens, and the `egui`
//! style that is built from it.

pub mod colour;
pub mod tokens;

use crate::app::config::{Density, Gui, ThemeChoice};
use colour::Oklch;
use egui::epaint::{FontColorTransferFunction, TextOptions};
use egui::style::{
    CodeVisuals, DelayedHighlight, GridStyle, HandleShape, ImeComposition, Interaction,
    KineticScrollStyle, NumberFormatter, NumericColorSpace, ScrollAnimation, ScrollFadeStyle,
    ScrollStyle, Selection, Spacing, TableStyle, TextCursorStyle, WidgetVisuals, Widgets,
};
use egui::{
    Align, Color32, CornerRadius, FontFamily, FontId, Margin, Rangef, Stroke, Style, TextStyle,
    Theme, ThemePreference, Visuals, emath, vec2,
};
use tokens::{
    DARK, FOCUS_RING, HAIRLINE, LIGHT, Palette, RADIUS_LG, RADIUS_MD, SCROLLBAR_WIDTH, SPACE_2,
    SPACE_3, Sizes, TEXT_LG, TEXT_MD, TEXT_SM,
};

/// What every part reads: the colours of the theme in use and the sizes of the
/// density and the font size.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Look {
    pub palette: &'static Palette,
    pub sizes: Sizes,
}

impl Look {
    pub fn new(theme: Theme, gui: &Gui) -> Self {
        Self {
            palette: match theme {
                Theme::Dark => &DARK,
                Theme::Light => &LIGHT,
            },
            sizes: Sizes::new(gui),
        }
    }
}

/// The theme that `[gui] theme` and the system's choice give together. Before
/// the window can tell, the system's theme is taken to be dark.
pub fn resolve_theme(gui: &Gui, system: Option<Theme>) -> Theme {
    match gui.theme() {
        ThemeChoice::Light => Theme::Light,
        ThemeChoice::Dark => Theme::Dark,
        ThemeChoice::System => system.unwrap_or(Theme::Dark),
    }
}

/// What the context has been given, so that a frame rebuilds nothing unless a
/// setting or the system's theme changed.
pub struct LookState {
    /// Density, interface font size and control height that the two styles in
    /// the context were built for.
    styled_for: Option<(Density, u32, u32)>,
    theme: Theme,
    look: Look,
}

impl LookState {
    /// The look of the default settings, not yet given to any context.
    pub fn new() -> Self {
        Self {
            styled_for: None,
            theme: Theme::Dark,
            look: Look::new(Theme::Dark, &Gui::default()),
        }
    }

    pub fn look(&self) -> &Look {
        &self.look
    }

    /// Takes in the `[gui]` settings and the system's theme. Returns whether
    /// the look changed. The styles of both themes are built again only when
    /// the density or the font size changed, and the context follows the
    /// resolved theme at once, so a change of the system's theme shows in the
    /// next frame whether or not egui has seen it.
    ///
    /// The heights that hold a line of text are measured with the fonts that
    /// the context has now, so the fonts are installed before this is called
    /// and the look is made again when they change.
    pub fn update(&mut self, ctx: &egui::Context, gui: &Gui, system: Option<Theme>) -> bool {
        let theme = resolve_theme(gui, system);
        let mut look = Look::new(theme, gui);
        fit_lines(ctx, gui, &mut look.sizes);
        let styled_for = (
            gui.density(),
            gui.font_size().to_bits(),
            look.sizes.control_height.to_bits(),
        );
        if self.styled_for == Some(styled_for) && self.theme == theme && self.look == look {
            return false;
        }
        if self.styled_for != Some(styled_for) {
            for theme in [Theme::Dark, Theme::Light] {
                ctx.set_style_of(theme, build(theme, &look.sizes, gui.font_size()));
            }
            self.styled_for = Some(styled_for);
        }
        ctx.set_theme(match theme {
            Theme::Dark => ThemePreference::Dark,
            Theme::Light => ThemePreference::Light,
        });
        self.theme = theme;
        self.look = look;
        true
    }
}

/// Raises the heights that hold a line of text to the line of the installed
/// font. The tokens grow with the font size, which is enough for a font whose
/// line is 1.2 times its size; Segoe UI's is 1.33 times, so at 31 and 32 px
/// a line would be cut, and a font with a taller line, such as Meiryo UI, is
/// cut sooner. Taller than the token only where the text would not fit.
fn fit_lines(ctx: &egui::Context, gui: &Gui, sizes: &mut Sizes) {
    let size = gui.font_size();
    let (line, heading, log_line) = ctx.fonts_mut(|fonts| {
        (
            fonts.row_height(&FontId::new(size, FontFamily::Proportional)),
            fonts.row_height(&FontId::new(
                TEXT_LG + (size - TEXT_MD),
                FontFamily::Proportional,
            )),
            fonts.row_height(&FontId::new(gui.log_font_size(), FontFamily::Monospace)),
        )
    });
    let enough = |height: &mut f32, line: f32| *height = height.max(line.ceil());
    for height in [
        &mut sizes.menu_bar_height,
        &mut sizes.menu_bar_item_height,
        &mut sizes.control_height,
        &mut sizes.row_height,
        &mut sizes.header_height,
        &mut sizes.summary_height,
        &mut sizes.status_bar_height,
        &mut sizes.tab_height,
        &mut sizes.menu_item_height,
        &mut sizes.dialog_button_height,
    ] {
        enough(height, line);
    }
    // A dialog's title shares the height of its fields.
    enough(&mut sizes.dialog_control_height, line.max(heading));
    enough(&mut sizes.log_row_height, log_line);
}

impl Default for LookState {
    fn default() -> Self {
        Self::new()
    }
}

/// How much wider egui's blur is than the CSS one for the same look: a CSS
/// blur fades out over about its radius on each side of the edge, egui's
/// ramp covers half its width on each side.
const SHADOW_BLUR_SCALE: f32 = 1.6;

pub(crate) fn shadow(token: tokens::Shadow) -> egui::Shadow {
    egui::Shadow {
        offset: [token.x, token.y],
        blur: (f32::from(token.blur) * SHADOW_BLUR_SCALE).round() as u8,
        spread: 0,
        color: token.colour.to_color32(),
    }
}

fn stroke(width: f32, colour: Oklch) -> Stroke {
    Stroke::new(width, colour.to_color32())
}

/// The whole `egui::Style` of a theme, every field written out so that a field
/// that a later egui adds stops the build instead of keeping egui's default
/// unnoticed. Parts paint themselves from the tokens; the style is for
/// `TextEdit`, scroll areas and the text styles.
#[expect(
    deprecated,
    reason = "the deprecated fields are still part of the struct"
)]
pub fn build(theme: Theme, sizes: &Sizes, font_size: f32) -> Style {
    let p = match theme {
        Theme::Dark => &DARK,
        Theme::Light => &LIGHT,
    };
    let dark = theme == Theme::Dark;
    let grown = font_size - TEXT_MD;
    let proportional = FontFamily::Proportional;
    let text_styles = [
        (
            TextStyle::Small,
            FontId::new(TEXT_SM + grown, proportional.clone()),
        ),
        (
            TextStyle::Body,
            FontId::new(font_size, proportional.clone()),
        ),
        (
            TextStyle::Button,
            FontId::new(font_size, proportional.clone()),
        ),
        (
            TextStyle::Heading,
            FontId::new(TEXT_LG + grown, proportional),
        ),
        (
            TextStyle::Monospace,
            FontId::new(font_size, FontFamily::Monospace),
        ),
    ]
    .into();

    // A widget in any state is a field of the mock: a hairline of the field
    // border, the muted one under the pointer, the focus ring while pressed.
    // The text is `text` in every state; `bg_fill` is the colour of a scroll
    // bar's handle, `weak_bg_fill` the face of a button.
    let widget = |bg_fill: Oklch, weak_bg_fill: Oklch, bg_stroke: Stroke| WidgetVisuals {
        bg_fill: bg_fill.to_color32(),
        weak_bg_fill: weak_bg_fill.to_color32(),
        bg_stroke,
        corner_radius: CornerRadius::same(RADIUS_MD as u8),
        fg_stroke: stroke(HAIRLINE, p.text),
        expansion: 0.0,
    };
    let widgets = Widgets {
        // The line between panes, which egui also draws at a panel's edge.
        noninteractive: widget(p.surface, p.surface, stroke(HAIRLINE, p.frame)),
        inactive: widget(p.scrollbar, p.control, stroke(HAIRLINE, p.input_border)),
        hovered: widget(p.scrollbar, p.control, stroke(HAIRLINE, p.muted)),
        active: widget(p.scrollbar, p.control, stroke(FOCUS_RING, p.accent)),
        open: widget(p.well, p.well, stroke(HAIRLINE, p.border)),
    };

    Style {
        override_text_style: None,
        override_font_id: None,
        override_text_valign: Some(Align::Center),
        text_styles,
        drag_value_text_style: TextStyle::Button,
        number_formatter: NumberFormatter::new(emath::format_with_decimals_in_range),
        wrap_mode: None,
        spacing: Spacing {
            item_spacing: vec2(SPACE_2, SPACE_2),
            window_margin: Margin::same(sizes.dialog_padding as i8),
            // The inner margin of a `TextEdit`: the padding of a field. Its
            // height is `interact_size.y`; the line of text is shorter.
            button_padding: vec2(SPACE_3, 0.0),
            menu_margin: Margin::same(SPACE_2 as i8),
            indent: 18.0,
            interact_size: vec2(40.0, sizes.control_height),
            slider_width: 100.0,
            slider_rail_height: 8.0,
            combo_width: 100.0,
            text_edit_width: 280.0,
            extra_text_line_spacing: 0.0,
            icon_width: 14.0,
            icon_width_inner: 8.0,
            icon_spacing: SPACE_3,
            default_area_size: vec2(600.0, 400.0),
            tooltip_width: 500.0,
            menu_width: 400.0,
            menu_spacing: 2.0,
            indent_ends_with_horizontal_line: false,
            combo_height: 200.0,
            // The bar of the mock: a handle of `scrollbar` that is always
            // visible, in a lane that takes its own room.
            scroll: ScrollStyle {
                floating: false,
                content_margin: Margin::ZERO,
                bar_width: SCROLLBAR_WIDTH,
                handle_min_length: 12.0,
                bar_inner_margin: 0.0,
                bar_outer_margin: 0.0,
                floating_width: 2.0,
                floating_allocated_width: 0.0,
                foreground_color: false,
                dormant_background_opacity: 0.0,
                active_background_opacity: 0.0,
                interact_background_opacity: 0.0,
                dormant_handle_opacity: 1.0,
                active_handle_opacity: 1.0,
                interact_handle_opacity: 1.0,
                fade: ScrollFadeStyle {
                    strength: 0.0,
                    size: 20.0,
                },
                kinetic: KineticScrollStyle {
                    decay_time: 0.5,
                    stop_distance: 0.5,
                    rubber_band: true,
                },
            },
        },
        interaction: Interaction {
            interact_radius: 5.0,
            resize_grab_radius_side: 3.0,
            resize_grab_radius_corner: 10.0,
            show_tooltips_only_when_still: true,
            tooltip_delay: 0.5,
            tooltip_grace_time: 0.2,
            selectable_labels: true,
            multi_widget_text_select: true,
        },
        visuals: Visuals {
            dark_mode: dark,
            text_options: TextOptions {
                // Replaced by the size that the graphics device allows.
                max_texture_side: 2048,
                color_transfer_function: if dark {
                    FontColorTransferFunction::DARK_MODE_DEFAULT
                } else {
                    FontColorTransferFunction::LIGHT_MODE_DEFAULT
                },
                font_hinting: true,
                subpixel_binning: true,
            },
            override_text_color: None,
            weak_text_alpha: 0.6,
            weak_text_color: Some(p.muted.to_color32()),
            widgets,
            selection: Selection {
                bg_fill: p.selected.to_color32(),
                // Also the outline of a focused `TextEdit`, and the colour of
                // the text that is selected in it.
                stroke: stroke(FOCUS_RING, p.accent),
            },
            ime_composition: ImeComposition {
                active_underline_stroke: stroke(FOCUS_RING, p.accent),
                inactive_underline_stroke: stroke(HAIRLINE, p.muted),
                // egui's own default on Windows: its other visuals put the
                // cursor in the wrong place for some IMEs.
                legacy_visuals: true,
            },
            hyperlink_color: p.accent_text.to_color32(),
            faint_bg_color: p.well.to_color32(),
            extreme_bg_color: p.field.to_color32(),
            text_edit_bg_color: Some(p.field.to_color32()),
            code: CodeVisuals {
                bg_color: p.well.to_color32(),
                stroke: Stroke::NONE,
                text_color: None,
                corner_radius: CornerRadius::same(1),
                margin: Margin {
                    left: 2,
                    right: 2,
                    top: -1,
                    bottom: -1,
                },
            },
            warn_fg_color: p.log_warn.to_color32(),
            error_fg_color: p.error.to_color32(),
            window_corner_radius: CornerRadius::same(RADIUS_LG as u8),
            window_shadow: shadow(p.shadow_dialog),
            window_fill: p.popup.to_color32(),
            window_stroke: stroke(HAIRLINE, p.border),
            window_highlight_topmost: true,
            menu_corner_radius: CornerRadius::same(RADIUS_LG as u8),
            panel_fill: p.surface.to_color32(),
            popup_shadow: shadow(p.shadow_popup),
            resize_corner_size: 12.0,
            text_cursor: TextCursorStyle {
                stroke: stroke(FOCUS_RING, p.text),
                preview: false,
                blink: true,
                on_duration: 0.5,
                off_duration: 0.5,
            },
            grid: GridStyle {
                striped: false,
                stripe_fill: None,
            },
            table: TableStyle {
                striped: false,
                stripe_fill: None,
                header_fill: Color32::TRANSPARENT,
                hovered_row_fill: None,
                selected_row_fill: None,
                outer_stroke: Stroke::NONE,
                corner_radius: CornerRadius::ZERO,
                header_stroke: Stroke::NONE,
                row_stroke: Stroke::NONE,
                column_stroke: Stroke::NONE,
                resize_stroke: None,
                cell_margin: Margin::symmetric(4, 2),
            },
            clip_rect_margin: 0.0,
            button_frame: true,
            collapsing_header_frame: false,
            indent_has_left_vline: true,
            striped: false,
            slider_trailing_fill: false,
            handle_shape: HandleShape::Rect { aspect_ratio: 0.75 },
            interact_cursor: None,
            image_loading_spinners: true,
            numeric_color_space: NumericColorSpace::GammaByte,
            disabled_alpha: 0.5,
        },
        // The mock has no transitions.
        animation_time: 0.0,
        hover_highlight: DelayedHighlight {
            delay: 0.0,
            easing: emath::easing::Easing::QuadraticIn,
        },
        #[cfg(debug_assertions)]
        debug: egui::style::DebugOptions {
            debug_on_hover: false,
            debug_on_hover_with_all_modifiers: false,
            hover_shows_next: false,
            show_expand_width: false,
            show_expand_height: false,
            show_resize: false,
            show_interactive_widgets: false,
            show_widget_hits: false,
            warn_if_rect_changes_id: false,
            consecutive_multipass_warning_cutoff: Some(3),
            show_unaligned: false,
            show_focused_widget: false,
        },
        explanation_tooltips: false,
        url_in_tooltip: false,
        always_scroll_the_only_direction: false,
        scroll_animation: ScrollAnimation {
            points_per_second: 1000.0,
            duration: Rangef::new(0.1, 0.3),
        },
    }
}
