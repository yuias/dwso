//! `design/mock/tokens.css` read as text: the blocks, the `oklch` values and the
//! conversion to sRGB. `gui_mock.rs` checks the file itself; `gui_style.rs`
//! checks that the program's mirror of it agrees. Nothing here depends on egui,
//! so that each side of the comparison has its own implementation.

use regex::Regex;
use std::collections::{BTreeMap, BTreeSet};

pub fn re(pattern: &str) -> Regex {
    Regex::new(pattern).unwrap_or_else(|e| panic!("{pattern}: {e}"))
}

pub fn strip_comments(text: &str, open: &str, close: &str) -> String {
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

pub fn strip_css_comments(css: &str) -> String {
    strip_comments(css, "/*", "*/")
}

#[derive(Default)]
pub struct Tokens {
    pub shared: BTreeMap<String, String>,
    pub dark: BTreeMap<String, String>,
    pub light: BTreeMap<String, String>,
    /// The sizes of the density "comfortable", which replace the ones of `shared`.
    pub comfortable: BTreeMap<String, String>,
}

/// `tokens.css` has four blocks and holds only `--name: value;` lines.
pub fn parse_tokens(css: &str) -> Result<Tokens, String> {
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

#[derive(Clone, Copy, Debug)]
pub struct Oklch {
    pub l: f64,
    pub c: f64,
    pub h: f64,
    pub alpha: f64,
}

pub type Rgb = [f64; 3];

pub fn parse_oklch(text: &str) -> Result<Oklch, String> {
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

pub fn linear_rgb(c: Oklch) -> [f64; 3] {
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

pub fn encode(v: f64) -> f64 {
    let v = v.clamp(0.0, 1.0);
    if v <= 0.003_130_8 {
        12.92 * v
    } else {
        1.055 * v.powf(1.0 / 2.4) - 0.055
    }
}

/// Gamma-encoded sRGB, which is the space in which a browser and egui blend.
pub fn srgb(c: Oklch) -> Rgb {
    linear_rgb(c).map(encode)
}
