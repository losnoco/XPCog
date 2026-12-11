//! Small things every painted element wants.

use gpui_kit::{Bounds, Hsla, Pixels, Rgba, Window, fill, point, px, size};

/// `#RRGGBB` as a colour, or `None` for anything else — an empty setting
/// included, which is how "use the theme's" is spelled.
pub fn parse_colour(text: &str) -> Option<Hsla> {
    let hex = text.trim().strip_prefix('#')?;
    if hex.len() != 6 {
        return None;
    }
    let value = u32::from_str_radix(hex, 16).ok()?;
    let channel = |shift: u32| ((value >> shift) & 0xff) as f32 / 255.0;
    Some(Rgba { r: channel(16), g: channel(8), b: channel(0), a: 1.0 }.into())
}

/// A filled rectangle, in the units the element was laid out in.
pub fn rect(window: &mut Window, x: Pixels, y: Pixels, width: Pixels, height: Pixels, colour: Hsla) {
    if width <= px(0.) || height <= px(0.) {
        return;
    }
    window.paint_quad(fill(Bounds::new(point(x, y), size(width, height)), colour));
}

/// A filled rectangle with every corner rounded by `radius`.
pub fn rounded(
    window: &mut Window,
    x: Pixels,
    y: Pixels,
    width: Pixels,
    height: Pixels,
    radius: Pixels,
    colour: Hsla,
) {
    if width <= px(0.) || height <= px(0.) {
        return;
    }
    window.paint_quad(
        fill(Bounds::new(point(x, y), size(width, height)), colour).corner_radii(radius),
    );
}

#[cfg(test)]
mod tests {
    use super::parse_colour;

    #[test]
    fn colours_are_six_hex_digits_or_nothing() {
        assert!(parse_colour("#ff8000").is_some());
        assert!(parse_colour(" #FF8000 ").is_some());
        assert!(parse_colour("").is_none());
        assert!(parse_colour("ff8000").is_none());
        assert!(parse_colour("#ff80").is_none());
        assert!(parse_colour("#gg8000").is_none());
    }
}
