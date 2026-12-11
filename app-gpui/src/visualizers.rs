//! The painted tools: spectrum, oscilloscope, level meter, envelope.
//!
//! All four are one kind of view. Each frame it asks the bridge to advance its
//! analysis by the time that has passed, takes the finished numbers, and
//! paints them; then, while there is anything moving, asks for the next frame.
//! The analysis itself is core's and stays in C++ (`Bridge.cpp`'s `Visuals`).
//! The drawing is the GTK player's (`Visualizers.cpp`, `Meters.cpp`), shape
//! for shape.

use std::cell::Cell;
use std::rc::Rc;
use std::time::Instant;

use gpui_kit::component::menu::{ContextMenuExt as _, PopupMenu, PopupMenuItem};
use gpui_kit::component::{ActiveTheme as _, h_flex, v_flex};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, App, Bounds, Context, Entity, EventEmitter, Hsla, InteractiveElement as _,
    IntoElement, ParentElement as _, PathBuilder, Pixels, Render, Rgba, Role, SharedString,
    StatefulInteractiveElement as _, Styled as _, Window, canvas, div, linear_color_stop,
    linear_gradient, point, px,
};

use crate::ffi::ffi::{MeterChannel, MeterFrame, ScopeFrame, SpectrumFrame};
use crate::paint::{parse_colour, rect};
use crate::player::Player;
use crate::tr::{tr, trf};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Spectrum,
    Scope,
    Meter,
    /// The Signal Inspector's meter: the same drawing over a meter of its own.
    InspectorMeter,
    Envelope,
}

impl Kind {
    /// The bit `visuals_tick` knows this one by.
    fn is_meter(self) -> bool {
        matches!(self, Kind::Meter | Kind::InspectorMeter)
    }

    fn bit(self) -> u32 {
        match self {
            Kind::Spectrum => 1,
            Kind::Scope => 2,
            Kind::Meter => 4,
            Kind::InspectorMeter => 16,
            Kind::Envelope => 8,
        }
    }
}

/// The view asks for the preferences, where the rest of its settings are.
pub struct SettingsRequested;

/// The longest a frame is allowed to claim to have taken. A window that was
/// hidden for a minute did not miss a minute of audio it should now catch up on.
const LONGEST_FRAME: f64 = 0.25;

const GRID_LINES_DB: [f64; 7] = [-10., -20., -30., -40., -50., -60., -70.];
const GRID_ALPHA: f32 = 22. / 255.;
const SPLIT_ALPHA: f32 = 48. / 255.;
const SCOPE_PADDING: f32 = 2.;
const FILL_ALPHA: f32 = 90. / 255.;
const CENTRE_ALPHA: f32 = 70. / 255.;

enum Frame {
    None,
    Spectrum(SpectrumFrame),
    Scope(ScopeFrame),
    Meter(MeterFrame),
    Envelope(Vec<f32>),
}

pub struct Visual {
    player: Entity<Player>,
    kind: Kind,
    /// Shown, so worth advancing. Whether there is audio is the player's to say.
    active: bool,
    last: Option<Instant>,
    /// How wide the last frame was painted, which the next one is sized by.
    width: Rc<Cell<f32>>,
    frame: Frame,
}

impl EventEmitter<SettingsRequested> for Visual {}

impl Visual {
    pub fn new(player: Entity<Player>, kind: Kind) -> Self {
        Self { player, kind, active: false, last: None, width: Rc::new(Cell::new(320.)), frame: Frame::None }
    }

    /// Starts or stops following the audio. A view that is not on screen is
    /// stopped, and forgets what it was showing.
    pub fn set_active(&mut self, active: bool, cx: &mut Context<Self>) {
        if self.active == active {
            return;
        }
        self.active = active;
        self.last = None;
        if !active {
            let bit = self.kind.bit();
            self.player.update(cx, |player, _| player.ffi_mut().visuals_reset(bit));
            self.frame = Frame::None;
        }
        cx.notify();
    }

    /// The last frame had something in it: a band above the floor, a trace,
    /// a level, a column that is not silence.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn has_signal(&self) -> bool {
        match &self.frame {
            Frame::None => false,
            Frame::Spectrum(frame) => frame.bands.iter().any(|&band| band > 0.),
            Frame::Scope(frame) => frame.trace.iter().any(|&value| value != 0.),
            Frame::Meter(frame) => frame.left.peak > 0. || frame.right.peak > 0.,
            Frame::Envelope(columns) => columns.iter().any(|&value| value != 0.),
        }
    }

    /// Advances the analysis and takes the new frame. True while there is
    /// reason to come back for another.
    fn advance(&mut self, cx: &mut Context<Self>) -> bool {
        let playing = {
            let player = self.player.read(cx);
            player.playing && !player.paused
        };
        if !self.active {
            return false;
        }
        let now = Instant::now();
        let elapsed =
            self.last.map_or(0.0, |last| now.duration_since(last).as_secs_f64()).min(LONGEST_FRAME);

        // The oscilloscope has a frame rate of its own, a setting; between
        // its frames the last one stands.
        if let (Kind::Scope, Frame::Scope(frame)) = (self.kind, &self.frame) {
            if playing && elapsed < 1.0 / f64::from(frame.frame_rate.max(1)) {
                return true;
            }
        }
        self.last = Some(now);

        let (bit, width) = (self.kind.bit(), self.width.get());
        let kind = self.kind;
        self.frame = self.player.update(cx, |player, _| {
            if !playing && !kind.is_meter() {
                // Nothing to read; what stands is the cleared view.
                player.ffi_mut().visuals_reset(bit);
            }
            player.ffi_mut().visuals_tick(bit, elapsed, playing, width as i32);
            match kind {
                Kind::Spectrum => Frame::Spectrum(player.ffi().spectrum_frame()),
                Kind::Scope => Frame::Scope(player.ffi_mut().scope_frame(width.max(1.) as usize)),
                Kind::Meter => Frame::Meter(player.ffi().meter_frame(false)),
                Kind::InspectorMeter => Frame::Meter(player.ffi().meter_frame(true)),
                Kind::Envelope => Frame::Envelope(player.ffi().envelope_frame()),
            }
        });

        // The meter goes on falling after the music stops, and is done when
        // it has landed.
        match &self.frame {
            Frame::Meter(meter) => playing || meter.left.holding || meter.right.holding,
            _ => playing,
        }
    }

    fn set(&mut self, key: &str, value: &str, cx: &mut Context<Self>) {
        self.player.update(cx, |player, _| player.set_setting(key, value));
        cx.notify();
    }

    fn flip(&mut self, key: &str, cx: &mut Context<Self>) {
        let on = self.player.read(cx).setting_bool(key);
        self.player.update(cx, |player, _| player.set_setting_bool(key, !on));
        cx.notify();
    }

    fn menu(&self, popup: PopupMenu, cx: &App, view: Entity<Self>) -> PopupMenu {
        let player = self.player.read(cx);
        let choice = |popup: PopupMenu, label: String, key: &'static str, value: &'static str| {
            let view = view.clone();
            popup.item(
                PopupMenuItem::new(label).checked(player.setting(key) == value).on_click(
                    move |_, _, cx| view.update(cx, |view, cx| view.set(key, value, cx)),
                ),
            )
        };
        let toggle = |popup: PopupMenu, label: String, key: &'static str| {
            let view = view.clone();
            popup.item(
                PopupMenuItem::new(label)
                    .checked(player.setting_bool(key))
                    .on_click(move |_, _, cx| view.update(cx, |view, cx| view.flip(key, cx))),
            )
        };
        let preferences = |popup: PopupMenu| {
            let view = view.clone();
            popup.separator().item(PopupMenuItem::new(tr("Preferences…")).on_click(
                move |_, _, cx| view.update(cx, |_, cx| cx.emit(SettingsRequested)),
            ))
        };
        match self.kind {
            Kind::Spectrum => {
                let key = "spectrumChannels";
                let mut popup = popup;
                popup = choice(popup, tr("Mono"), key, "mono");
                popup = choice(popup, tr("Left"), key, "left");
                popup = choice(popup, tr("Right"), key, "right");
                popup = choice(popup, tr("Stereo, mirrored"), key, "mirrored");
                popup = choice(popup, tr("Stereo, stacked"), key, "stacked");
                popup = choice(popup, tr("Stereo, overlaid"), key, "overlaid");
                popup = toggle(popup.separator(), tr("Show peak markers"), "spectrumShowPeaks");
                preferences(popup)
            }
            Kind::Scope => {
                let key = "scopeChannels";
                let mut popup = popup;
                popup = choice(popup, tr("Mono"), key, "mono");
                popup = choice(popup, tr("Left"), key, "left");
                popup = choice(popup, tr("Right"), key, "right");
                popup = choice(popup, tr("Stereo, stacked"), key, "stacked");
                popup = choice(popup, tr("Stereo, overlaid"), key, "overlaid");
                popup = toggle(popup.separator(), tr("Hold a steady tone still"), "scopeTrigger");
                popup = toggle(popup, tr("Fill under the trace"), "scopeFill");
                popup = toggle(popup, tr("Logarithmic scale"), "scopeLogScale");
                preferences(popup)
            }
            Kind::Meter | Kind::InspectorMeter | Kind::Envelope => popup,
        }
    }
}

// --- colours ---------------------------------------------------------------------

/// Darker for a factor above 100, lighter below it: each channel × 100 / factor.
fn shade(colour: Hsla, factor: f32) -> Hsla {
    let rgba = Rgba::from(colour);
    let scale = |channel: f32| (channel * 100. / factor).clamp(0., 1.);
    Rgba { r: scale(rgba.r), g: scale(rgba.g), b: scale(rgba.b), a: rgba.a }.into()
}

fn mix(from: Hsla, to: Hsla, amount: f32) -> Hsla {
    let (a, b) = (Rgba::from(from), Rgba::from(to));
    let lerp = |x: f32, y: f32| x + (y - x) * amount;
    Rgba { r: lerp(a.r, b.r), g: lerp(a.g, b.g), b: lerp(a.b, b.b), a: lerp(a.a, b.a) }.into()
}

fn white(alpha: f32) -> Hsla {
    Rgba { r: 1., g: 1., b: 1., a: alpha }.into()
}

fn colour_or(text: &str, fallback: u32) -> Hsla {
    parse_colour(text).unwrap_or_else(|| gpui_kit::rgb(fallback).into())
}

// --- the spectrum ----------------------------------------------------------------

fn paint_spectrum(frame: &SpectrumFrame, bounds: Bounds<Pixels>, window: &mut Window) {
    window.paint_quad(gpui_kit::fill(bounds, gpui_kit::rgb(0x121214)));
    if frame.bands.is_empty() {
        return;
    }
    let (left, top) = (f32::from(bounds.left()), f32::from(bounds.top()));
    let (width, height) = (f32::from(bounds.size.width), f32::from(bounds.size.height));
    if width <= 0. || height <= 0. {
        return;
    }
    let bar = colour_or(&frame.bar_colour, 0xff8000);
    let peak = colour_or(&frame.peak_colour, 0xff3b30);
    let floor = frame.floor_db;

    let grid = |window: &mut Window, y0: f32, h: f32, flipped: bool| {
        for decibels in GRID_LINES_DB {
            if decibels <= floor {
                continue;
            }
            let level = ((decibels - floor) / -floor) as f32;
            let y = if flipped { y0 + level * h } else { y0 + h - level * h };
            rect(window, px(left), px(y.round()), px(width), px(1.), white(GRID_ALPHA));
        }
    };
    let bars = |window: &mut Window,
                bands: &[f32],
                peaks: &[f32],
                y0: f32,
                h: f32,
                flipped: bool,
                bar: Hsla,
                peak: Hsla| {
        if bands.is_empty() || h <= 0. {
            return;
        }
        let slot = width / bands.len() as f32;
        let bar_width = (slot - slot / 3.).max(1.);
        let (dark, light) = (shade(bar, 160.), shade(bar, 80.));
        for (band, &level) in bands.iter().enumerate() {
            if level <= 0. {
                continue;
            }
            let length = level.min(1.) * h;
            let x = left + band as f32 * slot;
            let y = if flipped { y0 } else { y0 + h - length };
            // The gradient runs the full height, dark at the base; a bar
            // shows as much of it as it is tall.
            let tip = mix(dark, light, level.min(1.));
            let (from, to) = if flipped { (dark, tip) } else { (tip, dark) };
            window.paint_quad(gpui_kit::fill(
                Bounds::new(point(px(x), px(y)), gpui_kit::size(px(bar_width), px(length))),
                linear_gradient(180., linear_color_stop(from, 0.), linear_color_stop(to, 1.)),
            ));
        }
        if !frame.show_peaks {
            return;
        }
        for (band, &held) in peaks.iter().enumerate() {
            if held <= 0. {
                continue;
            }
            let x = left + band as f32 * slot;
            let y = if flipped { y0 + held.min(1.) * h } else { y0 + h - held.min(1.) * h };
            rect(window, px(x), px(y.round()), px(bar_width), px(1.), peak);
        }
    };

    match frame.channels {
        // Mirrored: left above growing up, right below growing down.
        3 => {
            let half = (height / 2.).floor();
            grid(window, top, half, false);
            grid(window, top + half, height - half, true);
            bars(window, &frame.bands, &frame.peaks, top, half, false, bar, peak);
            bars(window, &frame.right_bands, &frame.right_peaks, top + half, height - half, true, bar, peak);
            rect(window, px(left), px(top + half), px(width), px(1.), white(SPLIT_ALPHA));
        }
        // Stacked: both growing up, one above the other.
        4 => {
            let half = (height / 2.).floor();
            grid(window, top, half, false);
            grid(window, top + half, height - half, false);
            bars(window, &frame.bands, &frame.peaks, top, half, false, bar, peak);
            bars(window, &frame.right_bands, &frame.right_peaks, top + half, height - half, false, bar, peak);
            rect(window, px(left), px(top + half), px(width), px(1.), white(SPLIT_ALPHA));
        }
        // Overlaid: the right channel behind, darker.
        5 => {
            grid(window, top, height, false);
            bars(window, &frame.right_bands, &frame.right_peaks, top, height, false, shade(bar, 160.), shade(peak, 160.));
            bars(window, &frame.bands, &frame.peaks, top, height, false, bar, peak);
        }
        _ => {
            grid(window, top, height, false);
            bars(window, &frame.bands, &frame.peaks, top, height, false, bar, peak);
        }
    }
}

// --- the oscilloscope ------------------------------------------------------------

fn paint_trace(
    frame: &ScopeFrame,
    columns: &[f32],
    bounds: Bounds<Pixels>,
    colour: Hsla,
    window: &mut Window,
) {
    let (left, top) = (f32::from(bounds.left()), f32::from(bounds.top()));
    let (width, height) = (f32::from(bounds.size.width), f32::from(bounds.size.height));
    if width <= 0. || height <= 0. {
        return;
    }
    let centre = top + height / 2.;
    let amplitude = (height / 2. - SCOPE_PADDING).max(1.);
    rect(window, px(left), px(centre.round()), px(width), px(1.), colour.opacity(CENTRE_ALPHA));

    let count = columns.len() / 2;
    if count == 0 {
        return;
    }
    let y = |value: f32| centre - value * amplitude;
    let low = |column: usize| columns[column * 2];
    let high = |column: usize| columns[column * 2 + 1];
    let stroke = frame.stroke as f32;

    // Fewer samples than pixels: there is a curve to draw through them.
    if frame.frames <= count {
        let x = |column: usize| left + column as f32 + 0.5;
        if frame.fill {
            let mut path = PathBuilder::fill();
            path.move_to(point(px(x(0)), px(centre)));
            for column in 0..count {
                path.line_to(point(px(x(column)), px(y(high(column)))));
            }
            path.line_to(point(px(x(count - 1)), px(centre)));
            path.close();
            if let Ok(path) = path.build() {
                window.paint_path(path, colour.opacity(FILL_ALPHA));
            }
        }
        let mut path = PathBuilder::stroke(px(stroke));
        path.move_to(point(px(x(0)), px(y(high(0)))));
        for column in 1..count {
            path.line_to(point(px(x(column)), px(y(high(column)))));
        }
        if let Ok(path) = path.build() {
            window.paint_path(path, colour);
        }
        return;
    }

    // More samples than pixels: each column is the range it covered, joined
    // to its neighbour so that a steep edge does not leave a gap.
    let half = stroke / 2.;
    for column in 0..count {
        let mut upper = y(high(column));
        let mut lower = y(low(column));
        if column > 0 {
            upper = upper.min(y(low(column - 1)));
            lower = lower.max(y(high(column - 1)));
        }
        let x = px(left + column as f32);
        if frame.fill {
            let above = upper.min(centre);
            let below = lower.max(centre);
            rect(window, x, px(above), px(1.), px(below - above), colour.opacity(FILL_ALPHA));
        }
        rect(window, x, px(upper - half), px(1.), px(lower - upper + stroke), colour);
    }
}

fn paint_scope(frame: &ScopeFrame, bounds: Bounds<Pixels>, window: &mut Window) {
    window.paint_quad(gpui_kit::fill(bounds, colour_or(&frame.background, 0x121214)));
    let colour = colour_or(&frame.colour, 0x30d158);
    match frame.channels {
        // Stacked.
        3 => {
            let half = (bounds.size.height / 2.).floor();
            let upper = Bounds::new(bounds.origin, gpui_kit::size(bounds.size.width, half));
            let lower = Bounds::new(
                point(bounds.left(), bounds.top() + half),
                gpui_kit::size(bounds.size.width, bounds.size.height - half),
            );
            paint_trace(frame, &frame.trace, upper, colour, window);
            paint_trace(frame, &frame.second, lower, colour, window);
        }
        // Overlaid: the right channel behind, darker.
        4 => {
            paint_trace(frame, &frame.second, bounds, shade(colour, 160.), window);
            paint_trace(frame, &frame.trace, bounds, colour, window);
        }
        _ => paint_trace(frame, &frame.trace, bounds, colour, window),
    }
}

// --- the envelope ----------------------------------------------------------------

fn paint_envelope(columns: &[f32], bounds: Bounds<Pixels>, text: Hsla, accent: Hsla, window: &mut Window) {
    let (left, top) = (f32::from(bounds.left()), f32::from(bounds.top()));
    let (width, height) = (f32::from(bounds.size.width), f32::from(bounds.size.height));
    if width <= 0. || height <= 0. {
        return;
    }
    let middle = height / 2.;
    rect(window, px(left), px(top + middle - 0.5), px(width), px(1.), text.opacity(0.2));
    let count = columns.len() / 2;
    if count == 0 {
        return;
    }
    let step = width / count as f32;
    for column in 0..count {
        let (low, high) = (columns[column * 2], columns[column * 2 + 1]);
        let y0 = middle - high * middle;
        let y1 = middle - low * middle;
        rect(
            window,
            px(left + column as f32 * step),
            px(top + y0),
            px(step.max(1.)),
            px((y1 - y0).max(1.)),
            accent,
        );
    }
}

// --- the meter -------------------------------------------------------------------

fn meter_row(
    id: &'static str,
    name: &'static str,
    spoken: String,
    channel: MeterChannel,
    text: Hsla,
    accent: Hsla,
) -> AnyElement {
    let lamp: Hsla = if channel.clipped {
        Rgba { r: 0.88, g: 0.11, b: 0.14, a: 1. }.into()
    } else {
        text.opacity(0.12)
    };
    h_flex()
        .id(id)
        .role(Role::Meter)
        .aria_label(spoken)
        .aria_min_numeric_value(-60.)
        .aria_max_numeric_value(0.)
        .aria_numeric_value(channel.peak_db.clamp(-60., 0.))
        .aria_value(format!("{:.0} dB", channel.peak_db.clamp(-60., 0.)))
        .flex_1()
        .min_h(px(4.))
        .gap_1()
        .child(div().w(px(14.)).text_xs().text_color(text.opacity(0.75)).child(name))
        .child(
            canvas(
                |_, _, _| (),
                move |bounds, (), window, _| {
                    let (x, y) = (bounds.left(), bounds.top());
                    let (span, height) = (f32::from(bounds.size.width), bounds.size.height);
                    rect(window, x, y, px(span), height, text.opacity(0.12));
                    rect(window, x, y, px(span * channel.peak), height, accent.opacity(0.45));
                    rect(window, x, y, px(span * channel.rms), height, accent);
                    if channel.holding {
                        rect(window, x + px(span * channel.hold - 1.), y, px(2.), height, text);
                    }
                },
            )
            .flex_1()
            .h_full(),
        )
        .child(div().w(px(10.)).h_full().bg(lamp))
        .into_any_element()
}

impl Render for Visual {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        if self.advance(cx) {
            window.request_animation_frame();
        }
        let theme = cx.theme();
        let (text, accent) = (theme.foreground, theme.primary);
        let width = self.width.clone();
        let view = cx.entity();

        let (label, body): (String, AnyElement) = match (&self.kind, &self.frame) {
            (Kind::Meter | Kind::InspectorMeter, frame) => {
                let meter = match frame {
                    Frame::Meter(meter) => *meter,
                    _ => MeterFrame::default(),
                };
                let body = v_flex()
                    .id("meter-rows")
                    .size_full()
                    .p_1p5()
                    .gap_1p5()
                    // A click acknowledges the clip lamps.
                    .on_click(cx.listener(|view, _, _, cx| {
                        let inspector = view.kind == Kind::InspectorMeter;
                        view.player
                            .update(cx, |player, _| player.ffi_mut().meter_clear_clip(inspector));
                        cx.notify();
                    }))
                    .child(meter_row("meter-left", "L", tr("Left level"), meter.left, text, accent))
                    .child(meter_row("meter-right", "R", tr("Right level"), meter.right, text, accent))
                    .into_any_element();
                (tr("Level meter"), body)
            }
            (kind, frame) => {
                let label = match kind {
                    Kind::Spectrum => tr("Spectrum"),
                    Kind::Scope => tr("Oscilloscope"),
                    _ => tr("Envelope"),
                };
                let spectrum = if let Frame::Spectrum(frame) = frame { Some(frame.clone()) } else { None };
                let scope = if let Frame::Scope(frame) = frame { Some(frame.clone()) } else { None };
                let envelope = if let Frame::Envelope(frame) = frame { Some(frame.clone()) } else { None };
                let kind = *kind;
                let body = canvas(
                    move |bounds, _, _| width.set(f32::from(bounds.size.width)),
                    move |bounds, (), window, _| match kind {
                        Kind::Spectrum => {
                            paint_spectrum(&spectrum.unwrap_or_default(), bounds, window);
                        }
                        Kind::Scope => paint_scope(&scope.unwrap_or_default(), bounds, window),
                        _ => paint_envelope(&envelope.unwrap_or_default(), bounds, text, accent, window),
                    },
                )
                .size_full()
                .into_any_element();
                (label, body)
            }
        };
        let label: SharedString = label.into();
        let hint = match self.kind {
            Kind::Spectrum | Kind::Scope => trf("%s. Options are in the context menu.", &[&label]),
            _ => label.to_string(),
        };

        div()
            .id("visual")
            .role(if self.kind.is_meter() { Role::Group } else { Role::Image })
            .aria_label(hint)
            .when(self.kind == Kind::InspectorMeter, |this| this.w_full().h(px(56.)))
            .when(self.kind == Kind::Meter, |this| this.size_full().min_w(px(320.)).min_h(px(64.)))
            // As large as the pane it is in, and no smaller than it can be read.
            .when(!self.kind.is_meter(), |this| this.size_full().min_w(px(320.)).min_h(px(120.)))
            .child(body)
            .context_menu(move |popup, _, cx| {
                let entity = view.clone();
                let cx: &App = cx;
                view.read(cx).menu(popup, cx, entity)
            })
    }
}

#[cfg(test)]
mod tests {
    use gpui_kit::{Hsla, Rgba};

    use super::shade;

    #[test]
    fn shade_darkens_above_a_hundred_and_lightens_below() {
        let orange: Hsla = Rgba { r: 1.0, g: 0.5, b: 0.0, a: 1.0 }.into();
        let dark = Rgba::from(shade(orange, 160.));
        let light = Rgba::from(shade(orange, 80.));
        assert!((dark.r - 0.625).abs() < 0.01 && (dark.g - 0.3125).abs() < 0.01);
        assert!((light.r - 1.0).abs() < 0.01 && (light.g - 0.625).abs() < 0.01);
    }
}
