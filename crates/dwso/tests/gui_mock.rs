//! Text checks of the GUI mock in `design/mock/`. They read the files as text,
//! with no browser and no fonts. Each check is a function over text that
//! returns its problems, so a test below can run it on a bad sample and show
//! that it fails.
//!
//! The mock is built page by page. `PENDING_*` lists what no page uses yet: a
//! listed item must be unused, and an unlisted item must be used, so a list can
//! only shrink as pages are added.

use regex::Regex;
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::path::{Path, PathBuf};

/// The requests of the window to the core, as `snake_case` names in the order of
/// the `Intent` enum (the `[keybindings]` actions are named the same way). A control
/// names the request it sends in `data-intent`.
const INTENTS: &[&str] = &[
    "select_folder",
    "focus",
    "add",
    "register",
    "preview",
    "toggle",
    "retry",
    "delete",
    "undo_delete",
    "reorder",
    "change_folder",
    "edit_items",
    "open_folder",
    "resume_all",
    "pause_all",
    "start_folder",
    "stop_folder",
    "delete_folder_tasks",
    "clear_history",
    "set_max_concurrent",
    "open_settings",
    "apply_settings",
    "create_folder",
    "delete_folder",
    "reload_config",
    "reload_scripts",
    "quit",
];

/// Intents that no control sends, each with the reason.
const NO_CONTROL: &[(&str, &str)] = &[(
    "focus",
    "sent when the selection changes; the rows are the controls",
)];

/// Intents that no page has a control for yet.
const PENDING_INTENTS: &[&str] = &[
    "apply_settings",
    "delete_folder",
    "reload_config",
    "reload_scripts",
];

/// Roles of a control that stays in the window and sends no intent.
const UI_ROLES: &[&str] = &[
    "menu",
    "dialog",
    "tab",
    "field",
    "check",
    "choice",
    "selection",
    "splitter",
    "scroll",
    "view",
    "copy",
    "close",
];

/// Classes that react to input, besides `button`, `input`, `select` and
/// `textarea`. A new interactive class is added here.
const CONTROL_CLASSES: &[&str] = &[
    "menu-bar-item",
    "menu-item",
    "folder-row",
    "list-row",
    "tab",
    "splitter",
    "check",
    "column-edge",
];

/// States that no page links yet. `<page>` is the default state of a page in
/// both themes; `<page>#<key>` is every non-default value of that key in both
/// themes.
const PENDING_STATES: &[&str] = &[
    "settings.html",
    "settings.html#density",
    "settings.html#tab",
    "settings.html#state",
];

/// The regions of the main window, as the class of the element that holds each.
const MAIN_REGIONS: &[&str] = &[
    "menu-bar",
    "toolbar",
    "tree-pane",
    "summary",
    "list",
    "details",
    "log-pane",
    "status-bar",
];

/// Keys of `main.html` that no page draws yet. None of their values may be used.
const PENDING_MAIN_KEYS: &[&str] = &[];

/// Tokens that no file reads yet.
const PENDING_TOKENS: &[&str] = &["settings-height", "settings-width", "well"];

const REQUIRED_SHARED: &str = "font-ui font-log text-sm text-md text-lg leading-md \
    weight-regular weight-strong space-1 space-2 space-3 space-4 space-5 space-6 \
    radius-sm radius-md radius-lg hairline focus-ring selection-bar page-width page-height \
    window-min-width window-min-height menu-bar-height toolbar-height icon-btn-size icon-size \
    control-height number-box-width row-height header-height summary-height \
    status-bar-height tab-height tree-width lower-height splitter-size progress-height \
    scrollbar-width check-size menu-item-height menu-width dialog-width dialog-wide-width \
    dialog-padding dialog-control-height dialog-button-height settings-width settings-height";

/// The size tokens that the density "comfortable" may write again: the heights of
/// rows, bars and controls. Text sizes, spacing and colours stay as they are.
const COMFORTABLE_TOKENS: &[&str] = &[
    "menu-bar-height",
    "toolbar-height",
    "icon-btn-size",
    "control-height",
    "row-height",
    "header-height",
    "summary-height",
    "status-bar-height",
    "tab-height",
    "lower-height",
    "menu-item-height",
    "dialog-control-height",
    "dialog-button-height",
];

const REQUIRED_COLOURS: &str = "frame chrome surface field well popup control selected \
    drop-target line border input-border scrollbar progress-track text muted faint accent \
    accent-text on-accent status-pending status-downloading status-paused status-completed \
    status-error status-deleted log-info log-warn log-error error error-soft hover press \
    scrim shadow-popup shadow-dialog";

/// Tokens that are translucent; every other colour is opaque.
const ALPHA_TOKENS: &[&str] = &["hover", "press", "scrim", "shadow-popup", "shadow-dialog"];
const SHADOW_TOKENS: &[&str] = &["shadow-popup", "shadow-dialog"];

/// Colours with no hue.
const NEUTRAL_TOKENS: &str = "frame chrome surface field well popup control line border \
    input-border scrollbar progress-track text muted faint status-pending log-info";

/// Colours that make up the one accent: they share its hue.
const ACCENT_TOKENS: &str = "selected drop-target accent accent-text";

const STATUSES: &[&str] = &[
    "status-pending",
    "status-downloading",
    "status-paused",
    "status-completed",
    "status-error",
    "status-deleted",
];
const LOG_LEVELS: &[&str] = &["log-info", "log-warn", "log-error"];

// ---------------------------------------------------------------- files

fn mock_dir() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("..")
        .join("..")
        .join("design")
        .join("mock")
}

struct Files {
    css: Vec<(String, String)>,
    html: Vec<(String, String)>,
    js: Vec<(String, String)>,
}

fn read_files() -> Files {
    let dir = mock_dir();
    let mut files = Files {
        css: Vec::new(),
        html: Vec::new(),
        js: Vec::new(),
    };
    let entries = fs::read_dir(&dir).unwrap_or_else(|e| panic!("{}: {e}", dir.display()));
    for entry in entries {
        let path = entry.expect("directory entry").path();
        let name = path.file_name().unwrap().to_string_lossy().into_owned();
        let target = match path.extension().and_then(|e| e.to_str()) {
            Some("css") => &mut files.css,
            Some("html") => &mut files.html,
            Some("js") => &mut files.js,
            _ => continue,
        };
        let text = fs::read_to_string(&path).unwrap_or_else(|e| panic!("{name}: {e}"));
        target.push((name, text));
    }
    files.css.sort();
    files.html.sort();
    files.js.sort();
    files
}

fn tokens_css() -> String {
    let path = mock_dir().join("tokens.css");
    fs::read_to_string(&path).unwrap_or_else(|e| panic!("{}: {e}", path.display()))
}

fn re(pattern: &str) -> Regex {
    Regex::new(pattern).unwrap_or_else(|e| panic!("{pattern}: {e}"))
}

fn strip_comments(text: &str, open: &str, close: &str) -> String {
    let mut out = String::new();
    let mut rest = text;
    while let Some(start) = rest.find(open) {
        out.push_str(&rest[..start]);
        match rest[start..].find(close) {
            Some(end) => rest = &rest[start + end + close.len()..],
            None => return out,
        }
    }
    out.push_str(rest);
    out
}

fn strip_css_comments(css: &str) -> String {
    strip_comments(css, "/*", "*/")
}

fn strip_html_comments(html: &str) -> String {
    strip_comments(html, "<!--", "-->")
}

// ---------------------------------------------------------------- tokens

#[derive(Default)]
struct Tokens {
    shared: BTreeMap<String, String>,
    dark: BTreeMap<String, String>,
    light: BTreeMap<String, String>,
    /// The sizes of the density "comfortable", which replace the ones of `shared`.
    comfortable: BTreeMap<String, String>,
}

/// `tokens.css` has four blocks and holds only `--name: value;` lines.
fn parse_tokens(css: &str) -> Result<Tokens, String> {
    let css = strip_css_comments(css);
    let block = re(r"(?s)([^{}]+)\{([^{}]*)\}");
    let declaration = re(r"^--([a-z0-9-]+)\s*:\s*(.+)$");
    let mut tokens = Tokens::default();
    let mut seen_blocks = BTreeSet::new();
    for caps in block.captures_iter(&css) {
        let selector = caps[1].trim().replace('"', "'");
        let target = match selector.as_str() {
            ":root" => &mut tokens.shared,
            ":root[data-theme='dark']" => &mut tokens.dark,
            ":root[data-theme='light']" => &mut tokens.light,
            ":root[data-density='comfortable']" => &mut tokens.comfortable,
            other => return Err(format!("tokens.css has an unexpected block `{other}`")),
        };
        if !seen_blocks.insert(selector.clone()) {
            return Err(format!("tokens.css has two blocks `{selector}`"));
        }
        for line in caps[2].split(';').map(str::trim).filter(|l| !l.is_empty()) {
            let Some(d) = declaration.captures(line) else {
                return Err(format!(
                    "tokens.css: `{line}` is not a `--name: value` line"
                ));
            };
            if target
                .insert(d[1].to_string(), d[2].trim().to_string())
                .is_some()
            {
                return Err(format!(
                    "tokens.css declares --{} twice in `{selector}`",
                    &d[1]
                ));
            }
        }
    }
    if block.replace_all(&css, "").trim() != "" {
        return Err("tokens.css has text outside its blocks".to_string());
    }
    if seen_blocks.len() != 4 {
        return Err("tokens.css needs the blocks :root, dark, light and comfortable".to_string());
    }
    Ok(tokens)
}

// ---------------------------------------------------------------- colour

#[derive(Clone, Copy, Debug)]
struct Oklch {
    l: f64,
    c: f64,
    h: f64,
    alpha: f64,
}

type Rgb = [f64; 3];

fn parse_oklch(text: &str) -> Result<Oklch, String> {
    let pattern = re(r"^oklch\(\s*([0-9.]+)\s+([0-9.]+)\s+([0-9.]+)\s*(?:/\s*([0-9.]+)\s*)?\)$");
    let caps = pattern
        .captures(text.trim())
        .ok_or_else(|| format!("`{text}` is not oklch(L C H) or oklch(L C H / A)"))?;
    let number = |i: usize| -> Result<f64, String> {
        caps[i]
            .parse()
            .map_err(|_| format!("`{}` in `{text}` is not a number", &caps[i]))
    };
    Ok(Oklch {
        l: number(1)?,
        c: number(2)?,
        h: number(3)?,
        alpha: if caps.get(4).is_some() {
            number(4)?
        } else {
            1.0
        },
    })
}

/// The colour of a token: either `oklch(...)` or a shadow `<x>px <y>px <blur>px oklch(...)`.
fn parse_colour_token(name: &str, value: &str) -> Result<Oklch, String> {
    if SHADOW_TOKENS.contains(&name) {
        let shadow = re(r"^(\d+)px (\d+)px (\d+)px (oklch\(.*\))$");
        let caps = shadow.captures(value).ok_or_else(|| {
            format!("--{name}: `{value}` is not <x>px <y>px <blur>px oklch(...) in whole px")
        })?;
        return parse_oklch(&caps[4]);
    }
    parse_oklch(value)
}

fn linear_rgb(c: Oklch) -> [f64; 3] {
    let a = c.c * c.h.to_radians().cos();
    let b = c.c * c.h.to_radians().sin();
    let l = (c.l + 0.396_337_777_4 * a + 0.215_803_757_3 * b).powi(3);
    let m = (c.l - 0.105_561_345_8 * a - 0.063_854_172_8 * b).powi(3);
    let s = (c.l - 0.089_484_177_5 * a - 1.291_485_548_0 * b).powi(3);
    [
        4.076_741_662_1 * l - 3.307_711_591_3 * m + 0.230_969_929_2 * s,
        -1.268_438_004_6 * l + 2.609_757_401_1 * m - 0.341_319_396_5 * s,
        -0.004_196_086_3 * l - 0.703_418_614_7 * m + 1.707_614_701_0 * s,
    ]
}

fn in_gamut(c: Oklch) -> bool {
    linear_rgb(c).iter().all(|v| (-0.0005..=1.0005).contains(v))
}

fn encode(v: f64) -> f64 {
    let v = v.clamp(0.0, 1.0);
    if v <= 0.003_130_8 {
        12.92 * v
    } else {
        1.055 * v.powf(1.0 / 2.4) - 0.055
    }
}

fn decode(v: f64) -> f64 {
    if v <= 0.040_45 {
        v / 12.92
    } else {
        ((v + 0.055) / 1.055).powf(2.4)
    }
}

/// Gamma-encoded sRGB, which is the space in which a browser and egui blend.
fn srgb(c: Oklch) -> Rgb {
    linear_rgb(c).map(encode)
}

/// `overlay` with its alpha over an opaque `base`, blended in encoded sRGB.
fn blend(overlay: Oklch, base: Rgb) -> Rgb {
    let top = srgb(overlay);
    [0, 1, 2].map(|i| top[i] * overlay.alpha + base[i] * (1.0 - overlay.alpha))
}

fn luminance(rgb: Rgb) -> f64 {
    let [r, g, b] = rgb.map(decode);
    0.2126 * r + 0.7152 * g + 0.0722 * b
}

fn contrast(a: Rgb, b: Rgb) -> f64 {
    let (hi, lo) = (
        luminance(a).max(luminance(b)),
        luminance(a).min(luminance(b)),
    );
    (hi + 0.05) / (lo + 0.05)
}

fn oklab(rgb: Rgb) -> [f64; 3] {
    let [r, g, b] = rgb.map(decode);
    let l = (0.412_221_470_8 * r + 0.536_332_536_3 * g + 0.051_445_992_9 * b).cbrt();
    let m = (0.211_903_498_2 * r + 0.680_699_545_1 * g + 0.107_396_956_6 * b).cbrt();
    let s = (0.088_302_461_9 * r + 0.281_718_837_6 * g + 0.629_978_700_5 * b).cbrt();
    [
        0.210_454_255_3 * l + 0.793_617_785_0 * m - 0.004_072_046_8 * s,
        1.977_998_495_1 * l - 2.428_592_205_0 * m + 0.450_593_709_9 * s,
        0.025_904_037_1 * l + 0.782_771_766_2 * m - 0.808_675_766_0 * s,
    ]
}

/// Distance in OKLab, where 0.02 is the smallest step the eye separates on a flat fill.
fn distance(a: Rgb, b: Rgb) -> f64 {
    let (a, b) = (oklab(a), oklab(b));
    ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt()
}

/// The colours of one theme, resolved.
struct Palette<'a> {
    theme: &'a str,
    colours: BTreeMap<String, Oklch>,
}

impl Palette<'_> {
    fn rgb(&self, name: &str) -> Rgb {
        srgb(self.colours[name])
    }

    /// The translucent `overlay` token over the opaque `base` token.
    fn over(&self, overlay: &str, base: &str) -> Rgb {
        blend(self.colours[overlay], self.rgb(base))
    }
}

// ------------------------------------------------------- token checks

/// Structure of `tokens.css`: complete, whole px, colours inside sRGB, alpha only
/// where allowed, the same colour tokens in both themes.
fn token_problems(css: &str) -> Vec<String> {
    let tokens = match parse_tokens(css) {
        Ok(tokens) => tokens,
        Err(problem) => return vec![problem],
    };
    let mut problems = Vec::new();

    for name in REQUIRED_SHARED.split_whitespace() {
        if !tokens.shared.contains_key(name) {
            problems.push(format!("--{name} is missing from :root"));
        }
    }
    let fractional = re(r"\d*\.\d+px");
    for (name, value) in &tokens.shared {
        if value.contains("oklch(") {
            problems.push(format!("--{name}: :root holds no colour"));
        }
        if fractional.is_match(value) {
            problems.push(format!("--{name}: `{value}` is not whole px"));
        }
        if !name.starts_with("font-") && !name.starts_with("weight-") && !value.ends_with("px") {
            problems.push(format!("--{name}: `{value}` is not a size in px"));
        }
    }

    if tokens.comfortable.is_empty() {
        problems.push("the comfortable block holds no token".to_string());
    }
    let whole_px = re(r"^(\d+)px$");
    let px_value = |value: &str| -> Option<u32> {
        whole_px
            .captures(value)
            .and_then(|caps| caps[1].parse().ok())
    };
    for (name, value) in &tokens.comfortable {
        if !COMFORTABLE_TOKENS.contains(&name.as_str()) {
            problems.push(format!(
                "comfortable: --{name} is not a size that the density may change"
            ));
            continue;
        }
        let Some(compact) = tokens.shared.get(name) else {
            problems.push(format!("comfortable: --{name} is not in :root"));
            continue;
        };
        match (px_value(value), px_value(compact)) {
            (Some(comfortable), Some(compact_px)) if comfortable < compact_px => {
                problems.push(format!(
                    "comfortable: --{name} is {value}, less than the compact {compact}"
                ));
            }
            (Some(_), _) => {}
            (None, _) => problems.push(format!("comfortable: --{name}: `{value}` is not whole px")),
        }
    }
    // A part must fit in the bar or pane that holds it, in either density.
    for (density, changed) in [
        ("compact", None),
        ("comfortable", Some(&tokens.comfortable)),
    ] {
        let size = |name: &str| {
            changed
                .and_then(|map| map.get(name))
                .or_else(|| tokens.shared.get(name))
                .and_then(|value| px_value(value))
        };
        for (inner, outer, strictly_inside) in [
            ("control-height", "header-height", false),
            ("control-height", "menu-bar-height", false),
            ("icon-btn-size", "toolbar-height", true),
        ] {
            if let (Some(a), Some(b)) = (size(inner), size(outer))
                && (a > b || (strictly_inside && a == b))
            {
                problems.push(format!(
                    "{density}: --{inner} ({a}px) does not fit in --{outer} ({b}px)"
                ));
            }
        }
    }

    let dark_names: BTreeSet<_> = tokens.dark.keys().collect();
    let light_names: BTreeSet<_> = tokens.light.keys().collect();
    for name in dark_names.symmetric_difference(&light_names) {
        problems.push(format!("--{name} is in only one theme"));
    }
    for (theme, map) in [("dark", &tokens.dark), ("light", &tokens.light)] {
        for name in REQUIRED_COLOURS.split_whitespace() {
            if !map.contains_key(name) {
                problems.push(format!("{theme}: --{name} is missing"));
            }
        }
        for (name, value) in map {
            if tokens.shared.contains_key(name) {
                problems.push(format!("{theme}: --{name} is also in :root"));
            }
            match parse_colour_token(name, value) {
                Err(problem) => problems.push(format!("{theme}: {problem}")),
                Ok(colour) => {
                    if !in_gamut(colour) {
                        problems.push(format!("{theme}: --{name} is outside sRGB"));
                    }
                    let translucent = colour.alpha < 1.0;
                    if translucent != ALPHA_TOKENS.contains(&name.as_str()) {
                        problems.push(format!(
                            "{theme}: --{name} must be {}",
                            if translucent { "opaque" } else { "translucent" }
                        ));
                    }
                }
            }
        }
    }
    problems
}

/// The contrast floors and the separation of states, per theme.
fn colour_problems(css: &str) -> Vec<String> {
    let tokens = match parse_tokens(css) {
        Ok(tokens) => tokens,
        Err(problem) => return vec![problem],
    };
    let mut problems = Vec::new();
    for (theme, map) in [("dark", &tokens.dark), ("light", &tokens.light)] {
        let mut colours = BTreeMap::new();
        for (name, value) in map {
            match parse_colour_token(name, value) {
                Ok(colour) => {
                    colours.insert(name.clone(), colour);
                }
                Err(problem) => problems.push(format!("{theme}: {problem}")),
            }
        }
        if let Some(missing) = REQUIRED_COLOURS
            .split_whitespace()
            .find(|name| !colours.contains_key(*name))
        {
            problems.push(format!("{theme}: --{missing} is missing"));
            continue;
        }
        let palette = Palette { theme, colours };
        palette_rules(&palette, &mut problems);
    }
    problems
}

fn palette_rules(p: &Palette<'_>, problems: &mut Vec<String>) {
    let theme = p.theme;
    macro_rules! need {
        ($what:expr, $fg:expr, $bg:expr, $floor:expr $(,)?) => {{
            let ratio = contrast($fg, $bg);
            if ratio < $floor {
                problems.push(format!(
                    "{theme}: {} has contrast {ratio:.2}, needs {}",
                    $what, $floor
                ));
            }
        }};
    }
    macro_rules! differ {
        ($what:expr, $a:expr, $b:expr, $floor:expr $(,)?) => {{
            let d = distance($a, $b);
            if d < $floor {
                problems.push(format!(
                    "{theme}: {} differ by {d:.3}, need {}",
                    $what, $floor
                ));
            }
        }};
    }

    // Rows and flat controls take the hover overlay; a selected row takes none, so
    // its text keeps its contrast. A drop target is an opaque row fill.
    let hovered = ["field", "surface", "chrome", "popup", "well", "control"];
    let pressed = ["chrome", "popup", "control"];
    let mut text_on: Vec<(String, Rgb)> = Vec::new();
    for base in [
        "field",
        "surface",
        "chrome",
        "well",
        "popup",
        "control",
        "selected",
        "drop-target",
    ] {
        text_on.push((base.to_string(), p.rgb(base)));
    }
    for base in hovered {
        text_on.push((format!("{base} + hover"), p.over("hover", base)));
    }
    for base in pressed {
        text_on.push((format!("{base} + press"), p.over("press", base)));
    }
    for (name, bg) in &text_on {
        need!(format!("--text on {name}"), p.rgb("text"), *bg, 4.5);
    }

    // Secondary and accent text are drawn on every surface, including hovered and
    // pressed ones (a menu shortcut key, an unselected tab). The one exception is
    // the pressed face of a button, which carries its label in the text colour only.
    for (name, bg) in text_on.iter().filter(|(name, _)| name != "control + press") {
        need!(format!("--muted on {name}"), p.rgb("muted"), *bg, 4.5);
        need!(
            format!("--accent-text on {name}"),
            p.rgb("accent-text"),
            *bg,
            4.5
        );
    }
    // The status, log and error colours are also text. They appear in the list, the
    // panes, menus, dialog cards and selected rows, not on buttons or folder rows.
    let status_on: Vec<(String, Rgb)> = text_on
        .iter()
        .filter(|(name, _)| {
            !name.contains("press")
                && !name.starts_with("control")
                && !name.starts_with("well +")
                && name != "drop-target"
        })
        .cloned()
        .collect();
    for token in STATUSES.iter().chain(LOG_LEVELS).chain(&["error"]) {
        for (name, bg) in &status_on {
            need!(format!("--{token} on {name}"), p.rgb(token), *bg, 4.5);
        }
    }
    for token in ["text", "muted", "error", "status-error"] {
        need!(
            &format!("--{token} on error-soft"),
            p.rgb(token),
            p.rgb("error-soft"),
            4.5,
        );
    }
    need!(
        "--on-accent on accent",
        p.rgb("on-accent"),
        p.rgb("accent"),
        4.5
    );

    // Graphics: icons use text and muted; these are the rest.
    let fields_sit_on = ["field", "surface", "chrome", "well", "popup", "control"];
    for base in fields_sit_on {
        need!(
            format!("--input-border on {base}"),
            p.rgb("input-border"),
            p.rgb(base),
            3.0
        );
        need!(
            format!("--accent on {base}"),
            p.rgb("accent"),
            p.rgb(base),
            3.0
        );
        // Disabled text is the one text that is exempt from 4.5; it keeps 3:1.
        need!(
            format!("--faint on {base}"),
            p.rgb("faint"),
            p.rgb(base),
            3.0
        );
    }
    need!(
        "--accent on selected",
        p.rgb("accent"),
        p.rgb("selected"),
        3.0
    );
    for base in ["field", "surface"] {
        need!(
            format!("--scrollbar on {base}"),
            p.rgb("scrollbar"),
            p.rgb(base),
            3.0
        );
        need!(
            &format!("--accent on {base} + hover"),
            p.rgb("accent"),
            p.over("hover", base),
            3.0,
        );
    }
    need!(
        "--accent on progress-track",
        p.rgb("accent"),
        p.rgb("progress-track"),
        3.0
    );

    // States must differ from each other and from the rest.
    for group in [STATUSES, LOG_LEVELS] {
        for (i, a) in group.iter().enumerate() {
            for b in &group[i + 1..] {
                differ!(format!("--{a} and --{b}"), p.rgb(a), p.rgb(b), 0.08);
            }
        }
    }
    for base in ["field", "surface"] {
        let hover = p.over("hover", base);
        differ!(
            format!("selected and {base} + hover"),
            p.rgb("selected"),
            hover,
            0.05
        );
        differ!(
            format!("selected and {base}"),
            p.rgb("selected"),
            p.rgb(base),
            0.08
        );
        differ!(
            format!("{base} and {base} + hover"),
            p.rgb(base),
            hover,
            0.03
        );
        let (hover_step, press_step) = (
            distance(p.rgb(base), hover),
            distance(p.rgb(base), p.over("press", base)),
        );
        if press_step <= hover_step {
            problems.push(format!(
                "{theme}: press on {base} is not stronger than hover"
            ));
        }
    }
    differ!(
        "drop-target and surface",
        p.rgb("drop-target"),
        p.rgb("surface"),
        0.05
    );
    differ!(
        "drop-target and selected",
        p.rgb("drop-target"),
        p.rgb("selected"),
        0.04
    );
    for (a, b) in [
        ("field", "surface"),
        ("surface", "chrome"),
        ("popup", "well"),
        ("well", "control"),
    ] {
        let step = (p.colours[a].l - p.colours[b].l).abs();
        if step < 0.02 - 1e-9 {
            problems.push(format!(
                "{theme}: --{a} and --{b} are {step:.3} apart in lightness, need 0.02"
            ));
        }
    }

    for name in NEUTRAL_TOKENS.split_whitespace() {
        if p.colours[name].c != 0.0 {
            problems.push(format!("{theme}: --{name} must have no chroma"));
        }
    }
    let accent_hue = p.colours["accent"].h;
    for name in ACCENT_TOKENS.split_whitespace() {
        if (p.colours[name].h - accent_hue).abs() > 0.5 {
            problems.push(format!("{theme}: --{name} must have the hue of --accent"));
        }
    }
}

// ----------------------------------------------------- literal checks

/// Declarations of a stylesheet, without its selectors.
fn declaration_bodies(css: &str) -> Vec<String> {
    re(r"\{([^{}]*)\}")
        .captures_iter(&strip_css_comments(css))
        .map(|c| c[1].to_string())
        .collect()
}

fn colour_literal() -> Regex {
    re(r"(?i)#[0-9a-f]{3,8}\b|\b(?:rgba?|hsla?|hwb|oklch|oklab|lab|lch|color)\(")
}

/// In markup a `#` is mostly a fragment (`href="#add"`), so a hex colour is looked
/// for only in the attributes that take a colour.
fn markup_colour_literal() -> Regex {
    re(
        r#"(?i)\b(?:rgba?|hsla?|hwb|oklch|oklab|lab|lch|color)\(|\b(?:fill|stroke|color|stop-color|flood-color|style|background)\s*=\s*"[^"]*#[0-9a-f]{3,8}\b"#,
    )
}

/// The `<n>px` values in `text`.
fn px_literals(text: &str) -> Vec<String> {
    re(r"(?:^|[^\w.-])(-?\d*\.?\d+px)\b")
        .captures_iter(text)
        .map(|c| c[1].to_string())
        .collect()
}

/// A stylesheet other than `tokens.css` holds no colour and no px value.
fn css_literal_problems(name: &str, css: &str) -> Vec<String> {
    let colour = colour_literal();
    let mut problems = Vec::new();
    for body in declaration_bodies(css) {
        for found in colour.find_iter(&body) {
            problems.push(format!(
                "{name}: colour `{}` outside tokens.css",
                found.as_str()
            ));
        }
        for found in px_literals(&body) {
            problems.push(format!("{name}: size `{found}` outside tokens.css"));
        }
    }
    problems
}

const STYLE_GEOMETRY: &[&str] = &["left", "top", "right", "bottom", "width", "height"];

/// A page holds no colour, and px only in a `style` attribute for content geometry
/// (`left`, `top`, `right`, `bottom`, `width`, `height`, and local `--x-*` variables).
fn html_literal_problems(name: &str, html: &str) -> Vec<String> {
    let html = strip_html_comments(html);
    let mut problems = Vec::new();

    let style_block = re(r"(?s)<style[^>]*>(.*?)</style>");
    for caps in style_block.captures_iter(&html) {
        problems.extend(css_literal_problems(name, &format!("x {{{}}}", &caps[1])));
    }
    let html = style_block.replace_all(&html, "");
    let html = re(r"(?s)<script[^>]*>.*?</script>").replace_all(&html, "");

    let style_attr = re(r#"\sstyle\s*=\s*"([^"]*)""#);
    for caps in style_attr.captures_iter(&html) {
        for declaration in caps[1].split(';').map(str::trim).filter(|d| !d.is_empty()) {
            let property = declaration.split(':').next().unwrap_or("").trim();
            if !STYLE_GEOMETRY.contains(&property) && !property.starts_with("--x-") {
                problems.push(format!(
                    "{name}: style property `{property}` is not content geometry"
                ));
            }
        }
    }
    let rest = style_attr.replace_all(&html, "");
    for found in markup_colour_literal().find_iter(&rest) {
        problems.push(format!("{name}: colour `{}` in the markup", found.as_str()));
    }
    for caps in style_attr.captures_iter(&html) {
        for found in colour_literal().find_iter(&caps[1]) {
            problems.push(format!(
                "{name}: colour `{}` in a style attribute",
                found.as_str()
            ));
        }
    }
    for found in px_literals(&rest) {
        problems.push(format!("{name}: size `{found}` in the markup"));
    }
    problems
}

fn var_names(text: &str) -> BTreeSet<String> {
    re(r"var\(\s*--([a-z0-9-]+)")
        .captures_iter(text)
        .map(|c| c[1].to_string())
        .collect()
}

/// Names read through `var()` in a stylesheet or a page, without the declarations of
/// the tokens themselves.
fn css_html_var_names(files: &Files) -> BTreeSet<String> {
    let mut names = BTreeSet::new();
    for (name, text) in &files.css {
        if name != "tokens.css" {
            names.extend(var_names(&strip_css_comments(text)));
        }
    }
    for (_, text) in &files.html {
        names.extend(var_names(&strip_html_comments(text)));
    }
    names
}

fn js_token_names(js: &str) -> BTreeSet<String> {
    re(r#"['"`]--([a-z0-9-]+)['"`]"#)
        .captures_iter(js)
        .map(|c| c[1].to_string())
        .collect()
}

/// Every `var()` names a token, or a local `--x-*` variable.
fn unknown_var_problems(
    name: &str,
    names: &BTreeSet<String>,
    known: &BTreeSet<String>,
) -> Vec<String> {
    names
        .iter()
        .filter(|n| !known.contains(*n) && !n.starts_with("x-"))
        .map(|n| format!("{name}: var(--{n}) names no token"))
        .collect()
}

/// Links, fonts and scripts stay on the file system.
fn link_problems(name: &str, text: &str) -> Vec<String> {
    let mut problems = Vec::new();
    let scheme = re(r"^(?:[a-zA-Z][a-zA-Z0-9+.-]*:|/)");
    let mut check = |kind: &str, target: &str| {
        let target = target.trim();
        if scheme.is_match(target) {
            problems.push(format!("{name}: {kind} `{target}` is not a relative link"));
        }
    };
    let attribute = re(r#"(?i)\b(?:href|src|action|poster)\s*=\s*"([^"]*)""#);
    for caps in attribute.captures_iter(text) {
        check("link", &caps[1]);
    }
    let url_fn = re(r#"url\(\s*['"]?([^'")]*)"#);
    for caps in url_fn.captures_iter(text) {
        check("url()", &caps[1]);
    }
    let import = re(r#"@import\s+['"]([^'"]*)"#);
    for caps in import.captures_iter(text) {
        check("@import", &caps[1]);
    }
    for banned in [
        "fetch(",
        "XMLHttpRequest",
        "WebSocket",
        "EventSource",
        "sendBeacon",
        "import(",
        "type=\"module\"",
    ] {
        if text.contains(banned) {
            problems.push(format!(
                "{name}: uses `{banned}`, which needs more than the file system"
            ));
        }
    }
    problems
}

// ---------------------------------------------------- PENDING lists

/// For each item, how many of its `total` requirements are met. A listed item
/// must have none met; an unlisted item must have all met.
fn pending_problems(
    kind: &str,
    items: &BTreeMap<String, (usize, usize)>,
    pending: &[&str],
) -> Vec<String> {
    let mut problems = Vec::new();
    for (item, &(have, total)) in items {
        let listed = pending.contains(&item.as_str());
        if listed && have > 0 {
            problems.push(format!(
                "{kind} {item} is used ({have} of {total}); remove it from the PENDING list"
            ));
        }
        if !listed && have < total {
            problems.push(format!(
                "{kind} {item} is missing ({have} of {total}) and is not in the PENDING list"
            ));
        }
    }
    for item in pending {
        if !items.contains_key(*item) {
            problems.push(format!("PENDING lists {kind} {item}, which does not exist"));
        }
    }
    problems
}

fn token_items(tokens: &Tokens, used: &BTreeSet<String>) -> BTreeMap<String, (usize, usize)> {
    tokens
        .shared
        .keys()
        .chain(tokens.dark.keys())
        .map(|name| (name.clone(), (usize::from(used.contains(name)), 1)))
        .collect()
}

// ------------------------------------------------------------ states

type StateTable = BTreeMap<String, BTreeMap<String, Vec<String>>>;

/// The table between the markers of `mock.js`, which is JSON.
fn parse_states(js: &str) -> Result<StateTable, String> {
    let start = js
        .find("const STATES = ")
        .ok_or("mock.js has no `const STATES = `")?;
    let end = js[start..]
        .find("// END STATES")
        .ok_or("mock.js has no `// END STATES` marker")?;
    let body = js[start + "const STATES = ".len()..start + end].trim();
    let body = body.strip_suffix(';').unwrap_or(body);
    let table: StateTable =
        serde_json::from_str(body).map_err(|e| format!("the state table is not JSON: {e}"))?;

    let word = re(r"^[a-z0-9-]+$");
    let themes = table.get("*").and_then(|keys| keys.get("theme"));
    if themes.map(Vec::as_slice) != Some(&["dark".to_string(), "light".to_string()][..]) {
        return Err("\"*\" must hold theme: [\"dark\", \"light\"]".to_string());
    }
    let densities = table.get("*").and_then(|keys| keys.get("density"));
    if densities.map(Vec::as_slice) != Some(&["compact".to_string(), "comfortable".to_string()][..])
    {
        return Err("\"*\" must hold density: [\"compact\", \"comfortable\"]".to_string());
    }
    for (page, keys) in &table {
        if page != "*" && !page.ends_with(".html") {
            return Err(format!("`{page}` is not a page name"));
        }
        for (key, values) in keys {
            if page != "*" && table["*"].contains_key(key) {
                return Err(format!("{page}: key `{key}` is also a key of \"*\""));
            }
            let unique: BTreeSet<_> = values.iter().collect();
            if !word.is_match(key) || values.is_empty() || unique.len() != values.len() {
                return Err(format!("{page}: key `{key}` needs unique values"));
            }
            if let Some(bad) = values.iter().find(|v| !word.is_match(v)) {
                return Err(format!(
                    "{page}: value `{bad}` of `{key}` is not lowercase words"
                ));
            }
        }
    }
    Ok(table)
}

/// Links of `index.html` as (page, parameters).
fn index_links(index: &str) -> Vec<(String, BTreeMap<String, String>)> {
    re(r#"(?i)\bhref\s*=\s*"([^"]*)""#)
        .captures_iter(&strip_html_comments(index))
        .filter_map(|caps| {
            let (path, fragment) = caps[1].split_once('#')?;
            let page = path.rsplit('/').next()?.to_string();
            let params = fragment
                .split('&')
                .filter_map(|pair| pair.split_once('='))
                .map(|(k, v)| (k.to_string(), v.to_string()))
                .collect();
            Some((page, params))
        })
        .collect()
}

/// A link of the index must point to a page of the mock.
fn broken_link_problems(
    links: &[(String, BTreeMap<String, String>)],
    pages: &[&str],
) -> Vec<String> {
    links
        .iter()
        .filter(|(page, _)| !pages.contains(&page.as_str()))
        .map(|(page, _)| format!("index.html links {page}, which is not a page of the mock"))
        .collect()
}

/// Every page except the index has its default state in both themes, every
/// non-default value of every key in both themes, and its default state in the
/// density "comfortable" in both themes. An item is `<page>`, `<page>#<key>` or
/// `<page>#density`; the numbers are the links found and wanted.
fn state_items(
    table: &StateTable,
    links: &[(String, BTreeMap<String, String>)],
) -> BTreeMap<String, (usize, usize)> {
    let densities = &table["*"]["density"];
    // The default state of a page is a link whose keys other than the theme and
    // the density are absent or at their defaults; a link to a dialog does not
    // count as the page. A link without a density is the first density.
    let is_default = |page: &str, params: &BTreeMap<String, String>, density: &str| {
        params.get("density").unwrap_or(&densities[0]) == density
            && params.iter().all(|(k, v)| {
                k == "theme"
                    || k == "density"
                    || table[page].get(k).is_some_and(|values| values[0] == *v)
            })
    };
    let has = |page: &str, theme: &str, density: &str, extra: Option<(&str, &str)>| {
        links.iter().any(|(p, params)| {
            p == page
                && params.get("theme").map(String::as_str) == Some(theme)
                && match extra {
                    None => is_default(page, params, density),
                    Some((k, v)) => {
                        params.get(k).map(String::as_str) == Some(v)
                            && params.get("density").unwrap_or(&densities[0]) == density
                    }
                }
        })
    };
    let themes = &table["*"]["theme"];
    let mut items = BTreeMap::new();
    for (page, keys) in table {
        if page == "*" || page == "index.html" {
            continue;
        }
        let found = themes
            .iter()
            .filter(|t| has(page, t, &densities[0], None))
            .count();
        items.insert(page.clone(), (found, themes.len()));
        let found = themes
            .iter()
            .filter(|t| has(page, t, &densities[1], None))
            .count();
        items.insert(format!("{page}#density"), (found, themes.len()));
        for (key, values) in keys {
            let mut have = 0;
            let mut total = 0;
            for value in &values[1..] {
                for theme in themes {
                    total += 1;
                    have += usize::from(has(page, theme, &densities[0], Some((key, value))));
                }
            }
            if total > 0 {
                items.insert(format!("{page}#{key}"), (have, total));
            }
        }
    }
    items
}

/// A link in the density "comfortable" shows the default state of a page: the
/// other states are checked in the first density only.
fn density_link_problems(
    table: &StateTable,
    links: &[(String, BTreeMap<String, String>)],
) -> Vec<String> {
    let comfortable = &table["*"]["density"][1];
    links
        .iter()
        .filter(|(page, params)| {
            params.get("density") == Some(comfortable)
                && table.get(page).is_some_and(|keys| {
                    params.iter().any(|(k, v)| {
                        k != "theme"
                            && k != "density"
                            && keys.get(k).is_none_or(|values| values[0] != *v)
                    })
                })
        })
        .map(|(page, params)| {
            format!("index.html links {page} in the density {comfortable} with {params:?}, not its default state")
        })
        .collect()
}

// --------------------------------------------------------- controls

struct Scan {
    problems: Vec<String>,
    intents: BTreeSet<String>,
}

fn attribute(tag: &str, name: &str) -> Option<String> {
    re(&format!(r#"(?:^|\s){name}\s*=\s*"([^"]*)""#))
        .captures(tag)
        .map(|c| c[1].to_string())
}

/// Every control names an intent or a role, and every name is known. A page
/// with `data-page="gallery"` shows samples: its controls need no annotation and
/// do not count as the control of an intent.
fn scan_controls(page: &str, html: &str) -> Scan {
    let html = strip_html_comments(html);
    let html = re(r"(?s)<script[^>]*>.*?</script>").replace_all(&html, "");
    let gallery = re(r#"<body[^>]*\sdata-page="gallery""#).is_match(&html);
    let mut scan = Scan {
        problems: Vec::new(),
        intents: BTreeSet::new(),
    };
    for caps in re(r"(?s)<([a-zA-Z][a-zA-Z0-9]*)((?:\s[^<>]*)?)>").captures_iter(&html) {
        let (tag, attrs) = (caps[1].to_lowercase(), &caps[2]);
        let classes = attribute(attrs, "class").unwrap_or_default();
        let hidden_input = tag == "input" && attribute(attrs, "type").as_deref() == Some("hidden");
        let is_control = !hidden_input
            && (["button", "input", "select", "textarea"].contains(&tag.as_str())
                || classes
                    .split_whitespace()
                    .any(|c| CONTROL_CLASSES.contains(&c)));
        let intent = attribute(attrs, "data-intent");
        let role = attribute(attrs, "data-ui");

        for name in intent.iter().flat_map(|v| v.split_whitespace()) {
            if INTENTS.contains(&name) {
                if !gallery {
                    scan.intents.insert(name.to_string());
                }
            } else {
                scan.problems
                    .push(format!("{page}: <{tag}> names the unknown intent `{name}`"));
            }
        }
        if let Some(role) = &role
            && !UI_ROLES.contains(&role.as_str())
        {
            scan.problems
                .push(format!("{page}: <{tag}> has the unknown role `{role}`"));
        }
        if is_control && !gallery && intent.is_none() && role.is_none() {
            scan.problems.push(format!(
                "{page}: <{tag} {}> has no data-intent or data-ui",
                attrs.trim()
            ));
        }
    }
    scan
}

fn intent_items(found: &BTreeSet<String>) -> BTreeMap<String, (usize, usize)> {
    INTENTS
        .iter()
        .map(|name| {
            let reasoned = NO_CONTROL.iter().any(|(n, _)| n == name);
            let has = usize::from(found.contains(*name) || reasoned);
            (name.to_string(), (has, 1))
        })
        .collect()
}

/// The list of intents without a control must itself be consistent.
fn no_control_problems(found: &BTreeSet<String>) -> Vec<String> {
    let mut problems = Vec::new();
    for (name, reason) in NO_CONTROL {
        if !INTENTS.contains(name) {
            problems.push(format!("NO_CONTROL lists `{name}`, which is no intent"));
        }
        if found.contains(*name) {
            problems.push(format!("`{name}` has a control; remove it from NO_CONTROL"));
        }
        if PENDING_INTENTS.contains(name) {
            problems.push(format!("`{name}` is in NO_CONTROL and in PENDING_INTENTS"));
        }
        if reason.is_empty() {
            problems.push(format!("NO_CONTROL gives no reason for `{name}`"));
        }
    }
    let unique: BTreeSet<_> = INTENTS.iter().collect();
    if unique.len() != INTENTS.len() {
        problems.push("INTENTS has a duplicate".to_string());
    }
    problems
}

// ------------------------------------------------------ main window

/// Every region of the main window is on the page.
fn region_problems(html: &str) -> Vec<String> {
    let html = strip_html_comments(html);
    MAIN_REGIONS
        .iter()
        .filter(|region| {
            !re(&format!(r#"class="(?:[^"]*\s)?{region}(?:\s[^"]*)?""#)).is_match(&html)
        })
        .map(|region| format!("main.html has no region `{region}`"))
        .collect()
}

/// A state value is drawn when a `data-when-<key>` or `data-unless-<key>`
/// attribute of the page names it, or a stylesheet selects `[data-<key>='<value>']`.
/// Every non-default value of a key is drawn, except for the keys in `pending`,
/// where no value is.
fn state_use_problems(
    html: &str,
    css: &str,
    keys: &BTreeMap<String, Vec<String>>,
    pending: &[&str],
) -> Vec<String> {
    let html = strip_html_comments(html);
    let css = strip_css_comments(css);
    let mut problems = Vec::new();
    for (key, values) in keys {
        let attribute = re(&format!(r#"data-(?:when|unless)-{key}="([^"]*)""#));
        let named: BTreeSet<String> = attribute
            .captures_iter(&html)
            .flat_map(|c| {
                c[1].split_whitespace()
                    .map(str::to_string)
                    .collect::<Vec<_>>()
            })
            .collect();
        for value in &values[1..] {
            let selected = css.contains(&format!("[data-{key}='{value}']"));
            let drawn = named.contains(value) || selected;
            let listed = pending.contains(&key.as_str());
            if listed && drawn {
                problems.push(format!(
                    "main.html draws {key}={value}, but `{key}` is in PENDING_MAIN_KEYS"
                ));
            }
            if !listed && !drawn {
                problems.push(format!("main.html does not draw {key}={value}"));
            }
        }
    }
    problems
}

/// A duration reads `h:mm:ss`, as in `0:15:44`, wherever the window shows one.
/// The old forms (`15m 44s`, a cell that holds only `11s`) are found.
fn duration_problems(name: &str, html: &str) -> Vec<String> {
    let html = strip_html_comments(html);
    re(r">\s*\d+s\s*<|\b\d+h \d+m\b|\b\d+m \d+s\b")
        .find_iter(&html)
        .map(|found| {
            format!(
                "{name}: duration `{}` is not written h:mm:ss",
                found.as_str().trim_matches(['<', '>', ' '])
            )
        })
        .collect()
}

/// Each value of `dialog` is one element with `role="dialog"` and
/// `data-when-dialog`; it has a close button and a footer with the default
/// button, and no dialog is drawn twice.
fn dialog_problems(html: &str, values: &[String]) -> Vec<String> {
    let html = strip_html_comments(html);
    let mut problems = Vec::new();
    let mut seen = BTreeSet::new();
    let opening = re(r#"<div class="dialog[^"]*" role="dialog" data-when-dialog="([^"]*)""#);
    let starts: Vec<(usize, String)> = opening
        .captures_iter(&html)
        .map(|c| (c.get(0).map_or(0, |m| m.start()), c[1].to_string()))
        .collect();
    for (index, (start, name)) in starts.iter().enumerate() {
        let end = starts.get(index + 1).map_or(html.len(), |(next, _)| *next);
        let block = &html[*start..end];
        if !seen.insert(name.clone()) {
            problems.push(format!("main.html draws the dialog `{name}` twice"));
        }
        if !values.contains(name) {
            problems.push(format!("main.html draws the unknown dialog `{name}`"));
        }
        for (needle, what) in [
            ("data-ui=\"close\"", "a close button"),
            ("class=\"dialog-footer\"", "a footer"),
            ("btn-primary", "a default button"),
        ] {
            if !block.contains(needle) {
                problems.push(format!("the dialog `{name}` lacks {what}"));
            }
        }
    }
    for value in values.iter().filter(|v| *v != "none") {
        if !seen.contains(value) {
            problems.push(format!("main.html does not draw the dialog `{value}`"));
        }
    }
    problems
}

// ================================================================ tests

fn assert_clean(problems: Vec<String>) {
    assert!(problems.is_empty(), "\n{}", problems.join("\n"));
}

fn assert_caught(problems: &[String], needle: &str) {
    assert!(
        problems.iter().any(|p| p.contains(needle)),
        "expected a problem containing `{needle}`, got {problems:#?}"
    );
}

#[test]
fn tokens_are_complete_whole_px_and_inside_srgb() {
    assert_clean(token_problems(&tokens_css()));
}

#[test]
fn colours_hold_their_contrast_and_separation_in_both_themes() {
    assert_clean(colour_problems(&tokens_css()));
}

#[test]
fn only_tokens_css_holds_a_value() {
    let files = read_files();
    let mut problems = Vec::new();
    for (name, css) in &files.css {
        if name != "tokens.css" {
            problems.extend(css_literal_problems(name, css));
        }
    }
    for (name, html) in &files.html {
        problems.extend(html_literal_problems(name, html));
    }
    assert_clean(problems);
}

#[test]
fn every_var_names_a_token() {
    let tokens = parse_tokens(&tokens_css()).expect("tokens.css");
    let known: BTreeSet<String> = tokens
        .shared
        .keys()
        .chain(tokens.dark.keys())
        .cloned()
        .collect();
    let files = read_files();
    assert_clean(unknown_var_problems(
        "the mock",
        &css_html_var_names(&files),
        &known,
    ));
}

#[test]
fn every_token_is_used_or_pending() {
    let tokens = parse_tokens(&tokens_css()).expect("tokens.css");
    let files = read_files();
    let mut used = css_html_var_names(&files);
    for (_, js) in &files.js {
        used.extend(js_token_names(js));
    }
    assert_clean(pending_problems(
        "token",
        &token_items(&tokens, &used),
        PENDING_TOKENS,
    ));
}

#[test]
fn pages_read_only_the_file_system() {
    let files = read_files();
    let mut problems = Vec::new();
    for (name, text) in files.css.iter().chain(&files.html).chain(&files.js) {
        problems.extend(link_problems(name, text));
    }
    assert_clean(problems);
}

#[test]
fn every_state_of_mock_js_is_linked_in_both_themes() {
    let files = read_files();
    let js = &files
        .js
        .iter()
        .find(|(n, _)| n == "mock.js")
        .expect("mock.js")
        .1;
    let table = parse_states(js).unwrap_or_else(|e| panic!("{e}"));
    let links = files
        .html
        .iter()
        .find(|(n, _)| n == "index.html")
        .map(|(_, html)| index_links(html))
        .unwrap_or_default();
    let pages: Vec<&str> = files.html.iter().map(|(n, _)| n.as_str()).collect();
    let mut problems = broken_link_problems(&links, &pages);
    problems.extend(density_link_problems(&table, &links));
    problems.extend(pending_problems(
        "state",
        &state_items(&table, &links),
        PENDING_STATES,
    ));
    assert_clean(problems);
}

#[test]
fn every_control_is_annotated_with_a_known_name() {
    let files = read_files();
    let problems = files
        .html
        .iter()
        .flat_map(|(name, html)| scan_controls(name, html).problems)
        .collect();
    assert_clean(problems);
}

#[test]
fn every_intent_has_a_control_or_a_reason() {
    let files = read_files();
    let found: BTreeSet<String> = files
        .html
        .iter()
        .flat_map(|(name, html)| scan_controls(name, html).intents)
        .collect();
    let mut problems = no_control_problems(&found);
    problems.extend(pending_problems(
        "intent",
        &intent_items(&found),
        PENDING_INTENTS,
    ));
    assert_clean(problems);
}

#[test]
fn the_main_window_has_its_regions_and_draws_its_states() {
    let files = read_files();
    let find = |name: &str| {
        files
            .html
            .iter()
            .find(|(n, _)| n == name)
            .unwrap_or_else(|| panic!("{name} is missing"))
            .1
            .clone()
    };
    let js = &files
        .js
        .iter()
        .find(|(n, _)| n == "mock.js")
        .expect("mock.js")
        .1;
    let table = parse_states(js).unwrap_or_else(|e| panic!("{e}"));
    let html = find("main.html");
    let css: String = files.css.iter().map(|(_, text)| text.as_str()).collect();
    let mut keys = table["main.html"].clone();
    keys.insert("density".to_string(), table["*"]["density"].clone());
    let mut problems = region_problems(&html);
    problems.extend(state_use_problems(&html, &css, &keys, PENDING_MAIN_KEYS));
    problems.extend(dialog_problems(&html, &keys["dialog"]));
    assert_clean(problems);
}

#[test]
fn durations_read_h_mm_ss() {
    let files = read_files();
    let mut problems: Vec<String> = files
        .html
        .iter()
        .flat_map(|(name, html)| duration_problems(name, html))
        .collect();
    let main = &files
        .html
        .iter()
        .find(|(n, _)| n == "main.html")
        .expect("main.html")
        .1;
    if !re(r">[0-9]:[0-9]{2}:[0-9]{2}<").is_match(main) {
        problems.push("main.html shows no duration in the form 0:15:44".to_string());
    }
    assert_clean(problems);
}

// ------------------------------------------------------- self-tests

fn changed(text: &str, from: &str, to: &str) -> String {
    assert!(text.contains(from), "the sample has no {from:?}");
    text.replacen(from, to, 1)
}

#[test]
fn self_test_token_rules_fail_on_a_bad_file() {
    let css = tokens_css();
    assert_clean(token_problems(&css));
    assert_clean(colour_problems(&css));

    // A colour outside sRGB, a fractional size, a missing token, an unbalanced theme
    assert_caught(
        &token_problems(&changed(
            &css,
            "--accent: oklch(0.70 0.13 255)",
            "--accent: oklch(0.70 0.40 255)",
        )),
        "--accent is outside sRGB",
    );
    assert_caught(
        &token_problems(&changed(&css, "--row-height: 22px", "--row-height: 22.5px")),
        "not whole px",
    );
    assert_caught(
        &token_problems(&changed(&css, "--tab-height: 28px;", "")),
        "--tab-height is missing",
    );
    assert_caught(
        &token_problems(&changed(&css, "  --faint: oklch(0.60 0 0);", "")),
        "--faint is in only one theme",
    );
    assert_caught(
        &token_problems(&changed(
            &css,
            "--hover: oklch(1 0 0 / 0.07)",
            "--hover: oklch(1 0 0)",
        )),
        "--hover must be translucent",
    );
    // The density block: a smaller value, a size it may not change, a fraction, a
    // part that no longer fits in its bar, and an unknown block name
    assert_caught(
        &token_problems(&changed(&css, "--row-height: 26px", "--row-height: 20px")),
        "less than the compact",
    );
    assert_caught(
        &token_problems(&changed(&css, "--row-height: 26px", "--text-md: 26px")),
        "not a size that the density may change",
    );
    assert_caught(
        &token_problems(&changed(&css, "--row-height: 26px", "--row-height: 26.5px")),
        "not whole px",
    );
    assert_caught(
        &token_problems(&changed(
            &css,
            "--header-height: 28px",
            "--header-height: 24px",
        )),
        "does not fit in --header-height",
    );
    assert_caught(
        &token_problems(&changed(
            &css,
            ":root[data-density='comfortable'] {",
            ":root[data-density='cosy'] {",
        )),
        "unexpected block",
    );
    assert_caught(&token_problems(".a { --a: 1px; }"), "unexpected block");
    assert_caught(
        &token_problems("@media (x) { :root { --a: 1px; } }"),
        "outside its blocks",
    );

    // Contrast and separation
    assert_caught(
        &colour_problems(&changed(
            &css,
            "--muted: oklch(0.74 0 0)",
            "--muted: oklch(0.45 0 0)",
        )),
        "--muted on field",
    );
    assert_caught(
        &colour_problems(&changed(
            &css,
            "--status-paused: oklch(0.76 0.14 65)",
            "--status-paused: oklch(0.74 0.15 25)",
        )),
        "--status-paused and --status-error differ",
    );
    assert_caught(
        &colour_problems(&changed(
            &css,
            "--selected: oklch(0.325 0.055 255)",
            "--selected: oklch(0.25 0 0)",
        )),
        "selected and field + hover differ",
    );
    assert_caught(
        &colour_problems(&changed(
            &css,
            "--input-border: oklch(0.62 0 0)",
            "--input-border: oklch(0.34 0 0)",
        )),
        "--input-border on",
    );
}

#[test]
fn self_test_a_colour_or_size_outside_tokens_css_is_found() {
    assert_clean(css_literal_problems(
        "a.css",
        ".a { color: var(--text); padding: 0; }",
    ));
    assert_caught(
        &css_literal_problems("a.css", ".a { color: #fff; }"),
        "colour `#fff`",
    );
    assert_caught(
        &css_literal_problems("a.css", ".a { color: oklch(0.5 0 0); }"),
        "colour",
    );
    assert_caught(
        &css_literal_problems("a.css", ".a { margin: 4px; }"),
        "size `4px`",
    );
    // An id selector is not a colour
    assert_clean(css_literal_problems(
        "a.css",
        "#add { color: var(--text); }",
    ));

    assert_clean(html_literal_problems(
        "a.html",
        r#"<div style="left: 12px; --x-top: 3px"></div>"#,
    ));
    assert_caught(
        &html_literal_problems("a.html", r#"<div style="color: #fff"></div>"#),
        "style property",
    );
    assert_caught(
        &html_literal_problems("a.html", r##"<path fill="#ffffff"/>"##),
        "colour",
    );
    assert_caught(
        &html_literal_problems("a.html", r#"<div style="width: 8px; margin: 2px"></div>"#),
        "margin",
    );
    assert_caught(
        &html_literal_problems("a.html", r#"<svg width="16px"></svg>"#),
        "size `16px`",
    );
}

#[test]
fn self_test_an_unknown_var_is_found() {
    let known: BTreeSet<String> = ["text".to_string()].into();
    let names = |css: &str| var_names(css);
    assert_clean(unknown_var_problems(
        "a.css",
        &names("a { color: var(--text); width: var(--x-left); }"),
        &known,
    ));
    assert_caught(
        &unknown_var_problems("a.css", &names("a { color: var(--txet); }"), &known),
        "var(--txet) names no token",
    );
}

#[test]
fn self_test_links_must_be_relative_and_local() {
    assert_clean(link_problems(
        "a.html",
        r##"<a href="main.html#theme=dark"><script src="mock.js"></script>"##,
    ));
    assert_caught(
        &link_problems("a.html", r#"<a href="https://example.com/">"#),
        "not a relative link",
    );
    assert_caught(
        &link_problems("a.css", "@font-face { src: url(//host/f.woff2); }"),
        "url()",
    );
    assert_caught(&link_problems("m.js", "fetch('x')"), "fetch(");
}

#[test]
fn self_test_a_control_without_annotation_or_with_an_unknown_name_is_found() {
    let ok = r#"<button data-intent="add"></button><input data-ui="field"><div class="folder-row" data-intent="select_folder">"#;
    assert_clean(scan_controls("a.html", ok).problems);
    assert_eq!(
        scan_controls("a.html", ok).intents,
        BTreeSet::from(["add".to_string(), "select_folder".to_string()])
    );

    assert_caught(
        &scan_controls("a.html", r#"<button class="x">Add</button>"#).problems,
        "no data-intent or data-ui",
    );
    assert_caught(
        &scan_controls("a.html", r#"<div class="list-row"></div>"#).problems,
        "no data-intent or data-ui",
    );
    assert_caught(
        &scan_controls("a.html", r#"<button data-intent="adds"></button>"#).problems,
        "unknown intent `adds`",
    );
    assert_caught(
        &scan_controls("a.html", r#"<input data-ui="textbox">"#).problems,
        "unknown role `textbox`",
    );
    // A gallery sample needs no annotation, and is not the control of an intent
    let gallery =
        r#"<body data-page="gallery"><button>Add</button><button data-intent="add"></button>"#;
    let scan = scan_controls("gallery.html", gallery);
    assert_clean(scan.problems);
    assert!(scan.intents.is_empty());
}

#[test]
fn self_test_an_intent_without_a_control_is_found() {
    let found: BTreeSet<String> = INTENTS
        .iter()
        .filter(|n| **n != "toggle")
        .map(|n| n.to_string())
        .collect();
    let items = intent_items(&found);
    assert_clean(pending_problems("intent", &items, &["toggle"]));
    // Not listed as pending and not found
    assert_caught(
        &pending_problems("intent", &items, &[]),
        "intent toggle is missing",
    );
    // Listed as pending but found
    let all: BTreeSet<String> = INTENTS.iter().map(|n| n.to_string()).collect();
    assert_caught(
        &pending_problems("intent", &intent_items(&all), &["toggle"]),
        "intent toggle is used",
    );
    // Listed but unknown
    assert_caught(
        &pending_problems("intent", &items, &["toggle", "nonsense"]),
        "which does not exist",
    );
    // A reason for an intent that has a control is a contradiction
    assert_caught(&no_control_problems(&all), "has a control");
}

#[test]
fn self_test_a_state_without_a_link_is_found() {
    let js = r#"
const STATES = {
  "*": { "theme": ["dark", "light"], "density": ["compact", "comfortable"] },
  "index.html": {},
  "main.html": {
    "dialog": ["none", "add"]
  }
};
// END STATES"#;
    let table = parse_states(js).expect("table");
    let link = |theme: &str, extra: &str| format!(r#"<a href="main.html#theme={theme}{extra}">"#);
    let complete = [
        link("dark", ""),
        link("light", ""),
        link("dark", "&dialog=add"),
        link("light", "&dialog=add"),
        link("dark", "&density=comfortable"),
        link("light", "&density=comfortable"),
    ]
    .concat();
    assert_clean(pending_problems(
        "state",
        &state_items(&table, &index_links(&complete)),
        &[],
    ));

    let without_light = [
        link("dark", ""),
        link("light", ""),
        link("dark", "&dialog=add"),
        link("dark", "&density=comfortable"),
        link("light", "&density=comfortable"),
    ]
    .concat();
    let items = state_items(&table, &index_links(&without_light));
    assert_caught(
        &pending_problems("state", &items, &[]),
        "state main.html#dialog is missing (1 of 2)",
    );
    // A partly linked item cannot stay pending
    assert_caught(
        &pending_problems("state", &items, &["main.html#dialog"]),
        "remove it from the PENDING list",
    );

    // The roomier density needs its own link for the default state
    let without_density = [
        link("dark", ""),
        link("light", ""),
        link("dark", "&dialog=add"),
        link("light", "&dialog=add"),
    ]
    .concat();
    assert_caught(
        &pending_problems(
            "state",
            &state_items(&table, &index_links(&without_density)),
            &[],
        ),
        "state main.html#density is missing (0 of 2)",
    );
    // A dialog in the roomier density is not wanted, and does not count either
    let dialog_in_comfort = [
        link("dark", "&dialog=add&density=comfortable"),
        link("light", "&dialog=add&density=comfortable"),
    ]
    .concat();
    assert_caught(
        &density_link_problems(&table, &index_links(&dialog_in_comfort)),
        "not its default state",
    );
    assert_clean(density_link_problems(&table, &index_links(&complete)));

    // A link to a dialog is not the default state of the page
    let only_dialogs = [link("dark", "&dialog=add"), link("light", "&dialog=add")].concat();
    assert_caught(
        &pending_problems(
            "state",
            &state_items(&table, &index_links(&only_dialogs)),
            &["main.html#dialog"],
        ),
        "state main.html is missing (0 of 2)",
    );
    assert_caught(
        &broken_link_problems(&index_links(&complete), &["gallery.html"]),
        "links main.html, which is not a page",
    );

    // The table itself must be well formed
    assert!(parse_states(&js.replace("\"dark\", \"light\"", "\"light\", \"dark\"")).is_err());
    assert!(
        parse_states(&js.replace(", \"density\": [\"compact\", \"comfortable\"]", "")).is_err()
    );
    assert!(parse_states(&js.replace("[\"none\", \"add\"]", "[\"none\", \"none\"]")).is_err());
    assert!(parse_states(&js.replace("\"dialog\"", "\"theme\"")).is_err());
}

#[test]
fn self_test_the_pending_rule_runs_in_both_directions_for_tokens() {
    let used: BTreeSet<String> = ["a".to_string()].into();
    let tokens = Tokens {
        shared: [
            ("a".to_string(), "1px".to_string()),
            ("b".to_string(), "2px".to_string()),
        ]
        .into(),
        ..Tokens::default()
    };
    let items = token_items(&tokens, &used);
    assert_clean(pending_problems("token", &items, &["b"]));
    assert_caught(
        &pending_problems("token", &items, &[]),
        "token b is missing",
    );
    assert_caught(
        &pending_problems("token", &items, &["a", "b"]),
        "token a is used",
    );
}

#[test]
fn self_test_a_missing_region_or_an_undrawn_state_is_found() {
    let page = r#"<div class="menu-bar"></div><div class="toolbar x"></div><nav class="tree tree-pane"></nav>
<div class="summary"></div><div class="list"></div><div class="details"></div><div class="log-pane"></div><div class="status-bar"></div>"#;
    assert_clean(region_problems(page));
    assert_caught(
        &region_problems(&page.replace("status-bar", "status")),
        "no region `status-bar`",
    );
    // A class that only contains the name is not the region
    assert_caught(
        &region_problems(&page.replace("class=\"summary\"", "class=\"summary-label\"")),
        "no region `summary`",
    );

    let keys: BTreeMap<String, Vec<String>> = [
        (
            "drag".to_string(),
            vec!["none".to_string(), "row".to_string()],
        ),
        (
            "menu".to_string(),
            vec!["none".to_string(), "file".to_string()],
        ),
    ]
    .into();
    let drawn = r#"<div data-when-drag="row"></div>"#;
    assert_clean(state_use_problems(drawn, "", &keys, &["menu"]));
    assert_caught(
        &state_use_problems("<div></div>", "", &keys, &["menu"]),
        "does not draw drag=row",
    );
    // A value that only a stylesheet selects is drawn too
    assert_clean(state_use_problems(
        "<div></div>",
        ":root[data-drag='row'] .a { color: red }",
        &keys,
        &["menu"],
    ));
    assert_caught(
        &state_use_problems(
            &format!(r#"{drawn}<div data-unless-menu="file"></div>"#),
            "",
            &keys,
            &["menu"],
        ),
        "`menu` is in PENDING_MAIN_KEYS",
    );
}

#[test]
fn self_test_a_duration_in_the_old_form_or_a_broken_dialog_is_found() {
    assert_clean(duration_problems(
        "a.html",
        r#"<div class="col num">0:15:44</div><p>Retrying in 10 seconds</p>"#,
    ));
    assert_caught(
        &duration_problems("a.html", r#"<div class="col num">15m 44s</div>"#),
        "duration `15m 44s`",
    );
    assert_caught(
        &duration_problems("a.html", r#"<div class="col num">11s</div>"#),
        "duration `11s`",
    );
    assert_caught(
        &duration_problems("a.html", r#"<div class="col num">1h 2m</div>"#),
        "duration `1h 2m`",
    );

    let values: Vec<String> = ["none", "add", "about"].map(String::from).to_vec();
    let dialog = |name: &str, inner: &str| {
        format!(r#"<div class="dialog" role="dialog" data-when-dialog="{name}">{inner}</div>"#)
    };
    let whole = r#"<button data-ui="close"></button><div class="dialog-footer"><button class="btn btn-primary"></button></div>"#;
    let page = [dialog("add", whole), dialog("about", whole)].concat();
    assert_clean(dialog_problems(&page, &values));
    assert_caught(
        &dialog_problems(&dialog("add", whole), &values),
        "does not draw the dialog `about`",
    );
    assert_caught(
        &dialog_problems(&[page.clone(), dialog("add", whole)].concat(), &values),
        "`add` twice",
    );
    assert_caught(
        &dialog_problems(&[page.clone(), dialog("zoom", whole)].concat(), &values),
        "unknown dialog `zoom`",
    );
    let no_default = whole.replace("btn-primary", "x");
    assert_caught(
        &dialog_problems(
            &[dialog("add", &no_default), dialog("about", whole)].concat(),
            &values,
        ),
        "`add` lacks a default button",
    );
}

#[test]
fn the_real_state_table_parses() {
    let files = read_files();
    let js = &files
        .js
        .iter()
        .find(|(n, _)| n == "mock.js")
        .expect("mock.js")
        .1;
    let table = parse_states(js).unwrap_or_else(|e| panic!("{e}"));
    assert!(table["main.html"]["dialog"].contains(&"close-ask".to_string()));
    assert_eq!(
        table["main.html"]["lower"],
        ["shown", "details", "log", "hidden"]
    );
}
