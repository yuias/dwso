//! The colour space of the mock: `oklch` inside sRGB.

use egui::Color32;

/// A colour as `tokens.css` writes it: lightness, chroma, hue in degrees and
/// alpha.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Oklch {
    pub l: f32,
    pub c: f32,
    pub h: f32,
    pub a: f32,
}

impl Oklch {
    pub const fn new(l: f32, c: f32, h: f32) -> Self {
        Self { l, c, h, a: 1.0 }
    }

    pub const fn with_alpha(l: f32, c: f32, h: f32, a: f32) -> Self {
        Self { l, c, h, a }
    }

    /// The sRGB colour with the same alpha. A value outside the gamut is
    /// clamped; the mock keeps every token inside it.
    pub fn to_color32(self) -> Color32 {
        let [l, c, h] = [self.l, self.c, self.h].map(f64::from);
        let (a, b) = (c * h.to_radians().cos(), c * h.to_radians().sin());
        let lms = [
            (l + 0.396_337_777_4 * a + 0.215_803_757_3 * b).powi(3),
            (l - 0.105_561_345_8 * a - 0.063_854_172_8 * b).powi(3),
            (l - 0.089_484_177_5 * a - 1.291_485_548_0 * b).powi(3),
        ];
        let linear = [
            4.076_741_662_1 * lms[0] - 3.307_711_591_3 * lms[1] + 0.230_969_929_2 * lms[2],
            -1.268_438_004_6 * lms[0] + 2.609_757_401_1 * lms[1] - 0.341_319_396_5 * lms[2],
            -0.004_196_086_3 * lms[0] - 0.703_418_614_7 * lms[1] + 1.707_614_701_0 * lms[2],
        ];
        let [r, g, b] = linear.map(|v| byte(encode(v)));
        Color32::from_rgba_unmultiplied(r, g, b, byte(f64::from(self.a)))
    }
}

/// Linear light to the sRGB transfer curve.
fn encode(v: f64) -> f64 {
    let v = v.clamp(0.0, 1.0);
    if v <= 0.003_130_8 {
        12.92 * v
    } else {
        1.055 * v.powf(1.0 / 2.4) - 0.055
    }
}

fn byte(v: f64) -> u8 {
    (v * 255.0).round().clamp(0.0, 255.0) as u8
}
