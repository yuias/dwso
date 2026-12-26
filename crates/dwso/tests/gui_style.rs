//! The program's mirror of `design/mock/tokens.css`: parity in both directions
//! for every token, both themes and both densities, the colours as egui shows
//! them, and the widths that the CSS writes in `ch` or in a column list. Each
//! check takes the CSS text as an argument, and a test below runs it on a
//! changed copy to show that it can fail.
//!
//! The same file checks the egui style that is built from the mirror, how the
//! window applies it, and the icons against the symbols of the gallery.
#![cfg(windows)]

mod mock_css;
mod offscreen;

use dwso::app::config::Gui;
use dwso::gui::icons::{self, Icon};
use dwso::gui::style::tokens::{
    CH, DARK, FACT_LABEL_WIDTH, KEY_COLUMN_WIDTH, LIGHT, LOG_LEVEL_WIDTH, LOG_ROW_HEIGHT,
    PERCENT_WIDTH, ROW_NOTES_WIDTH, SETTING_CARD_LABEL_WIDTH, SETTING_LABEL_WIDTH,
    SETTING_SLOT_WIDTH, SETTINGS_FOLDERS_WIDTH, SHARED, SPACE_4, Shared, Sizes, TEXT_MD,
};
use dwso::gui::style::{LookState, build};
use egui::{Color32, FontFamily, FontId, TextStyle, Theme};
use mock_css::{parse_oklch, parse_tokens, re, srgb, strip_css_comments};
use offscreen::OffscreenRenderer;
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::path::Path;

fn mock_file(name: &str) -> String {
    let path = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../design/mock")
        .join(name);
    fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()))
}

/// `css` with the first `from` replaced by `to`. Fails when `from` is absent,
/// so a self-test cannot pass on an unchanged copy.
fn changed(css: &str, from: &str, to: &str) -> String {
    assert!(css.contains(from), "the CSS has no `{from}`");
    css.replacen(from, to, 1)
}

fn close(mirror: f32, css: f64) -> bool {
    (f64::from(mirror) - css).abs() < 1e-5
}

fn gui(density: &str, font_size: u32, log_font_size: u32) -> Gui {
    Gui {
        density: density.to_string(),
        font_size,
        log_font_size,
        ..Gui::default()
    }
}

/// The sizes of a density at the font size that the tokens are written for.
fn token_sizes(density: &str) -> Sizes {
    Sizes::new(&gui(density, TEXT_MD as u32, TEXT_MD as u32))
}

/// `<x>px <y>px <blur>px <colour>`
fn shadow_parts(text: &str) -> Option<([i32; 3], &str)> {
    let caps = re(r"^(\d+)px (\d+)px (\d+)px (oklch\(.*\))$").captures(text)?;
    let size = |i: usize| caps[i].parse::<i32>().ok();
    Some(([size(1)?, size(2)?, size(3)?], caps.get(4)?.as_str()))
}

fn same_colour(mirror: [f32; 4], css: &str) -> bool {
    parse_oklch(css).is_ok_and(|css| {
        close(mirror[0], css.l)
            && close(mirror[1], css.c)
            && close(mirror[2], css.h)
            && close(mirror[3], css.alpha)
    })
}

fn lcha(colour: dwso::gui::style::colour::Oklch) -> [f32; 4] {
    [colour.l, colour.c, colour.h, colour.a]
}

/// Every value of the mirror equals its token, every token has a mirror, and
/// every mirror row names a token.
fn parity(css: &str) -> Vec<String> {
    let tokens = match parse_tokens(css) {
        Ok(tokens) => tokens,
        Err(problem) => return vec![problem],
    };
    let mut problems = Vec::new();

    let mut mirrored = BTreeSet::new();
    for (name, mirror) in SHARED {
        if !mirrored.insert(name.to_string()) {
            problems.push(format!("--{name} is mirrored twice"));
        }
        let Some(text) = tokens.shared.get(*name) else {
            problems.push(format!(
                "the mirror has a row for --{name}, which is no token"
            ));
            continue;
        };
        let equal = match *mirror {
            Shared::Px(px) => text
                .strip_suffix("px")
                .and_then(|n| n.parse().ok())
                .is_some_and(|n| close(px, n)),
            Shared::Weight(weight) => text.parse() == Ok(weight),
            Shared::Fonts(families) => {
                let stack: Vec<&str> = text
                    .split(',')
                    .map(|f| f.trim().trim_matches('\''))
                    .collect();
                stack.len() >= 2 && stack[..2] == families
            }
        };
        if !equal {
            problems.push(format!(
                "--{name}: the mirror has {mirror:?}, the CSS has {text}"
            ));
        }
    }

    // The comfortable value, the default, is in `:root`. The compact one replaces it
    // where the density block has the token, and is the same where it does not.
    let compact = token_sizes("compact").tokens();
    let comfortable = token_sizes("comfortable").tokens();
    for ((name, compact), (_, comfortable)) in compact.iter().zip(&comfortable) {
        mirrored.insert(name.to_string());
        for (block, map, value) in [
            (":root", &tokens.shared, comfortable),
            ("compact", &tokens.compact, compact),
        ] {
            let text = map.get(*name).or_else(|| tokens.shared.get(*name));
            match text.and_then(|t| t.strip_suffix("px")) {
                Some(text) if text.parse().is_ok_and(|n| close(*value, n)) => {}
                found => problems.push(format!(
                    "--{name} in {block}: the mirror has {value}px, the CSS has {found:?}"
                )),
            }
        }
    }
    for name in tokens.compact.keys() {
        if !compact.iter().any(|(sized, _)| sized == name) {
            problems.push(format!(
                "--{name} is in the density block and has no mirror"
            ));
        }
    }
    for name in tokens.shared.keys() {
        if !mirrored.contains(name) {
            problems.push(format!("--{name} has no mirror"));
        }
    }

    for (theme, palette, map) in [
        ("dark", &DARK, &tokens.dark),
        ("light", &LIGHT, &tokens.light),
    ] {
        let mut seen = BTreeSet::new();
        for (name, colour) in palette.colours() {
            seen.insert(name.clone());
            match map.get(&name) {
                Some(text) if same_colour(lcha(colour), text) => {}
                found => problems.push(format!(
                    "{theme} --{name}: the mirror has {colour:?}, the CSS has {found:?}"
                )),
            }
        }
        for (name, shadow) in palette.shadows() {
            seen.insert(name.clone());
            let equal =
                map.get(&name)
                    .and_then(|t| shadow_parts(t))
                    .is_some_and(|(offsets, colour)| {
                        offsets
                            == [
                                i32::from(shadow.x),
                                i32::from(shadow.y),
                                i32::from(shadow.blur),
                            ]
                            && same_colour(lcha(shadow.colour), colour)
                    });
            if !equal {
                problems.push(format!(
                    "{theme} --{name}: the mirror has {shadow:?}, the CSS has {:?}",
                    map.get(&name)
                ));
            }
        }
        for name in map.keys().filter(|name| !seen.contains(*name)) {
            problems.push(format!("{theme} --{name} has no mirror"));
        }
    }
    problems
}

/// `to_color32` of every colour, shadow colours too, is within 1 per channel of
/// the conversion of the CSS value by the mock's own code.
fn colours_agree(css: &str) -> Vec<String> {
    let tokens = parse_tokens(css).expect("tokens.css");
    let mut problems = Vec::new();
    for (theme, palette, map) in [
        ("dark", &DARK, &tokens.dark),
        ("light", &LIGHT, &tokens.light),
    ] {
        let colours = palette.colours().into_iter();
        let shadows = palette.shadows().into_iter().map(|(n, s)| (n, s.colour));
        for (name, colour) in colours.chain(shadows) {
            let text = map.get(&name).map(String::as_str).unwrap_or_default();
            let text = shadow_parts(text).map_or(text, |(_, colour)| colour);
            let Ok(css) = parse_oklch(text) else {
                problems.push(format!("{theme} --{name}: `{text}` is no colour"));
                continue;
            };
            let [r, g, b] = srgb(css).map(|v| (v * 255.0).round() as u8);
            let theirs = [r, g, b, (css.alpha * 255.0).round() as u8];
            let ours = colour.to_color32();
            // `Color32` holds premultiplied values; the same constructor turns
            // the mock's colour into that form.
            let theirs =
                egui::Color32::from_rgba_unmultiplied(theirs[0], theirs[1], theirs[2], theirs[3]);
            let within_one = ours
                .to_array()
                .into_iter()
                .zip(theirs.to_array())
                .all(|(a, b)| a.abs_diff(b) <= 1);
            if !within_one {
                problems.push(format!("{theme} --{name}: {ours:?} against {theirs:?}"));
            }
        }
    }
    problems
}

fn assert_clean(problems: Vec<String>) {
    assert!(problems.is_empty(), "{}", problems.join("\n"));
}

fn assert_caught(problems: &[String], needle: &str) {
    assert!(
        problems.iter().any(|p| p.contains(needle)),
        "no problem mentions `{needle}`: {problems:?}"
    );
}

#[test]
fn the_mirror_matches_tokens_css() {
    let css = mock_file("tokens.css");
    assert_clean(parity(&css));
    assert_clean(colours_agree(&css));
}

#[test]
fn parity_fails_on_a_changed_copy_of_the_css() {
    let css = mock_file("tokens.css");

    let size = changed(&css, "--space-3: 6px;", "--space-3: 7px;");
    assert_caught(&parity(&size), "--space-3");

    // The first `oklch(0.70 0.13 255)` is the accent of the dark theme.
    let hue = changed(&css, "oklch(0.70 0.13 255)", "oklch(0.70 0.13 250)");
    assert_caught(&parity(&hue), "dark --accent");
    assert_caught(&colours_agree(&hue), "dark --accent");

    let comfortable = changed(&css, "--row-height: 30px;", "--row-height: 31px;");
    assert_caught(&parity(&comfortable), "--row-height in :root");
    let compact = changed(&css, "--row-height: 22px;", "--row-height: 23px;");
    assert_caught(&parity(&compact), "--row-height in compact");

    let extra_size = changed(
        &css,
        "--space-1: 2px;",
        "--space-1: 2px; --extra-size: 3px;",
    );
    assert_caught(&parity(&extra_size), "--extra-size has no mirror");
    let extra_colour = changed(
        &css,
        "--frame: oklch(0.86 0 0);",
        "--frame: oklch(0.86 0 0); --extra-colour: oklch(0.5 0 0);",
    );
    assert_caught(&parity(&extra_colour), "light --extra-colour has no mirror");
    let extra_density = changed(
        &css,
        "--row-height: 22px;",
        "--row-height: 22px; --extra-density: 3px;",
    );
    assert_caught(
        &parity(&extra_density),
        "--extra-density is in the density block",
    );

    let missing = changed(&css, "--selection-bar: 3px;", "");
    assert_caught(&parity(&missing), "--selection-bar, which is no token");
}

/// The heights that hold a line of text.
const GROWING: [&str; 12] = [
    "menu-bar-height",
    "toolbar-height",
    "icon-btn-size",
    "control-height",
    "row-height",
    "header-height",
    "summary-height",
    "status-bar-height",
    "tab-height",
    "menu-item-height",
    "dialog-control-height",
    "dialog-button-height",
];

/// Every line height that holds text grows by the difference of the font
/// sizes, in both densities, but the menus are the same at 12 and at the
/// default of 13 and grow from there; paddings, gaps, widths and the lower pane keep
/// their values; and the log rows follow the log font alone, as far from
/// the density as from the interface font.
#[test]
fn the_heights_that_hold_text_grow_with_the_font() {
    for density in ["compact", "comfortable"] {
        let base = token_sizes(density).tokens();
        for font_size in [8_u32, 12, 13, 20, 32] {
            let grown = Sizes::new(&gui(density, font_size, 12));
            let by = font_size as f32 - TEXT_MD;
            let menu_by = if font_size > 12 { by - 1.0 } else { by };
            for ((name, base), (_, now)) in base.iter().zip(grown.tokens()) {
                let expected = if ["menu-bar-height", "menu-item-height"].contains(name) {
                    base + menu_by
                } else if GROWING.contains(name) {
                    base + by
                } else {
                    *base
                };
                assert_eq!(now, expected, "{density} {font_size} --{name}");
            }
            assert_eq!(
                grown.menu_bar_item_height,
                token_sizes(density).control_height + menu_by
            );
            assert_eq!(grown.log_row_height, LOG_ROW_HEIGHT);
        }
        let log = Sizes::new(&gui(density, 12, 20));
        assert_eq!(log.log_row_height, LOG_ROW_HEIGHT + 8.0);
        assert_eq!(log.tokens(), token_sizes(density).tokens());
    }
    assert!(GROWING.iter().all(|name| {
        token_sizes("compact")
            .tokens()
            .iter()
            .any(|(token, _)| token == name)
    }));
}

/// The text of a block of `css` with the selector `selector`.
fn block<'a>(css: &'a str, selector: &str) -> &'a str {
    let at = css
        .find(&format!("\n{selector} {{"))
        .unwrap_or_else(|| panic!("parts.css has no `{selector}`"));
    let start = css[at..].find('{').unwrap() + at;
    &css[start..start + css[start..].find('}').unwrap()]
}

#[test]
fn the_widths_in_ch_and_the_columns_of_the_list_are_the_mocks() {
    let parts = strip_css_comments(&mock_file("parts.css"));
    // Selector, the declaration in parts.css, the mirror and its count of `ch`
    // (the card's label column is that width less `--space-4`).
    let widths: [(&str, &str, f32, f32); 9] = [
        (
            ".progress-cell .percent",
            "min-width: 5ch",
            PERCENT_WIDTH,
            5.0,
        ),
        (".log-level", "width: 5ch", LOG_LEVEL_WIDTH, 5.0),
        (
            ".fact-grid",
            "grid-template-columns: 12ch ",
            FACT_LABEL_WIDTH,
            12.0,
        ),
        (
            ".key-row",
            "grid-template-columns: 15ch ",
            KEY_COLUMN_WIDTH,
            15.0,
        ),
        (
            ".setting",
            "grid-template-columns: 26ch ",
            SETTING_LABEL_WIDTH,
            26.0,
        ),
        (
            ".settings-card .setting",
            "grid-template-columns: calc(26ch - var(--space-4)) ",
            SETTING_CARD_LABEL_WIDTH,
            26.0,
        ),
        (".setting-slot", "width: 10ch", SETTING_SLOT_WIDTH, 10.0),
        (
            ".settings-folders",
            "grid-template-columns: 24ch ",
            SETTINGS_FOLDERS_WIDTH,
            24.0,
        ),
        (
            ".row-notes[data-size='list']",
            "flex: 0 0 22ch",
            ROW_NOTES_WIDTH,
            22.0,
        ),
    ];
    for (selector, declaration, mirror, count) in widths {
        assert!(
            block(&parts, selector).contains(declaration),
            "{selector} no longer has `{declaration}`"
        );
        let less = if declaration.contains("calc") {
            SPACE_4
        } else {
            0.0
        };
        assert_eq!(mirror, count * CH - less, "{selector}");
    }
    // Every width in `ch` has a row above, except the page column of the index.
    let blocks_with_ch: BTreeMap<_, _> = re(r"(?s)\n([^{}\n]+) \{([^{}]*)\}")
        .captures_iter(&parts)
        .filter(|caps| re(r"\d\s*ch\b").is_match(&caps[2]))
        .map(|caps| (caps[1].to_string(), caps[2].to_string()))
        .collect();
    let known: BTreeSet<&str> = widths
        .iter()
        .map(|w| w.0)
        .chain([".index-row .index-page"])
        .collect();
    let found: BTreeSet<&str> = blocks_with_ch.keys().map(String::as_str).collect();
    assert_eq!(
        found, known,
        "a width in ch has no mirror, or a mirror has no width"
    );

    // `--x-cols` of the list: the name takes the rest, then the seven tokens of
    // the density, which `parity` compares with the mirror.
    let main = mock_file("main.html");
    let columns = re(r#"--x-cols: minmax\(0, 1fr\)((?: var\(--col-[a-z]+\))+)""#)
        .captures(&main)
        .expect("the list of main.html has --x-cols");
    let names: Vec<&str> = columns[1]
        .split_whitespace()
        .map(|name| name.trim_start_matches("var(--").trim_end_matches(')'))
        .collect();
    let tokens = token_sizes("comfortable").tokens();
    let columns: Vec<&str> = tokens
        .iter()
        .map(|(name, _)| *name)
        .filter(|name| name.starts_with("col-"))
        .collect();
    assert_eq!(
        names, columns,
        "the list of main.html names the columns in the order of the mirror"
    );
    assert_eq!(names.len(), 7);
}

// ------------------------------------------------------------- the style

fn palette(theme: Theme) -> &'static dwso::gui::style::tokens::Palette {
    match theme {
        Theme::Dark => &DARK,
        Theme::Light => &LIGHT,
    }
}

fn without_rust_comments(source: &str) -> String {
    let mut out = String::new();
    let mut rest = source;
    while let Some(at) = rest.find("//") {
        out.push_str(&rest[..at]);
        rest = rest[at..].find('\n').map_or("", |end| &rest[at + end..]);
    }
    out.push_str(rest);
    mock_css::strip_comments(&out, "/*", "*/")
}

/// Every `..base` that ends a struct literal, as the text from the dots on. A
/// rest pattern (`{ a, .. }`) and a range (`0..3`) are not updates.
fn struct_updates(source: &str) -> Vec<String> {
    let chars: Vec<char> = source.chars().collect();
    let mut found = Vec::new();
    for at in 0..chars.len().saturating_sub(1) {
        if chars[at] != '.' || chars[at + 1] != '.' || (at > 0 && chars[at - 1] == '.') {
            continue;
        }
        let before = chars[..at].iter().rev().find(|c| !c.is_whitespace());
        let after = chars[at + 2..].iter().find(|c| !c.is_whitespace());
        if matches!(before, Some(',' | '{'))
            && after.is_some_and(|c| !matches!(c, '}' | '=' | ')' | ']' | ','))
        {
            found.push(chars[at..].iter().take(24).collect());
        }
    }
    found
}

#[test]
fn the_style_is_written_out_in_full_with_no_struct_update() {
    let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("src/gui/style/mod.rs");
    let source = without_rust_comments(&fs::read_to_string(path).expect("the style source"));
    assert!(source.contains("Style {"), "the scan reads the wrong file");
    assert_eq!(struct_updates(&source), Vec::<String>::new());

    for source in [
        "Visuals { dark_mode: true, ..Default::default() }",
        "Visuals { dark_mode: true, ..Visuals::dark() }",
        "Spacing {\n    indent: 1.0,\n    ..base\n}",
    ] {
        assert_eq!(struct_updates(source).len(), 1, "{source}");
    }
    for source in [
        "let Spacing { indent, .. } = s;",
        "for i in 0..3 {}",
        "a[..2]",
    ] {
        assert_eq!(struct_updates(source), Vec::<String>::new(), "{source}");
    }
}

#[test]
fn the_fills_of_panels_and_popups_come_from_the_palette_in_both_themes() {
    for theme in [Theme::Dark, Theme::Light] {
        let p = palette(theme);
        let style = build(theme, &token_sizes("compact"), TEXT_MD);
        let visuals = &style.visuals;
        assert_eq!(visuals.dark_mode, theme == Theme::Dark);
        assert_eq!(visuals.panel_fill, p.surface.to_color32(), "{theme:?}");
        assert_eq!(visuals.window_fill, p.popup.to_color32(), "{theme:?}");
        assert_eq!(visuals.text_edit_bg_color, Some(p.field.to_color32()));
        assert_eq!(
            visuals.widgets.noninteractive.fg_stroke.color,
            p.text.to_color32()
        );
        assert_eq!(
            visuals.window_shadow.color,
            p.shadow_dialog.colour.to_color32()
        );
        assert_eq!(visuals.popup_shadow.offset, [0, 8]);
    }
}

fn gui_of(theme: &str, density: &str, font_size: u32) -> Gui {
    Gui {
        theme: theme.to_string(),
        ..gui(density, font_size, 12)
    }
}

/// What a pass of the context shows for the panel fill.
fn panel_fill(ctx: &egui::Context, system: Option<Theme>) -> Color32 {
    let mut seen = Color32::PLACEHOLDER;
    let input = egui::RawInput {
        system_theme: system,
        ..egui::RawInput::default()
    };
    pass(ctx, input, |ui| seen = ui.visuals().panel_fill);
    seen
}

/// One pass of the context. The textures that it made are dropped: a delta
/// that is not handled panics in a debug build.
fn pass(ctx: &egui::Context, input: egui::RawInput, run: impl FnMut(&mut egui::Ui)) {
    ctx.run_ui(input, run).textures_delta.clear();
}

#[test]
fn the_look_follows_the_settings_and_the_windows_theme_without_building_each_frame() {
    let ctx = egui::Context::default();
    let mut state = LookState::new();
    let system = gui_of("system", "compact", 12);
    assert!(state.update(&ctx, &system, None));
    let dark_style = ctx.style_of(Theme::Dark);
    let built =
        |ctx: &egui::Context| std::sync::Arc::ptr_eq(&ctx.style_of(Theme::Dark), &dark_style);

    // The same input, however often it comes, builds nothing and changes nothing.
    for _ in 0..3 {
        assert!(!state.update(&ctx, &system, None));
        assert!(!state.update(&ctx, &system, Some(Theme::Dark)));
    }
    assert!(built(&ctx));
    assert_eq!(panel_fill(&ctx, None), DARK.surface.to_color32());

    // Windows changes its theme: the look follows at once, with no new style.
    assert!(state.update(&ctx, &system, Some(Theme::Light)));
    assert!(std::ptr::eq(state.look().palette, &LIGHT));
    assert!(built(&ctx));
    assert_eq!(
        panel_fill(&ctx, Some(Theme::Light)),
        LIGHT.surface.to_color32()
    );

    // A theme that the settings fix does not follow Windows.
    let pinned = gui_of("dark", "compact", 12);
    assert!(state.update(&ctx, &pinned, Some(Theme::Light)));
    assert!(!state.update(&ctx, &pinned, Some(Theme::Dark)));
    assert!(!state.update(&ctx, &pinned, Some(Theme::Light)));
    assert_eq!(
        panel_fill(&ctx, Some(Theme::Light)),
        DARK.surface.to_color32()
    );

    // The density and the font size build both styles again, and only they do.
    assert!(state.update(&ctx, &gui_of("dark", "comfortable", 12), None));
    assert!(!built(&ctx));
    let comfortable = ctx.style_of(Theme::Dark);
    assert_eq!(comfortable.spacing.interact_size.y, 28.0);
    assert!(state.update(&ctx, &gui_of("dark", "comfortable", 20), None));
    let large = ctx.style_of(Theme::Light);
    assert_eq!(large.spacing.interact_size.y, 36.0);
    assert_eq!(large.text_styles[&TextStyle::Body].size, 20.0);
    assert_eq!(large.text_styles[&TextStyle::Small].size, 19.0);
    assert_eq!(large.text_styles[&TextStyle::Heading].size, 22.0);
    // The log font does not touch the styles, only the sizes of the look.
    let before = ctx.style_of(Theme::Light);
    let mut log = gui_of("dark", "comfortable", 20);
    log.log_font_size = 16;
    assert!(state.update(&ctx, &log, None));
    assert!(std::sync::Arc::ptr_eq(&ctx.style_of(Theme::Light), &before));
    assert_eq!(state.look().sizes.log_row_height, LOG_ROW_HEIGHT + 4.0);
}

/// The sizes that the look gives with the fonts of the window installed, the
/// height of a single-line `TextEdit` and one line of each text style.
fn measured(gui: &Gui) -> (Sizes, f32, f32, f32, f32) {
    let ctx = egui::Context::default();
    // The fonts of the window, not egui's own: their lines are higher.
    dwso::gui::fonts::install(&ctx, gui);
    let mut state = LookState::new();
    state.update(&ctx, gui, None);
    let mut height = 0.0;
    let mut text = String::from("Ag");
    for _ in 0..2 {
        let input = egui::RawInput {
            screen_rect: Some(egui::Rect::from_min_size(
                egui::Pos2::ZERO,
                egui::vec2(400.0, 300.0),
            )),
            ..egui::RawInput::default()
        };
        pass(&ctx, input, |ui| {
            height = ui.add(egui::TextEdit::singleline(&mut text)).rect.height();
        });
    }
    let line = |family, size| ctx.fonts_mut(|fonts| fonts.row_height(&FontId::new(size, family)));
    (
        state.look().sizes,
        height,
        line(FontFamily::Proportional, gui.font_size()),
        line(FontFamily::Proportional, gui.font_size() + 2.0),
        line(FontFamily::Monospace, gui.log_font_size()),
    )
}

/// A line of text fits in every height that holds one, at the smallest, the
/// default and the largest font size, in both densities, with the fonts that
/// the window installs by default.
#[test]
fn a_line_of_text_fits_the_heights_that_hold_it_at_every_font_size() {
    for density in ["compact", "comfortable"] {
        for size in [8_u32, 12, 13, 16, 31, 32] {
            let gui = gui_of("dark", density, size);
            let tokens = Sizes::new(&gui);
            let (sizes, field, body, heading, log) = measured(&Gui {
                log_font_size: size,
                ..gui
            });
            let holders = [
                ("menu bar", sizes.menu_bar_height),
                ("menu bar item", sizes.menu_bar_item_height),
                ("control", sizes.control_height),
                ("row", sizes.row_height),
                ("header", sizes.header_height),
                ("summary", sizes.summary_height),
                ("status bar", sizes.status_bar_height),
                ("tab", sizes.tab_height),
                ("menu item", sizes.menu_item_height),
                ("dialog control", sizes.dialog_control_height),
                ("dialog button", sizes.dialog_button_height),
            ];
            for (name, height) in holders {
                assert!(
                    body <= height,
                    "{density} {size}: a line of {body} in a {name} of {height}"
                );
            }
            assert!(
                heading <= sizes.dialog_control_height,
                "{density} {size}: title {heading}"
            );
            assert!(
                log <= sizes.log_row_height,
                "{density} {size}: log line {log}"
            );
            // The field is as high as the look says, not higher, so a
            // dialog row and a bar keep their sizes.
            assert_eq!(field, sizes.control_height, "{density} {size}: a TextEdit");
            // A height is the token's own unless the line is higher than it:
            // 16 gives the 4 points that the font size adds, and only the
            // largest sizes need more.
            for ((name, height), (_, token)) in holders.into_iter().zip([
                ("menu bar", tokens.menu_bar_height),
                ("menu bar item", tokens.menu_bar_item_height),
                ("control", tokens.control_height),
                ("row", tokens.row_height),
                ("header", tokens.header_height),
                ("summary", tokens.summary_height),
                ("status bar", tokens.status_bar_height),
                ("tab", tokens.tab_height),
                ("menu item", tokens.menu_item_height),
                ("dialog control", tokens.dialog_control_height),
                ("dialog button", tokens.dialog_button_height),
            ]) {
                // A dialog's title shares the height of its fields.
                let line = if name == "dialog control" {
                    body.max(heading)
                } else {
                    body
                };
                let expected = if line > token { line.ceil() } else { token };
                assert_eq!(height, expected, "{density} {size}: the {name}");
            }
            if size == 16 {
                assert_eq!(
                    sizes.row_height,
                    Sizes::new(&gui_of("dark", density, 12)).row_height + 4.0
                );
            }
        }
    }
}

// ------------------------------------------------------------- the icons

/// The symbols of the sprite in `gallery.html`: id and content.
fn symbols(html: &str) -> Vec<(String, String)> {
    re(r#"(?s)<symbol id="(i-[a-z-]+)" viewBox="0 0 16 16">(.*?)</symbol>"#)
        .captures_iter(html)
        .map(|caps| (caps[1].to_string(), caps[2].to_string()))
        .collect()
}

/// The symbols of the gallery and the icons of the program are the same, in
/// both directions, with the same text.
fn icon_problems(html: &str) -> Vec<String> {
    let mut problems = Vec::new();
    let symbols = symbols(html);
    for icon in Icon::ALL {
        match symbols.iter().find(|(id, _)| id == icon.id()) {
            None => problems.push(format!("{} has no symbol in the gallery", icon.id())),
            Some((_, body)) if body != icon.body() => {
                problems.push(format!("{} differs from its symbol", icon.id()));
            }
            Some(_) => {}
        }
    }
    for (id, _) in &symbols {
        if !Icon::ALL.iter().any(|icon| icon.id() == id) {
            problems.push(format!("{id} has no icon"));
        }
    }
    problems
}

#[test]
fn the_icons_are_the_symbols_of_the_gallery() {
    let html = mock_file("gallery.html");
    assert_clean(icon_problems(&html));
    assert_eq!(symbols(&html).len(), Icon::ALL.len());

    let first = Icon::ALL[0];
    let moved = changed(&html, first.body(), &first.body().replace("M8 3", "M8 4"));
    assert_caught(&icon_problems(&moved), "differs from its symbol");
    let extra = changed(
        &html,
        "</defs>",
        r#"<symbol id="i-extra" viewBox="0 0 16 16"><path d="M1 1h2"/></symbol></defs>"#,
    );
    assert_caught(&icon_problems(&extra), "i-extra has no icon");
    let removed = changed(
        &html,
        &format!(r#"<symbol id="{}""#, first.id()),
        "<symbol id=\"x\"",
    );
    assert_caught(&icon_problems(&removed), "has no symbol in the gallery");
}

#[test]
fn every_icon_draws_something_at_16_and_32_px_and_one_texture_serves_each_size() {
    for icon in Icon::ALL {
        let mut counts = Vec::new();
        for px in [16_u32, 32] {
            let mask = icons::mask(icon, px);
            assert_eq!([mask.width(), mask.height()], [px as usize; 2]);
            let drawn = mask.pixels().iter().filter(|p| p.a() > 0).count();
            assert!(drawn >= 8, "{} draws {drawn} pixels at {px}", icon.id());
            // A mask is white, so that the tint of the paint call is the colour.
            assert!(
                mask.pixels()
                    .iter()
                    .all(|p| p.r() == p.a() && p.g() == p.a() && p.b() == p.a())
            );
            counts.push(drawn);
        }
        assert!(counts[1] > counts[0], "{}: {counts:?}", icon.id());
    }

    let ctx = egui::Context::default();
    let a = icons::texture(&ctx, Icon::Add, 16);
    assert_eq!(icons::texture(&ctx, Icon::Add, 16).id(), a.id());
    assert_ne!(icons::texture(&ctx, Icon::Add, 32).id(), a.id());
    assert_ne!(icons::texture(&ctx, Icon::Close, 16).id(), a.id());

    // The icon of the window is the symbol in one colour.
    let accent = DARK.accent.to_color32();
    let rgba = icons::rgba(Icon::Downloading, 32, accent);
    assert_eq!(rgba.len(), 32 * 32 * 4);
    let [red, green, blue, _] = accent.to_srgba_unmultiplied();
    let shown: Vec<_> = rgba.chunks(4).filter(|p| p[3] > 0).collect();
    assert!(shown.len() >= 16);
    assert!(shown.iter().all(|p| p[..3] == [red, green, blue]));
}

/// Draws every icon at 16 and 32 px in both themes into
/// `target/gui-view/icons.png` and checks that each cell shows its icon.
#[test]
fn the_icon_sheet_shows_every_icon_in_both_themes() {
    const CELL: f32 = 44.0;
    const PANEL: f32 = 104.0;
    let (width, height) = (CELL * Icon::ALL.len() as f32, PANEL * 2.0);
    let renderer = OffscreenRenderer::new().expect("the off-screen test needs a DX12 adapter");
    let mut harness = egui_kittest::Harness::builder()
        .with_size((width, height))
        .renderer(renderer.clone())
        .build_ui(|ui| {
            for (row, theme) in [Theme::Dark, Theme::Light].into_iter().enumerate() {
                let p = palette(theme);
                let top = row as f32 * PANEL;
                let panel =
                    egui::Rect::from_min_size(egui::pos2(0.0, top), egui::vec2(width, PANEL));
                ui.painter().rect_filled(panel, 0.0, p.surface.to_color32());
                for (i, icon) in Icon::ALL.into_iter().enumerate() {
                    for (line, size) in [(0.0, 16.0), (1.0, 32.0)] {
                        let at = egui::pos2(i as f32 * CELL + 6.0, top + 12.0 + line * 44.0);
                        let rect = egui::Rect::from_min_size(at, egui::Vec2::splat(size));
                        icons::paint(ui.painter(), icon, rect, p.text.to_color32());
                    }
                }
            }
        });
    harness.run();
    let image = renderer.draw(&harness).expect("draw");
    assert_eq!((image.width as f32, image.height as f32), (width, height));
    assert!(image.distinct_colours() > 8);

    let pixel = |x: u32, y: u32| {
        let at = ((y * image.width + x) * 4) as usize;
        [image.rgba[at], image.rgba[at + 1], image.rgba[at + 2]]
    };
    for (row, theme) in [Theme::Dark, Theme::Light].into_iter().enumerate() {
        let p = palette(theme);
        let [r, g, b, _] = p.surface.to_color32().to_srgba_unmultiplied();
        for i in 0..Icon::ALL.len() as u32 {
            for (line, size) in [(0_u32, 16_u32), (1, 32)] {
                let (x0, y0) = (i * 44 + 6, row as u32 * 104 + 12 + line * 44);
                let marked = (0..size)
                    .flat_map(|dy| (0..size).map(move |dx| (dx, dy)))
                    .filter(|(dx, dy)| pixel(x0 + dx, y0 + dy) != [r, g, b])
                    .count();
                assert!(
                    marked >= 8,
                    "{theme:?} {i} at {size}: {marked} pixels differ from the panel"
                );
            }
        }
    }
    let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target/gui-view/icons.png");
    image.save_png(&path).expect("write the image");
}
