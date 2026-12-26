//! The line between the window and the engine. The window is a module of the
//! same crate, so the compiler cannot keep it from reaching into the queue, the
//! network or the files. This test reads the sources of `src/gui` instead: a
//! frame must never wait, so the window code may not await, block, lock or read
//! files, and it may name only the parts of the crate that are plain data or
//! pure helpers.

use regex::Regex;
use std::path::{Path, PathBuf};

/// Paths below `crate::` that the window may name. A path is allowed when it
/// is one of these or lies below one.
const ALLOWED: &[&str] = &[
    "ui::intent",
    "ui::snapshot",
    "ui::url_source",
    "ui::queue_view",
    "ui::session::AddSummary",
    "ui::settings_diff::SettingsError",
    "ui::settings_diff::SettingsTarget",
    "ui::settings_fields",
    "ui::command_i18n",
    // Only as data: its variants are shown, nothing is run.
    "ui::commands::CommandError",
    // The state type and the pure helpers.
    "ui::item_edit",
    "util::format",
    "util::i18n::Translator",
    "util::url_expansion",
    "util::url_input",
    "util::redact",
    // Configuration and referrer values are read as data.
    "app::config",
    "app::referrer",
    "download::task",
    "download::http_errors",
    "download::http_client::DownloadInfo",
    "gui",
];

/// What a frame must not do. Each pattern is matched in the source with the
/// comments removed.
const FORBIDDEN: &[(&str, &str)] = &[
    (r"\.\s*await\b", ".await"),
    (r"\bblock_on\b", "block_on"),
    (r"Mutex", "Mutex"),
    (r"RwLock", "RwLock"),
    (r"\.\s*lock\s*\(", ".lock("),
    (r"\btokio\s*::", "tokio::"),
    (r"\bstd\s*::\s*fs\b", "std::fs"),
    (r"\bhandle_command\b", "handle_command"),
    (r"\bapply_item_edit\b", "apply_item_edit"),
];

/// Files that are not scanned, with the reason. They run outside the event
/// loop or wait for something by their nature.
const EXEMPT: &[(&str, &str)] = &[
    (
        "run.rs",
        "starts and ends the window, before and after the event loop",
    ),
    (
        "surface.rs",
        "creates the painter, which waits for the graphics device",
    ),
    (
        "fonts.rs",
        "reads font files at the start, when a font setting changes and, from egui's provider, the first time a character needs another font",
    ),
    (
        "font_files.rs",
        "asks DirectWrite for font files, from fonts.rs and under the same conditions",
    ),
    (
        "view_state.rs",
        "reads and writes the saved window state at the start and at the exit",
    ),
];

/// Words that the TUI no longer holds: the queue logic lives in the session.
const TUI_FORBIDDEN: &[&str] = &["HttpClient", "enqueue(", "save_to_store", "delete_history"];

/// Replaces every comment by a space, keeping line breaks. Strings and
/// character literals are skipped as a whole, so `//` inside a URL does not
/// start a comment.
fn strip_comments(source: &str) -> String {
    let chars: Vec<char> = source.chars().collect();
    let mut out = String::with_capacity(source.len());
    let mut i = 0;
    while i < chars.len() {
        let c = chars[i];
        let next = chars.get(i + 1).copied();
        if c == '/' && next == Some('/') {
            while i < chars.len() && chars[i] != '\n' {
                i += 1;
            }
            out.push(' ');
        } else if c == '/' && next == Some('*') {
            let mut depth = 0;
            while i < chars.len() {
                if chars[i] == '/' && chars.get(i + 1) == Some(&'*') {
                    depth += 1;
                    i += 2;
                } else if chars[i] == '*' && chars.get(i + 1) == Some(&'/') {
                    depth -= 1;
                    i += 2;
                    if depth == 0 {
                        break;
                    }
                } else {
                    if chars[i] == '\n' {
                        out.push('\n');
                    }
                    i += 1;
                }
            }
            out.push(' ');
        } else if c == 'r'
            && matches!(next, Some('"' | '#'))
            && !out.ends_with(|p: char| p.is_alphanumeric() || p == '_')
        {
            // A raw string, which has no escapes: it ends at a quote followed by
            // as many `#` as it began with.
            let mut j = i + 1;
            while chars.get(j) == Some(&'#') {
                j += 1;
            }
            if chars.get(j) != Some(&'"') {
                out.push(c);
                i += 1;
                continue;
            }
            let hashes = j - i - 1;
            j += 1;
            while j < chars.len() {
                if chars[j] == '"' && (1..=hashes).all(|k| chars.get(j + k) == Some(&'#')) {
                    j += 1 + hashes;
                    break;
                }
                j += 1;
            }
            out.extend(&chars[i..j.min(chars.len())]);
            i = j;
        } else if c == '"' {
            let mut j = i + 1;
            while j < chars.len() && chars[j] != '"' {
                j += if chars[j] == '\\' { 2 } else { 1 };
            }
            let end = (j + 1).min(chars.len());
            out.extend(&chars[i..end]);
            i = end;
        } else if c == '\'' {
            // A character literal, unless it is a lifetime.
            let literal_end = match (next, chars.get(i + 2)) {
                (Some('\\'), _) => chars[i + 3..]
                    .iter()
                    .position(|&x| x == '\'')
                    .map(|p| i + 4 + p),
                (Some(_), Some('\'')) => Some(i + 3),
                _ => None,
            };
            let end = literal_end.unwrap_or(i + 1).min(chars.len());
            out.extend(&chars[i..end]);
            i = end;
        } else {
            out.push(c);
            i += 1;
        }
    }
    out
}

/// Reads the use tree that follows `crate::`, from `i`, and adds every path
/// that it names to `out`, without the `crate::`.
fn read_tree(s: &[char], mut i: usize, prefix: &str, out: &mut Vec<String>) -> usize {
    let skip = |mut i: usize| {
        while s.get(i).is_some_and(|c| c.is_whitespace()) {
            i += 1;
        }
        i
    };
    i = skip(i);
    if s.get(i) == Some(&'{') {
        i += 1;
        loop {
            i = skip(i);
            match s.get(i) {
                None => return i,
                Some('}') => return i + 1,
                Some(',') => i += 1,
                Some(_) => {
                    let before = i;
                    i = read_tree(s, i, prefix, out);
                    if i == before {
                        i += 1;
                    }
                }
            }
        }
    }
    let start = i;
    if s.get(i) == Some(&'*') {
        i += 1;
    } else {
        while s.get(i).is_some_and(|c| c.is_alphanumeric() || *c == '_') {
            i += 1;
        }
    }
    let segment: String = s[start..i].iter().collect();
    if segment.is_empty() {
        return i;
    }
    let path = match (prefix.is_empty(), segment.as_str()) {
        (_, "self") => prefix.to_string(),
        (true, _) => segment,
        (false, _) => format!("{prefix}::{segment}"),
    };
    let after = skip(i);
    if s.get(after) == Some(&':') && s.get(after + 1) == Some(&':') {
        return read_tree(s, after + 2, &path, out);
    }
    out.push(path);
    i
}

/// Every path below `crate::` in the source, with `use` groups spread out.
fn crate_paths(source: &str) -> Vec<String> {
    let chars: Vec<char> = source.chars().collect();
    let marker: Vec<char> = "crate::".chars().collect();
    let mut out = Vec::new();
    let mut i = 0;
    while i + marker.len() <= chars.len() {
        let here = chars[i..i + marker.len()] == marker[..];
        let word_start = i == 0 || !(chars[i - 1].is_alphanumeric() || "_$".contains(chars[i - 1]));
        if here && word_start {
            i = read_tree(&chars, i + marker.len(), "", &mut out);
        } else {
            i += 1;
        }
    }
    out
}

fn is_allowed(path: &str) -> bool {
    ALLOWED
        .iter()
        .any(|allowed| path == *allowed || path.starts_with(&format!("{allowed}::")))
}

/// What is wrong in one file of `src/gui`. `rel` is its path below `src/gui`,
/// with forward slashes.
fn gui_violations(rel: &str, source: &str) -> Vec<String> {
    if EXEMPT.iter().any(|(name, _)| *name == rel) {
        return Vec::new();
    }
    let code = strip_comments(source);
    let mut found = Vec::new();
    for path in crate_paths(&code) {
        if !is_allowed(&path) {
            found.push(format!("{rel}: crate::{path} is not allowed"));
        }
    }
    for (pattern, name) in FORBIDDEN {
        if Regex::new(pattern).unwrap().is_match(&code) {
            found.push(format!("{rel}: {name} is not allowed"));
        }
    }
    found
}

/// What is wrong in one file of `src/tui`.
fn tui_violations(rel: &str, source: &str) -> Vec<String> {
    let code = strip_comments(source);
    TUI_FORBIDDEN
        .iter()
        .filter(|word| code.contains(**word))
        .map(|word| format!("{rel}: {word} belongs to the session"))
        .collect()
}

/// The `.rs` files below `dir`, as paths relative to it with forward slashes.
fn rust_files(dir: &Path) -> Vec<(String, PathBuf)> {
    fn walk(base: &Path, dir: &Path, out: &mut Vec<(String, PathBuf)>) {
        for entry in std::fs::read_dir(dir).expect("read source directory") {
            let path = entry.expect("directory entry").path();
            if path.is_dir() {
                walk(base, &path, out);
            } else if path.extension().is_some_and(|e| e == "rs") {
                let rel = path.strip_prefix(base).unwrap();
                let rel: Vec<_> = rel.iter().map(|p| p.to_string_lossy()).collect();
                out.push((rel.join("/"), path.clone()));
            }
        }
    }
    let mut out = Vec::new();
    walk(dir, dir, &mut out);
    out
}

fn src(dir: &str) -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("src").join(dir)
}

#[test]
fn the_window_code_keeps_to_the_boundary() {
    let files = rust_files(&src("gui"));
    // A wrong path would scan nothing and pass.
    assert!(files.iter().any(|(rel, _)| rel == "view/mod.rs"));
    assert!(files.iter().any(|(rel, _)| rel == "host.rs"));

    let mut found = Vec::new();
    for (rel, path) in &files {
        let source = std::fs::read_to_string(path).expect("read source");
        found.extend(gui_violations(rel, &source));
    }
    assert!(
        found.is_empty(),
        "boundary violations:\n{}",
        found.join("\n")
    );
}

#[test]
fn the_tui_no_longer_holds_queue_logic() {
    let files = rust_files(&src("tui"));
    assert!(files.iter().any(|(rel, _)| rel == "app.rs"));

    let mut found = Vec::new();
    for (rel, path) in &files {
        let source = std::fs::read_to_string(path).expect("read source");
        found.extend(tui_violations(rel, &source));
    }
    assert!(
        found.is_empty(),
        "queue logic in the TUI:\n{}",
        found.join("\n")
    );
}

#[test]
fn a_crate_path_that_is_not_allowed_is_found_however_it_is_written() {
    let bad = |source: &str| gui_violations("view/mod.rs", source);
    assert_eq!(bad("use crate::app::state::AppState;").len(), 1);
    assert_eq!(bad("fn f() { crate::download::manager::go(); }").len(), 1);
    // A group hides the path from a search for `crate::ui::session`.
    assert_eq!(
        bad("use crate::ui::{intent::Intent, session::Session};"),
        ["view/mod.rs: crate::ui::session::Session is not allowed"]
    );
    assert_eq!(
        bad("use crate::{\n    ui::intent::Intent,\n    download::manager,\n};").len(),
        1
    );
    assert_eq!(bad("use crate::ui::*;").len(), 1);
    // A path below an allowed one is allowed; its neighbour is not.
    assert!(bad("use crate::ui::intent::{Intent, Notice};").is_empty());
    assert!(bad("use crate::ui::session::AddSummary;").is_empty());
    assert_eq!(bad("use crate::ui::session::Session;").len(), 1);
    assert_eq!(bad("use crate::ui::intentional::X;").len(), 1);
    assert!(bad("use crate::gui::view::{self, Frame};").is_empty());
    // A name that only ends in `crate` is not a crate path.
    assert!(bad("use other_crate::app::state::AppState;").is_empty());
}

#[test]
fn every_forbidden_word_is_found() {
    let samples = [
        "async fn f() { g().await; }",
        "fn f() { g()\n    .await; }",
        "fn f(r: &R) { r.block_on(g()); }",
        "use std::sync::Mutex;",
        "static S: std::sync::RwLock<u8> = x;",
        "fn f(m: &M) { m.lock().unwrap(); }",
        "use tokio::sync::mpsc;",
        "fn f() { std::fs::read(p); }",
        "fn f() { handle_command(c); }",
        "fn f() { apply_item_edit(s); }",
    ];
    assert_eq!(samples.len(), FORBIDDEN.len() + 1);
    for sample in samples {
        assert!(
            !gui_violations("view/mod.rs", sample).is_empty(),
            "not found: {sample}"
        );
    }
    assert!(gui_violations("view/mod.rs", "fn f() { let blocked = 1; }").is_empty());
}

#[test]
fn comments_are_not_scanned_and_strings_do_not_start_comments() {
    let source = concat!(
        "// tokio::spawn and .await\n",
        "//! crate::app::state is named here\n",
        "/* Mutex /* nested */ still a comment .lock( */\n",
        "fn f() {}\n",
    );
    assert!(gui_violations("host.rs", source).is_empty());
    // After a `//` inside a string, and after a quote in a character literal.
    let hidden = "fn f() { let u = \"https://x\"; let q = '\"'; g(); } use tokio::sync::mpsc;";
    assert_eq!(gui_violations("host.rs", hidden).len(), 1);
    let raw = "const S: &str = r#\"// \"quoted\"\"#; use tokio::sync::mpsc;";
    assert_eq!(gui_violations("host.rs", raw).len(), 1);
    // A lifetime is not the start of a character literal.
    let lifetime = "fn f<'a>(x: &'a str) -> &'a str { x } use tokio::sync::mpsc;";
    assert_eq!(gui_violations("host.rs", lifetime).len(), 1);
}

#[test]
fn only_the_listed_files_are_exempt() {
    let bad = "use tokio::sync::mpsc; use crate::app::state::AppState;";
    for (name, reason) in EXEMPT {
        assert!(!reason.is_empty());
        assert!(gui_violations(name, bad).is_empty(), "{name}");
    }
    // The name alone counts, not the file name in another directory.
    assert!(!gui_violations("view/run.rs", bad).is_empty());
    assert!(!gui_violations("drop_target.rs", bad).is_empty());
}

#[test]
fn the_tui_rule_finds_each_word() {
    for word in TUI_FORBIDDEN {
        let sample = format!("fn f() {{ x.{word}; }}");
        assert_eq!(tui_violations("app.rs", &sample).len(), 1, "{word}");
    }
    // A comment may still name them.
    assert!(tui_violations("app.rs", "// delete_history moved\nfn f() {}").is_empty());
}
