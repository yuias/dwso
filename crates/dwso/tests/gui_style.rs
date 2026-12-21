//! The program's mirror of `design/mock/tokens.css`: parity in both directions
//! for every token, both themes and both densities, the colours as egui shows
//! them, and the widths that the CSS writes in `ch` or in a column list. Each
//! check takes the CSS text as an argument, and a test below runs it on a
//! changed copy to show that it can fail.
#![cfg(windows)]

mod mock_css;

use dwso::app::config::Gui;
use dwso::gui::style::tokens::{
    CH, COLUMN_DOWNLOADED, COLUMN_ELAPSED, COLUMN_PROGRESS, COLUMN_REMAINING, COLUMN_RETRIES,
    COLUMN_SIZE, COLUMN_SPEED, DARK, FACT_LABEL_WIDTH, KEY_COLUMN_WIDTH, LIGHT, LOG_LEVEL_WIDTH,
    PERCENT_WIDTH, ROW_NOTES_WIDTH, SETTING_CARD_LABEL_WIDTH, SETTING_LABEL_WIDTH,
    SETTING_SLOT_WIDTH, SETTINGS_FOLDERS_WIDTH, SHARED, SPACE_4, Shared, Sizes, TEXT_MD,
};
use mock_css::{parse_oklch, parse_tokens, re, srgb, strip_css_comments};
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

    // The density block: the compact value is in `:root`, the comfortable one
    // replaces it. The thirteen are the same set in the program and in the CSS.
    let compact = token_sizes("compact").tokens();
    let comfortable = token_sizes("comfortable").tokens();
    for ((name, compact), (_, comfortable)) in compact.iter().zip(&comfortable) {
        mirrored.insert(name.to_string());
        for (block, map, value) in [
            (":root", &tokens.shared, compact),
            ("comfortable", &tokens.comfortable, comfortable),
        ] {
            match map.get(*name).and_then(|t| t.strip_suffix("px")) {
                Some(text) if text.parse().is_ok_and(|n| close(*value, n)) => {}
                found => problems.push(format!(
                    "--{name} in {block}: the mirror has {value}px, the CSS has {found:?}"
                )),
            }
        }
    }
    for name in tokens.comfortable.keys() {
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

    let comfortable = changed(&css, "--row-height: 26px;", "--row-height: 27px;");
    assert_caught(&parity(&comfortable), "--row-height in comfortable");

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
        "--row-height: 26px;",
        "--row-height: 26px; --extra-density: 3px;",
    );
    assert_caught(
        &parity(&extra_density),
        "--extra-density is in the density block",
    );

    let missing = changed(&css, "--selection-bar: 3px;", "");
    assert_caught(&parity(&missing), "--selection-bar, which is no token");
}

/// Every line height that holds text grows by the difference of the font
/// sizes, in both densities, and the log rows follow the log font alone.
#[test]
fn the_heights_that_hold_text_grow_with_the_font() {
    for density in ["compact", "comfortable"] {
        let base = token_sizes(density).tokens();
        for font_size in [8_u32, 12, 13, 20, 32] {
            let grown = Sizes::new(&gui(density, font_size, 12));
            let by = font_size as f32 - TEXT_MD;
            for ((name, base), (_, now)) in base.iter().zip(grown.tokens()) {
                let expected = if *name == "lower-height" {
                    *base
                } else {
                    base + by
                };
                assert_eq!(now, expected, "{density} {font_size} --{name}");
            }
            assert_eq!(grown.log_row_height, token_sizes(density).row_height);
        }
        let log = Sizes::new(&gui(density, 12, 20));
        assert_eq!(log.log_row_height, token_sizes(density).row_height + 8.0);
        assert_eq!(log.row_height, token_sizes(density).row_height);
    }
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

    // `--x-cols` of the list: the name takes the rest, then these.
    let main = mock_file("main.html");
    let columns = re(r#"--x-cols: minmax\(0, 1fr\)((?: \d+px)+)""#)
        .captures(&main)
        .expect("the list of main.html has --x-cols");
    let widths: Vec<f32> = columns[1]
        .split_whitespace()
        .map(|w| w.trim_end_matches("px").parse().unwrap())
        .collect();
    assert_eq!(
        widths,
        [
            COLUMN_SIZE,
            COLUMN_DOWNLOADED,
            COLUMN_PROGRESS,
            COLUMN_ELAPSED,
            COLUMN_REMAINING,
            COLUMN_SPEED,
            COLUMN_RETRIES
        ]
    );
}
