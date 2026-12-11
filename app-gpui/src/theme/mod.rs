//! The interface's colours: light or dark as the desktop asks, the desktop's
//! accent where it has one, and -- when the listener asks for it -- the
//! playing track's cover.
//!
//! The cover is reduced to one colour ([`palette::seed`]). Everything the
//! theme calls an accent takes that colour's hue at a lightness chosen for the
//! mode, and the window's surfaces lean a little toward it. Nothing is taken
//! from the cover as it is: a cover is a picture, not a palette, and the
//! colours of a picture were not chosen to have text read against them. What
//! is kept is the hue; the lightness is this module's, and it is set so that
//! what is written on the accent can be read (WCAG 4.5:1).
//!
//! A change of track fades from one set of colours to the next, in OKLab,
//! over a quarter of a second.

pub mod palette;

use std::time::Duration;

use gpui_kit::component::{Theme, ThemeColor};
use gpui_kit::{App, AppContext as _, Context, Entity, Global, Hsla, Rgba, Subscription, Task, Window};

use crate::events::Event;
use crate::player::Player;
use palette::Oklab;

/// The setting that turns the cover's colours on.
pub const SETTING: &str = "themeFromAlbumArt";

/// The side of the square a cover is shrunk to before it is looked at. The
/// answer is one colour; four thousand pixels are plenty to find it in.
const THUMBNAIL: u32 = 64;

const FADE: Duration = Duration::from_millis(250);
const FADE_STEPS: u32 = 15;

/// What every accent is derived from, and how much of it is showing: 0 is the
/// plain theme, 1 the cover's.
#[derive(Clone, Copy, Debug, PartialEq)]
struct Tint {
    seed: Oklab,
    strength: f32,
}

pub struct ThemeDriver {
    player: Entity<Player>,
    /// The theme with no cover in it: the mode's colours and the desktop's
    /// accent. What a tint is laid over, and what is gone back to.
    base: ThemeColor,
    shown: Option<Tint>,
    /// The cover the colours on screen, or on their way there, came from.
    track: u64,
    _fade: Option<Task<()>>,
    _look: Option<Task<()>>,
    _subscription: Subscription,
}

struct TheDriver(Entity<ThemeDriver>);

impl Global for TheDriver {}

impl ThemeDriver {
    /// Sets the plain theme and starts following the player.
    pub fn install(player: Entity<Player>, cx: &mut App) {
        Theme::sync_system_appearance(None, cx);
        let base = plain(&player, cx);
        let driver = cx.new(|cx| {
            let subscription = cx.subscribe(&player, |this: &mut Self, _, event, cx| match event {
                Event::TrackChanged { .. } => this.follow(cx),
                Event::EffectApplied { key, .. } if key == SETTING => this.follow(cx),
                _ => {}
            });
            Self {
                player,
                base,
                shown: None,
                track: 0,
                _fade: None,
                _look: None,
                _subscription: subscription,
            }
        });
        cx.set_global(TheDriver(driver.clone()));
        driver.update(cx, |driver, cx| driver.follow(cx));
    }

    /// The desktop went light or dark. The plain theme is the other one now,
    /// and whatever tint is showing is laid over that instead.
    pub fn appearance_changed(window: &mut Window, cx: &mut App) {
        let Some(driver) = cx.try_global::<TheDriver>().map(|driver| driver.0.clone()) else {
            return;
        };
        Theme::sync_system_appearance(Some(window), cx);
        let player = driver.read(cx).player.clone();
        let base = plain(&player, cx);
        driver.update(cx, |driver, cx| {
            driver.base = base;
            driver.paint(cx);
        });
        crate::font::apply(cx);
    }

    /// The seed on screen, if a cover's colours are showing in full.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn settled(cx: &App) -> Option<Option<[f32; 3]>> {
        let driver = cx.try_global::<TheDriver>()?.0.read(cx);
        match driver.shown {
            None => Some(None),
            Some(tint) if tint.strength >= 1.0 => Some(Some(tint.seed.fit())),
            Some(_) => None,
        }
    }

    /// Looks at the playing track's cover, if the setting says to, and heads
    /// for its colours -- or for the plain ones.
    fn follow(&mut self, cx: &mut Context<Self>) {
        let (wanted, track) = {
            let player = self.player.read(cx);
            (player.setting_bool(SETTING), player.now.track)
        };
        self.track = track;
        let cover = if wanted && track != 0 {
            self.player.read(cx).ffi().artwork(track)
        } else {
            Vec::new()
        };
        if cover.is_empty() {
            self._look = None;
            self.head_for(None, cx);
            return;
        }
        // Decoding a cover is the slow part, and a cover can be large.
        let look = cx.background_executor().spawn(async move { seed_of(&cover) });
        self._look = Some(cx.spawn(async move |this, cx| {
            let seed = look.await;
            this.update(cx, |this, cx| {
                // Still the track this was asked about?
                if this.track == track {
                    this.head_for(seed, cx);
                }
            })
            .ok();
        }));
    }

    fn head_for(&mut self, seed: Option<Oklab>, cx: &mut Context<Self>) {
        let from = self.shown;
        let to = seed.map(|seed| Tint { seed, strength: 1.0 });
        if from == to {
            return;
        }
        // Asked to keep still: the colours are simply the new ones.
        if cx.reduce_motion() {
            self._fade = None;
            self.shown = to;
            self.paint(cx);
            return;
        }
        self._fade = Some(cx.spawn(async move |this, cx| {
            for step in 1..=FADE_STEPS {
                cx.background_executor().timer(FADE / FADE_STEPS).await;
                let t = step as f32 / FADE_STEPS as f32;
                // Eased, so the change settles rather than stops.
                let t = 1.0 - (1.0 - t).powi(2);
                let alive = this.update(cx, |this, cx| {
                    this.shown = between(from, to, t);
                    this.paint(cx);
                });
                if alive.is_err() {
                    return;
                }
            }
        }));
    }

    fn paint(&self, cx: &mut App) {
        let colours = match self.shown {
            Some(tint) => {
                let dark = Theme::global(cx).is_dark();
                tinted(&self.base, tint.seed, tint.strength, dark, true)
            }
            None => self.base,
        };
        Theme::update(cx, |theme| theme.colors = colours);
    }
}

/// The colour to theme from, for a cover as its file has it.
fn seed_of(cover: &[u8]) -> Option<Oklab> {
    let picture = image::load_from_memory(cover).ok()?;
    let small = picture.thumbnail(THUMBNAIL, THUMBNAIL).to_rgba8();
    palette::seed(small.as_raw())
}

/// The mode's own colours with the desktop's accent in place of the theme's,
/// where the desktop has one to give.
fn plain(player: &Entity<Player>, cx: &App) -> ThemeColor {
    let theme = Theme::global(cx);
    let base = theme.colors;
    match player.read(cx).ffi().accent_rgb() {
        accent if accent >= 0 => {
            let channel = |shift: i32| ((accent >> shift) & 0xff) as f32 / 255.0;
            let seed = Oklab::from_srgb([channel(16), channel(8), channel(0)]);
            if seed.chroma() < palette::GREY {
                base
            } else {
                tinted(&base, seed, 1.0, theme.is_dark(), false)
            }
        }
        _ => base,
    }
}

/// Where a fade has got to. Two covers blend their seeds; a cover and no
/// cover blend how much of the one seed shows.
fn between(from: Option<Tint>, to: Option<Tint>, t: f32) -> Option<Tint> {
    if t >= 1.0 {
        return to;
    }
    match (from, to) {
        (Some(from), Some(to)) => Some(Tint {
            seed: from.seed.mix(to.seed, t),
            strength: from.strength + (to.strength - from.strength) * t,
        }),
        (Some(from), None) => Some(Tint { strength: from.strength * (1.0 - t), ..from }),
        (None, Some(to)) => Some(Tint { strength: to.strength * t, ..to }),
        (None, None) => None,
    }
}

fn lab(colour: Hsla) -> Oklab {
    let rgba = Rgba::from(colour);
    Oklab::from_srgb([rgba.r, rgba.g, rgba.b])
}

fn hsla(rgb: [f32; 3], alpha: f32) -> Hsla {
    Hsla::from(Rgba { r: rgb[0], g: rgb[1], b: rgb[2], a: alpha })
}

/// How much chroma an accent may carry. Below the floor a seed that only just
/// counts as a colour would make an accent that does not look like one; above
/// the ceiling it shouts.
const ACCENT_CHROMA: (f32, f32) = (0.09, 0.19);

const WHITE: [f32; 3] = [1.0, 1.0, 1.0];
const INK: [f32; 3] = [0.07, 0.07, 0.08];

/// What text needs against what it is written on.
pub const READABLE: f32 = 4.5;

/// The accent for a seed, and what is written on it: the seed's hue at the
/// mode's lightness, moved further if that is what it takes for one of white
/// and ink to be readable on it.
fn accent(seed: Oklab, dark: bool) -> ([f32; 3], [f32; 3]) {
    let chroma = seed.chroma().clamp(ACCENT_CHROMA.0, ACCENT_CHROMA.1);
    let hue = seed.hue();
    // Against a dark window the accent is the light thing, and the other way.
    let (mut lightness, step) = if dark { (0.72_f32, 0.02_f32) } else { (0.52, -0.02) };
    loop {
        let colour = Oklab::from_lch(lightness, chroma, hue).fit();
        let (on_white, on_ink) = (palette::contrast(colour, WHITE), palette::contrast(colour, INK));
        let (written, ratio) = if on_ink >= on_white { (INK, on_ink) } else { (WHITE, on_white) };
        if ratio >= READABLE || !(0.2..=0.9).contains(&lightness) {
            return (colour, written);
        }
        lightness += step;
    }
}

/// The seed's hue at another lightness, for the hover and pressed states.
fn shade(seed: Oklab, from: [f32; 3], by: f32) -> [f32; 3] {
    let at = Oklab::from_srgb(from);
    Oklab::from_lch((at.l + by).clamp(0.0, 1.0), at.chroma(), seed.hue()).fit()
}

/// How light the window's own surfaces, and the bars around them, are brought
/// to so that a tint shows: a floor in the dark, a ceiling in the light.
fn surface_room(dark: bool) -> (f32, f32) {
    if dark { (0.20, 0.24) } else { (0.975, 0.955) }
}

/// `base` with the seed's colours laid over it, `strength` of the way.
/// `surfaces` leans the window's backgrounds toward the seed as well; without
/// it only the accents move, which is what a desktop's accent colour means.
fn tinted(base: &ThemeColor, seed: Oklab, strength: f32, dark: bool, surfaces: bool) -> ThemeColor {
    let mut out = *base;
    // Toward `to`, keeping the alpha the theme gave the field unless told.
    let blend = |from: Hsla, to: [f32; 3], alpha: Option<f32>| {
        let colour = lab(from).mix(Oklab::from_srgb(to), strength).fit();
        let alpha = alpha.map_or(from.a, |alpha| from.a + (alpha - from.a) * strength);
        hsla(colour, alpha)
    };

    let (primary, written) = accent(seed, dark);
    let toward_window = if dark { -1.0 } else { 1.0 };
    let hover = shade(seed, primary, 0.04 * toward_window);
    let active = shade(seed, primary, -0.05 * toward_window);

    out.primary = blend(base.primary, primary, None);
    out.primary_hover = blend(base.primary_hover, hover, None);
    out.primary_active = blend(base.primary_active, active, None);
    out.primary_foreground = blend(base.primary_foreground, written, None);
    out.button_primary = blend(base.button_primary, primary, None);
    out.button_primary_hover = blend(base.button_primary_hover, hover, None);
    out.button_primary_active = blend(base.button_primary_active, active, None);
    out.button_primary_foreground = blend(base.button_primary_foreground, written, None);
    out.sidebar_primary = blend(base.sidebar_primary, primary, None);
    out.sidebar_primary_foreground = blend(base.sidebar_primary_foreground, written, None);
    out.ring = blend(base.ring, primary, None);
    out.caret = blend(base.caret, primary, None);
    out.slider_bar = blend(base.slider_bar, primary, None);
    out.progress_bar = blend(base.progress_bar, primary, None);
    out.link = blend(base.link, primary, None);
    out.link_hover = blend(base.link_hover, hover, None);
    out.link_active = blend(base.link_active, active, None);
    out.drag_border = blend(base.drag_border, primary, None);
    out.list_active_border = blend(base.list_active_border, primary, None);
    out.table_active_border = blend(base.table_active_border, primary, None);
    // Washes: the accent, thin enough to read text through.
    let wash = if dark { 0.34 } else { 0.14 };
    out.selection = blend(base.selection, primary, Some(0.32));
    out.list_active = blend(base.list_active, primary, Some(wash));
    out.table_active = blend(base.table_active, primary, Some(wash));
    out.drop_target = blend(base.drop_target, primary, Some(wash));

    if surfaces {
        // A little of the seed's hue, at a lightness that can hold it. Black
        // and white hold none: a window at either end has to come a short way
        // in before any colour put into it can be seen, and `room` is how far
        // -- at least that light in the dark, at most that light otherwise.
        // Short enough that what is written on it stays as readable as the
        // theme meant; the test below holds it to that.
        let lean = |from: Hsla, chroma: f32, room: Option<f32>| {
            let at = lab(from);
            let lightness = match room {
                Some(room) if dark => at.l.max(room),
                Some(room) => at.l.min(room),
                None => at.l,
            };
            let to = Oklab::from_lch(lightness, chroma.min(seed.chroma()).max(at.chroma()), seed.hue());
            hsla(at.mix(to, strength).fit(), from.a)
        };
        // More in the dark: a dark surface holds far less of a colour than a
        // light one before the eye calls it black, so the same lean that shows
        // on white is lost there.
        let (faint, plain) = if dark { (0.050, 0.075) } else { (0.022, 0.032) };
        let (window, chrome) = surface_room(dark);
        let (window, chrome) = (Some(window), Some(chrome));
        out.background = lean(base.background, faint, window);
        out.popover = lean(base.popover, faint, window);
        out.list = lean(base.list, faint, window);
        out.table = lean(base.table, faint, window);
        out.sidebar = lean(base.sidebar, plain, chrome);
        out.title_bar = lean(base.title_bar, plain, chrome);
        out.tab_bar = lean(base.tab_bar, plain, chrome);
        out.status_bar = lean(base.status_bar, plain, chrome);
        out.table_head = lean(base.table_head, plain, chrome);
        out.list_head = lean(base.list_head, plain, chrome);
        out.muted = lean(base.muted, plain, None);
        out.secondary = lean(base.secondary, plain, None);
        out.accent = lean(base.accent, plain, None);
        out.border = lean(base.border, plain, None);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn what_is_written_on_an_accent_can_be_read() {
        for dark in [false, true] {
            for degrees in (0..360).step_by(5) {
                for chroma in [0.04, 0.1, 0.19, 0.3] {
                    let seed = Oklab::from_lch(0.6, chroma, (degrees as f32).to_radians());
                    let (colour, written) = accent(seed, dark);
                    let ratio = palette::contrast(colour, written);
                    assert!(ratio >= READABLE, "{degrees}° c={chroma} dark={dark}: {ratio}");
                }
            }
        }
    }

    #[test]
    fn a_tinted_window_can_still_be_written_on() {
        // The worst case each way: the surface brought furthest in, carrying
        // the most colour it is given, under the theme's ordinary text and
        // under its quieter text.
        for degrees in (0..360).step_by(15) {
            let hue = (degrees as f32).to_radians();
            let dark = Oklab::from_lch(surface_room(true).1, 0.075, hue).fit();
            let light = Oklab::from_lch(surface_room(false).1, 0.032, hue).fit();
            assert!(palette::contrast(dark, [0.98; 3]) >= 7.0, "{degrees}° dark");
            assert!(palette::contrast(dark, [0.63; 3]) >= READABLE, "{degrees}° dark, muted");
            assert!(palette::contrast(light, [0.04; 3]) >= 7.0, "{degrees}° light");
            // The quieter text is not held to READABLE in the light, because
            // the plain theme does not reach it either: its grey on its own
            // untinted bars is 4.45. This keeps the tint within half a step.
            assert!(palette::contrast(light, [0.45; 3]) >= 4.0, "{degrees}° light, muted");
        }
    }

    #[test]
    fn an_accent_stands_out_from_its_window() {
        // 3:1 is what WCAG asks of a control against what is around it.
        for degrees in (0..360).step_by(15) {
            let seed = Oklab::from_lch(0.6, 0.15, (degrees as f32).to_radians());
            assert!(palette::contrast(accent(seed, false).0, WHITE) >= 3.0, "{degrees}° light");
            assert!(palette::contrast(accent(seed, true).0, [0.1; 3]) >= 3.0, "{degrees}° dark");
        }
    }

    #[test]
    fn a_fade_starts_where_it_was_and_ends_where_it_is_going() {
        let red = Tint { seed: Oklab::from_lch(0.6, 0.2, 0.5), strength: 1.0 };
        let blue = Tint { seed: Oklab::from_lch(0.5, 0.15, 4.5), strength: 1.0 };
        assert_eq!(between(Some(red), Some(blue), 0.0), Some(red));
        assert_eq!(between(Some(red), Some(blue), 1.0), Some(blue));
        assert_eq!(between(Some(red), None, 1.0), None);
        assert_eq!(between(None, Some(blue), 0.5).map(|tint| tint.strength), Some(0.5));
        // On the way out it is still the old cover's colour, only less of it.
        assert_eq!(between(Some(red), None, 0.25).map(|tint| tint.seed), Some(red.seed));
    }
}
