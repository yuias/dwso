//! The fonts of the window with an egui context: what the default settings
//! cover, what a font that is not installed leaves, and that only a change of
//! a font setting installs again.
#![cfg(windows)]

use dwso::app::config::Gui;
use dwso::gui::font_files;
use dwso::gui::fonts::{self, FontState, STRONG};
use egui::{FontFamily, FontId};
use std::time::Instant;

const FAMILIES: [&str; 3] = ["interface", "strong", "log"];

fn family(name: &str) -> FontFamily {
    match name {
        "interface" => FontFamily::Proportional,
        "strong" => FontFamily::Name(STRONG.into()),
        _ => FontFamily::Monospace,
    }
}

fn has_glyphs(ctx: &egui::Context, name: &str, text: &str) -> bool {
    ctx.fonts_mut(|fonts| fonts.has_glyphs(&FontId::new(12.0, family(name)), text))
}

/// How many fonts egui was given on demand, beyond the installed ones.
fn discovered(ctx: &egui::Context) -> usize {
    ctx.fonts(|fonts| fonts.discovered_fonts().len())
}

#[test]
fn the_default_fonts_have_latin_at_once_and_japanese_when_it_is_needed() {
    let ctx = egui::Context::default();
    let started = Instant::now();
    let missing = fonts::install(&ctx, &Gui::default());
    let elapsed = started.elapsed();
    assert!(missing.is_empty(), "{missing:?}");
    eprintln!(
        "install: {elapsed:?}, {} bytes of font files held",
        fonts::held_bytes()
    );

    for name in FAMILIES {
        assert!(has_glyphs(&ctx, name, "Movies"), "{name}: Latin");
    }
    // Segoe UI and Consolas cover Latin, so no other file was read.
    assert_eq!(discovered(&ctx), 0, "a file was read for Latin text");

    if font_files::fallback_for('ダ').is_none() {
        eprintln!("skipped: this machine has no font for Japanese");
        return;
    }
    for name in FAMILIES {
        assert!(has_glyphs(&ctx, name, "ダウンロード"), "{name}: Japanese");
    }
    // One font file per family answers for all the characters.
    assert!(
        (1..=3).contains(&discovered(&ctx)),
        "{} fonts for one Japanese word",
        discovered(&ctx)
    );
}

#[test]
fn bold_japanese_uses_the_semibold_face_and_bold_latin_loads_nothing() {
    let (Some(bold), Some(regular), Some(_)) = (
        font_files::find("Yu Gothic UI", true),
        font_files::find("Yu Gothic UI", false),
        font_files::find("Segoe UI", true),
    ) else {
        eprintln!("skipped: Yu Gothic UI or Segoe UI is not installed");
        return;
    };
    let ctx = egui::Context::default();
    let gui = Gui {
        font_family: "Segoe UI".to_string(),
        ..Gui::default()
    };
    assert!(fonts::install(&ctx, &gui).is_empty());

    let discovered_names = |ctx: &egui::Context| -> Vec<String> {
        ctx.fonts(|fonts| {
            fonts
                .discovered_fonts()
                .iter()
                .map(|f| f.name.clone())
                .collect()
        })
    };
    // Segoe UI Semibold has Latin: the Japanese files stay unread.
    assert!(has_glyphs(&ctx, "strong", "Settings 0123"));
    assert!(discovered_names(&ctx).is_empty());

    assert!(has_glyphs(&ctx, "strong", "設定"));
    let named = |face: &font_files::FontFace| format!("{}#{}", face.path.display(), face.index);
    assert_eq!(discovered_names(&ctx), [named(&bold)]);
    let bytes = std::fs::read(&bold.path).unwrap();
    let font = skrifa::FontRef::from_index(&bytes, bold.index).unwrap();
    let weight = skrifa::MetadataProvider::attributes(&font).weight.value();
    assert_eq!(weight, 600.0, "{bold:?}");

    // The regular family still takes the regular face.
    assert!(has_glyphs(&ctx, "interface", "設定"));
    assert_eq!(discovered_names(&ctx), [named(&bold), named(&regular)]);

    // A chosen font that has Japanese in its own bold face keeps it: nothing
    // is asked for.
    let own = egui::Context::default();
    let gui = Gui {
        font_family: "Yu Gothic UI".to_string(),
        ..Gui::default()
    };
    assert!(fonts::install(&own, &gui).is_empty());
    assert!(has_glyphs(&own, "strong", "設定"));
    assert!(discovered_names(&own).is_empty());
}

#[test]
fn korean_is_found_through_windows_and_a_missing_glyph_is_a_box_not_a_stop() {
    let ctx = egui::Context::default();
    fonts::install(&ctx, &Gui::default());
    if font_files::fallback_for('한').is_none() {
        eprintln!("skipped: this machine has no font for Hangul");
        return;
    }
    assert!(has_glyphs(&ctx, "interface", "한국어"));
    // No font has it, and the text is still laid out.
    assert!(!has_glyphs(&ctx, "interface", "\u{10FFFD}"));
    ctx.fonts_mut(|fonts| {
        let galley = fonts.layout_no_wrap(
            "a\u{10FFFD}".to_string(),
            FontId::proportional(12.0),
            egui::Color32::WHITE,
        );
        assert!(galley.size().x > 0.0);
    });
}

#[test]
fn a_family_that_is_not_installed_is_named_once_and_the_text_still_has_glyphs() {
    let ctx = egui::Context::default();
    let gui = Gui {
        font_family: "No Such Family 7d2c".to_string(),
        log_font_family: " No Such Mono 7d2c ".to_string(),
        ..Gui::default()
    };
    let mut state = FontState::default();
    assert_eq!(
        state.sync(&ctx, &gui),
        Some(vec![
            "No Such Family 7d2c".to_string(),
            "No Such Mono 7d2c".to_string()
        ])
    );
    for name in FAMILIES {
        assert!(has_glyphs(&ctx, name, "Movies 0123"), "{name}");
    }

    // The same settings come with every snapshot and name nothing again.
    assert_eq!(state.sync(&ctx, &gui), None);
    // Nor does a change that is not a font: the size, or the density.
    let larger = Gui {
        font_size: 20,
        log_font_size: 9,
        density: "comfortable".to_string(),
        ..gui.clone()
    };
    assert_eq!(state.sync(&ctx, &larger), None);
    // Another name is installed, and named if it is missing too.
    let other = Gui {
        font_family: "Another Missing 7d2c".to_string(),
        ..larger
    };
    assert_eq!(
        state.sync(&ctx, &other),
        Some(vec![
            "Another Missing 7d2c".to_string(),
            "No Such Mono 7d2c".to_string()
        ])
    );
    // Empty names are the defaults and name nothing.
    assert_eq!(state.sync(&ctx, &Gui::default()), Some(Vec::new()));
}

#[test]
fn a_font_that_is_installed_is_used_and_not_named() {
    let message = font_files::message_font_family();
    let ctx = egui::Context::default();
    let gui = Gui {
        font_family: message.clone(),
        ..Gui::default()
    };
    assert!(fonts::install(&ctx, &gui).is_empty(), "{message}");
    assert!(has_glyphs(&ctx, "interface", "Movies"));
    // The family is listed, and each listed family can be installed.
    let listed = font_files::families();
    let name = listed
        .iter()
        .find(|name| font_files::find(name, false).is_some())
        .expect("a listed family with a file");
    let gui = Gui {
        log_font_family: name.clone(),
        ..Gui::default()
    };
    assert!(fonts::install(&ctx, &gui).is_empty(), "{name}");
}

#[test]
fn the_digits_of_the_default_interface_font_are_equally_wide() {
    let ctx = egui::Context::default();
    fonts::install(&ctx, &Gui::default());
    let id = FontId::proportional(12.0);
    let widths: Vec<f32> = ('0'..='9')
        .map(|c| ctx.fonts_mut(|fonts| fonts.glyph_width(&id, c)))
        .collect();
    let equal = widths.iter().all(|w| (*w - widths[0]).abs() < 1e-3);
    let message = font_files::message_font_family();
    if message == "Segoe UI" {
        assert!(equal, "the digits of Segoe UI differ: {widths:?}");
    } else if !equal {
        // The number columns of the list then need a fixed advance per digit.
        eprintln!("note: the digits of {message} differ in width: {widths:?}");
    }
}
