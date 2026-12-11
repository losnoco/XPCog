//! Colour arithmetic for the album-art theme: sRGB to OKLab and back, the
//! WCAG contrast ratio, and the one colour a cover is reduced to.
//!
//! Everything here is a pure function of its arguments. OKLab is used
//! throughout because the three things done with a colour here -- judging how
//! vivid it is, changing its lightness while keeping its hue, and blending two
//! -- each go wrong in HSL in a way a listener can see: a yellow and a blue of
//! the same HSL lightness are nowhere near the same brightness.

/// A colour in OKLab (Björn Ottosson, 2020). `l` runs 0 to 1; `a` and `b` are
/// roughly ±0.4.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Oklab {
    pub l: f32,
    pub a: f32,
    pub b: f32,
}

fn to_linear(channel: f32) -> f32 {
    if channel <= 0.04045 { channel / 12.92 } else { ((channel + 0.055) / 1.055).powf(2.4) }
}

fn to_gamma(channel: f32) -> f32 {
    if channel <= 0.003_130_8 { channel * 12.92 } else { 1.055 * channel.powf(1.0 / 2.4) - 0.055 }
}

impl Oklab {
    /// From gamma-encoded sRGB, each channel 0 to 1.
    pub fn from_srgb(rgb: [f32; 3]) -> Self {
        let [r, g, b] = rgb.map(to_linear);
        let l = (0.412_221_47 * r + 0.536_332_54 * g + 0.051_445_993 * b).cbrt();
        let m = (0.211_903_5 * r + 0.680_699_5 * g + 0.107_396_96 * b).cbrt();
        let s = (0.088_302_46 * r + 0.281_718_85 * g + 0.629_978_7 * b).cbrt();
        Self {
            l: 0.210_454_26 * l + 0.793_617_8 * m - 0.004_072_047 * s,
            a: 1.977_998_5 * l - 2.428_592_2 * m + 0.450_593_7 * s,
            b: 0.025_904_037 * l + 0.782_771_77 * m - 0.808_675_77 * s,
        }
    }

    pub fn from_lch(l: f32, chroma: f32, hue: f32) -> Self {
        Self { l, a: chroma * hue.cos(), b: chroma * hue.sin() }
    }

    pub fn chroma(self) -> f32 {
        self.a.hypot(self.b)
    }

    /// In radians. Meaningless for a grey, which has none.
    pub fn hue(self) -> f32 {
        self.b.atan2(self.a)
    }

    /// Gamma-encoded sRGB, not clamped: a colour outside the gamut comes back
    /// with a channel below 0 or above 1, which is how [`Oklab::fit`] tells.
    fn to_srgb_unclamped(self) -> [f32; 3] {
        let l = (self.l + 0.396_337_78 * self.a + 0.215_803_76 * self.b).powi(3);
        let m = (self.l - 0.105_561_346 * self.a - 0.063_854_17 * self.b).powi(3);
        let s = (self.l - 0.089_484_18 * self.a - 1.291_485_5 * self.b).powi(3);
        [
            4.076_741_7 * l - 3.307_711_6 * m + 0.230_969_94 * s,
            -1.268_438 * l + 2.609_757_4 * m - 0.341_319_38 * s,
            -0.004_196_086_3 * l - 0.703_418_6 * m + 1.707_614_7 * s,
        ]
        .map(to_gamma_signed)
    }

    /// The nearest colour a screen can show: the same lightness and hue, with
    /// as much of the chroma as fits. Clipping the channels instead would
    /// change the hue, which is the one thing the theme is taking from the
    /// cover.
    pub fn fit(self) -> [f32; 3] {
        const SLACK: f32 = 0.0005;
        let inside = |rgb: [f32; 3]| rgb.iter().all(|c| (-SLACK..=1.0 + SLACK).contains(c));
        let l = self.l.clamp(0.0, 1.0);
        let whole = Self { l, ..self };
        let rgb = whole.to_srgb_unclamped();
        if inside(rgb) {
            return rgb.map(|c| c.clamp(0.0, 1.0));
        }
        let (mut low, mut high) = (0.0_f32, 1.0_f32);
        for _ in 0..16 {
            let middle = (low + high) / 2.0;
            let tried = Self { l, a: self.a * middle, b: self.b * middle };
            if inside(tried.to_srgb_unclamped()) {
                low = middle;
            } else {
                high = middle;
            }
        }
        Self { l, a: self.a * low, b: self.b * low }.to_srgb_unclamped().map(|c| c.clamp(0.0, 1.0))
    }

    /// Part of the way from `self` to `other`; 0 is `self`.
    pub fn mix(self, other: Self, t: f32) -> Self {
        let lerp = |from: f32, to: f32| from + (to - from) * t;
        Self { l: lerp(self.l, other.l), a: lerp(self.a, other.a), b: lerp(self.b, other.b) }
    }
}

/// The transfer function for a value that may be out of range, kept odd so
/// that "how far outside" survives it.
fn to_gamma_signed(channel: f32) -> f32 {
    if channel < 0.0 { -to_gamma(-channel) } else { to_gamma(channel) }
}

/// WCAG 2's relative luminance of a gamma-encoded sRGB colour.
pub fn luminance(rgb: [f32; 3]) -> f32 {
    let [r, g, b] = rgb.map(to_linear);
    0.2126 * r + 0.7152 * g + 0.0722 * b
}

/// WCAG 2's contrast ratio, 1 to 21. 4.5 is what body text needs.
pub fn contrast(one: [f32; 3], other: [f32; 3]) -> f32 {
    let (a, b) = (luminance(one), luminance(other));
    (a.max(b) + 0.05) / (a.min(b) + 0.05)
}

/// Below this much chroma a colour is a grey for the theme's purposes: its hue
/// is noise, and tinting a window with it tints it with nothing.
pub const GREY: f32 = 0.04;

/// How many colours a cover is reduced to before one is chosen.
const BOXES: usize = 8;

/// The colour to theme from: of the cover's few main colours, the one that is
/// most vivid for the room it takes up. `None` for a cover with no colour to
/// speak of -- a black-and-white photograph, a plain sleeve.
///
/// `rgba` is straight-alpha RGBA, a byte a channel; transparent pixels are
/// not part of the picture. The cover is reduced by median cut in OKLab, so
/// "main colours" means what an eye would call them rather than what a
/// histogram of bytes would.
///
/// The score is chroma times the square root of the share of the picture. A
/// plain product would hand most covers to their background: a dull wall that
/// fills two thirds of the frame outweighs the red coat that the cover is of.
pub fn seed(rgba: &[u8]) -> Option<Oklab> {
    let pixels: Vec<Oklab> = rgba
        .chunks_exact(4)
        .filter(|pixel| pixel[3] >= 128)
        .map(|pixel| {
            Oklab::from_srgb([pixel[0], pixel[1], pixel[2]].map(|channel| f32::from(channel) / 255.0))
        })
        .collect();
    if pixels.is_empty() {
        return None;
    }
    let total = pixels.len() as f32;

    let mut boxes = vec![pixels];
    while boxes.len() < BOXES {
        // The fullest box that can still be divided.
        let Some(index) = (0..boxes.len())
            .filter(|&ix| boxes[ix].len() > 1 && widest(&boxes[ix]).1 > 0.0)
            .max_by_key(|&ix| boxes[ix].len())
        else {
            break;
        };
        let mut taken = boxes.swap_remove(index);
        let (axis, _) = widest(&taken);
        let key = |colour: &Oklab| [colour.l, colour.a, colour.b][axis];
        taken.sort_by(|x, y| key(x).total_cmp(&key(y)));
        let upper = taken.split_off(taken.len() / 2);
        boxes.push(taken);
        boxes.push(upper);
    }

    boxes
        .iter()
        .filter_map(|members| {
            let count = members.len() as f32;
            let sum = members.iter().fold([0.0_f32; 3], |sum, colour| {
                [sum[0] + colour.l, sum[1] + colour.a, sum[2] + colour.b]
            });
            let mean = Oklab { l: sum[0] / count, a: sum[1] / count, b: sum[2] / count };
            (mean.chroma() >= GREY).then(|| (mean.chroma() * (count / total).sqrt(), mean))
        })
        .max_by(|x, y| x.0.total_cmp(&y.0))
        .map(|(_, colour)| colour)
}

/// Which of L, a, b a box spans most, and by how much.
fn widest(members: &[Oklab]) -> (usize, f32) {
    let mut low = [f32::MAX; 3];
    let mut high = [f32::MIN; 3];
    for colour in members {
        for (axis, value) in [colour.l, colour.a, colour.b].into_iter().enumerate() {
            low[axis] = low[axis].min(value);
            high[axis] = high[axis].max(value);
        }
    }
    (0..3).map(|axis| (axis, high[axis] - low[axis])).max_by(|x, y| x.1.total_cmp(&y.1)).unwrap()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn close(one: [f32; 3], other: [f32; 3]) -> bool {
        one.iter().zip(other).all(|(a, b)| (a - b).abs() < 0.004)
    }

    fn picture(colours: &[([u8; 3], usize)]) -> Vec<u8> {
        colours
            .iter()
            .flat_map(|(rgb, count)| {
                std::iter::repeat_n([rgb[0], rgb[1], rgb[2], 255], *count).flatten()
            })
            .collect()
    }

    #[test]
    fn srgb_survives_the_round_trip() {
        for rgb in [[0.0, 0.0, 0.0], [1.0, 1.0, 1.0], [1.0, 0.0, 0.0], [0.2, 0.6, 0.9], [0.5, 0.5, 0.5]] {
            assert!(close(Oklab::from_srgb(rgb).fit(), rgb), "{rgb:?}");
        }
    }

    #[test]
    fn white_and_black_are_where_oklab_puts_them() {
        let white = Oklab::from_srgb([1.0, 1.0, 1.0]);
        assert!((white.l - 1.0).abs() < 0.001 && white.chroma() < 0.001);
        assert!(Oklab::from_srgb([0.0, 0.0, 0.0]).l.abs() < 0.001);
    }

    #[test]
    fn contrast_is_wcags() {
        assert!((contrast([1.0; 3], [0.0; 3]) - 21.0).abs() < 0.01);
        assert!((contrast([0.5; 3], [0.5; 3]) - 1.0).abs() < 0.001);
        // #767676 on white is the textbook 4.54.
        let grey = [118.0 / 255.0; 3];
        assert!((contrast(grey, [1.0; 3]) - 4.54).abs() < 0.02);
    }

    #[test]
    fn a_colour_too_vivid_for_the_screen_keeps_its_hue() {
        let wanted = Oklab::from_lch(0.6, 0.4, 2.0);
        let shown = Oklab::from_srgb(wanted.fit());
        assert!(shown.chroma() < wanted.chroma());
        assert!((shown.hue() - wanted.hue()).abs() < 0.03);
        assert!((shown.l - wanted.l).abs() < 0.01);
    }

    #[test]
    fn a_grey_cover_has_no_seed() {
        assert_eq!(seed(&picture(&[([30, 30, 30], 500), ([200, 200, 200], 500)])), None);
        assert_eq!(seed(&[]), None);
    }

    #[test]
    fn transparent_pixels_are_not_the_picture() {
        let mut rgba = picture(&[([128, 128, 128], 100)]);
        rgba.extend([255, 0, 0, 0].repeat(900));
        assert_eq!(seed(&rgba), None);
    }

    #[test]
    fn the_seed_is_the_vivid_part_not_the_biggest() {
        // Two thirds dull wall, a fifth red coat, the rest shadow.
        let rgba = picture(&[([120, 112, 100], 660), ([200, 30, 40], 200), ([20, 20, 22], 140)]);
        let found = seed(&rgba).expect("the coat");
        let coat = Oklab::from_srgb([200.0 / 255.0, 30.0 / 255.0, 40.0 / 255.0]);
        assert!((found.hue() - coat.hue()).abs() < 0.1, "{found:?}");
        assert!(found.chroma() > 0.15);
    }

    #[test]
    fn a_single_colour_is_its_own_seed() {
        let found = seed(&picture(&[([10, 90, 200], 64)])).expect("blue");
        let blue = Oklab::from_srgb([10.0 / 255.0, 90.0 / 255.0, 200.0 / 255.0]);
        assert!((found.l - blue.l).abs() < 0.01 && (found.hue() - blue.hue()).abs() < 0.01);
    }
}
