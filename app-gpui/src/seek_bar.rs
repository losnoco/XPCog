//! The seek bar: a slider, or the track's waveform with a playhead on it.
//!
//! Both are painted here, because the two have to behave as one control — the
//! same press, drag and release, the same keys, the same name to a screen
//! reader — and differ only in what is drawn behind the playhead. The waveform
//! is the one the GTK player drew (`SeekBar.cpp`), column for column.
//!
//! A drag does not seek as it goes. It *scrubs*: the clock follows the pointer,
//! and the engine is asked once, on release. Seeking a compressed stream forty
//! times a second sounds like it.

use gpui_kit::component::ActiveTheme as _;
use gpui_kit::{
    App, Bounds, Context, DispatchPhase, Entity, EventEmitter, FocusHandle, Focusable, Hitbox,
    HitboxBehavior, Hsla, InteractiveElement as _, IntoElement, KeyDownEvent, MouseButton,
    MouseDownEvent, MouseMoveEvent, MouseUpEvent, ParentElement as _, Pixels, Render, Role,
    StatefulInteractiveElement as _,
    Styled as _, Window, canvas, div, px,
};

use crate::ffi::ffi::{self, Waveform};
use crate::paint::{parse_colour, rect, rounded};
use crate::player::Player;
use crate::tr::tr;

const GROOVE_HEIGHT: f32 = 4.;
const THUMB_RADIUS: f32 = 6.;
const MARGIN: f32 = THUMB_RADIUS + 1.;
const WAVEFORM_PADDING: f32 = 2.;
const PLAYHEAD_WIDTH: f32 = 2.;
const LOG_FLOOR_DB: f64 = -48.0;
const PEAK_ALPHA: f32 = 55. / 255.;
const RMS_ALPHA: f32 = 120. / 255.;
const THUMB_OUTLINE_ALPHA: f32 = 210. / 255.;
const GROOVE_ALPHA: f32 = 0.22;
/// The plain bar's height; the waveform's is a setting.
const PLAIN_HEIGHT: f32 = 20.;

/// What the arrow keys and Page Up/Down move by, in seconds.
const STEP: f64 = 5.0;
const PAGE: f64 = 30.0;

pub enum SeekEvent {
    /// The listener let go, or pressed a key: go there.
    Seek(f64),
    /// The pointer is being dragged: show this time, change nothing.
    Scrub(f64),
}

/// How the waveform is drawn. `Preferences → Appearance`.
#[derive(Clone, Debug, PartialEq)]
pub struct WaveformStyle {
    pub rectified: bool,
    pub logarithmic: bool,
    pub height: f32,
    /// `None` is the theme's accent, which is what follows the system — and the
    /// album art, when that is on.
    pub played: Option<Hsla>,
    /// `None` is a shade of the text colour, which is what follows light and dark.
    pub unplayed: Option<Hsla>,
}

impl WaveformStyle {
    pub fn from_settings(player: &Player) -> Self {
        Self {
            rectified: player.setting_bool("waveformRectified"),
            logarithmic: player.setting_bool("waveformLogScale"),
            height: player.setting_i32("waveformHeight").clamp(20, 80) as f32,
            played: parse_colour(&player.setting("waveformPlayedColor")),
            unplayed: parse_colour(&player.setting("waveformUnplayedColor")),
        }
    }
}

pub struct SeekBar {
    focus: FocusHandle,
    duration: f64,
    position: f64,
    /// A press is down on the bar.
    pressed: bool,
    waveform_mode: bool,
    style: WaveformStyle,
    waveform: Waveform,
}

impl EventEmitter<SeekEvent> for SeekBar {}

impl Focusable for SeekBar {
    fn focus_handle(&self, _: &App) -> FocusHandle {
        self.focus.clone()
    }
}

impl SeekBar {
    pub fn new(waveform_mode: bool, style: WaveformStyle, cx: &mut Context<Self>) -> Self {
        Self {
            focus: cx.focus_handle(),
            duration: 0.0,
            position: 0.0,
            pressed: false,
            waveform_mode,
            style,
            waveform: Waveform::default(),
        }
    }

    pub fn scrubbing(&self) -> bool {
        self.pressed
    }

    pub fn set_duration(&mut self, seconds: f64, cx: &mut Context<Self>) {
        let clamped = seconds.max(0.0);
        if self.duration != clamped {
            self.duration = clamped;
            self.position = self.position.min(clamped);
            cx.notify();
        }
    }

    pub fn set_position(&mut self, seconds: f64, cx: &mut Context<Self>) {
        if self.pressed {
            return; // the pointer has it
        }
        let clamped = seconds.clamp(0.0, self.duration);
        if self.position != clamped {
            self.position = clamped;
            cx.notify();
        }
    }

    pub fn set_waveform_mode(&mut self, on: bool, cx: &mut Context<Self>) {
        self.waveform_mode = on;
        cx.notify();
    }

    pub fn set_style(&mut self, style: WaveformStyle, cx: &mut Context<Self>) {
        if self.style != style {
            self.style = style;
            cx.notify();
        }
    }

    pub fn set_waveform(&mut self, waveform: Waveform, cx: &mut Context<Self>) {
        self.waveform = waveform;
        cx.notify();
    }

    pub fn waveform(&self) -> &Waveform {
        &self.waveform
    }

    /// The waveform is drawn only when there is one to draw; until then the
    /// plain bar stands in, so the control never disappears.
    fn painted(&self) -> bool {
        self.waveform_mode && self.duration > 0.0 && self.waveform.bucket_count > 0
    }

    fn height(&self) -> f32 {
        if self.waveform_mode { self.style.height } else { PLAIN_HEIGHT }
    }

    fn position_at(&self, x: Pixels, bounds: Bounds<Pixels>) -> f64 {
        let span = f32::from(bounds.size.width) - 2. * MARGIN;
        if span <= 0. || self.duration <= 0.0 {
            return 0.0;
        }
        let fraction = ((f32::from(x - bounds.left()) - MARGIN) / span).clamp(0., 1.);
        f64::from(fraction) * self.duration
    }

    fn press(&mut self, x: Pixels, bounds: Bounds<Pixels>, cx: &mut Context<Self>) {
        if self.duration <= 0.0 {
            return; // nothing to seek within
        }
        self.pressed = true;
        self.position = self.position_at(x, bounds);
        cx.emit(SeekEvent::Scrub(self.position));
        cx.notify();
    }

    fn drag(&mut self, x: Pixels, bounds: Bounds<Pixels>, cx: &mut Context<Self>) {
        if !self.pressed {
            return;
        }
        self.position = self.position_at(x, bounds);
        cx.emit(SeekEvent::Scrub(self.position));
        cx.notify();
    }

    fn release(&mut self, x: Pixels, bounds: Bounds<Pixels>, cx: &mut Context<Self>) {
        if !self.pressed {
            return;
        }
        self.position = self.position_at(x, bounds);
        self.pressed = false;
        cx.emit(SeekEvent::Seek(self.position));
        cx.notify();
    }

    fn key(&mut self, event: &KeyDownEvent, _: &mut Window, cx: &mut Context<Self>) {
        if self.duration <= 0.0 {
            return;
        }
        let target = match event.keystroke.key.as_str() {
            "left" | "down" => self.position - STEP,
            "right" | "up" => self.position + STEP,
            "pagedown" => self.position - PAGE,
            "pageup" => self.position + PAGE,
            "home" => 0.0,
            "end" => self.duration,
            _ => return,
        };
        cx.stop_propagation();
        self.position = target.clamp(0.0, self.duration);
        cx.emit(SeekEvent::Seek(self.position));
        cx.notify();
    }
}

/// Everything the paint closure needs, copied out so it borrows nothing.
struct Frame {
    duration: f64,
    position: f64,
    painted: bool,
    focused: bool,
    style: WaveformStyle,
    waveform: Waveform,
    foreground: Hsla,
    accent: Hsla,
    ring: Hsla,
}

fn thumb_centre(frame: &Frame, left: f32, span: f32) -> f32 {
    let fraction = if frame.duration > 0.0 { frame.position / frame.duration } else { 0.0 };
    left + (fraction as f32 * span).floor()
}

fn paint_plain(frame: &Frame, bounds: Bounds<Pixels>, window: &mut Window) {
    let left = f32::from(bounds.left()) + MARGIN;
    let span = (f32::from(bounds.size.width) - 2. * MARGIN).max(0.);
    let centre_y = f32::from(bounds.top()) + f32::from(bounds.size.height) / 2.;
    let top = centre_y - GROOVE_HEIGHT / 2.;
    let radius = px(GROOVE_HEIGHT / 2.);

    rounded(window, px(left), px(top), px(span), px(GROOVE_HEIGHT), radius, frame.foreground.opacity(GROOVE_ALPHA));
    if frame.duration <= 0.0 {
        return;
    }
    let thumb = thumb_centre(frame, left, span);
    rounded(window, px(left), px(top), px(thumb - left), px(GROOVE_HEIGHT), radius, frame.accent);
    if frame.focused {
        let ring = THUMB_RADIUS + 3.;
        rounded(window, px(thumb - ring), px(centre_y - ring), px(2. * ring), px(2. * ring), px(ring), frame.ring.opacity(0.5));
    }
    rounded(
        window,
        px(thumb - THUMB_RADIUS),
        px(centre_y - THUMB_RADIUS),
        px(2. * THUMB_RADIUS),
        px(2. * THUMB_RADIUS),
        px(THUMB_RADIUS),
        frame.accent,
    );
}

fn paint_waveform(frame: &Frame, bounds: Bounds<Pixels>, window: &mut Window) {
    let shape = &frame.waveform;
    let left = f32::from(bounds.left()) + MARGIN;
    let width = (f32::from(bounds.size.width) - 2. * MARGIN).max(0.);
    let columns = width as i32;
    if columns <= 0 {
        return;
    }
    let centre_y = f32::from(bounds.top()) + f32::from(bounds.size.height) / 2.;
    let half_height = (f32::from(bounds.size.height) / 2. - WAVEFORM_PADDING).max(1.);

    let foreground = frame.foreground;
    let track = foreground.opacity(GROOVE_ALPHA);
    let accent = frame.style.played.unwrap_or(frame.accent);
    let played_peak = accent.opacity(PEAK_ALPHA + 60. / 255.);
    let unplayed = |alpha: f32| frame.style.unplayed.unwrap_or(foreground).opacity(alpha);

    let buckets_per_column = f64::from(shape.bucket_count) / f64::from(columns);
    let analysed_columns =
        ((f64::from(shape.analysed) / buckets_per_column).floor() as i32).clamp(0, columns);
    let thumb = thumb_centre(frame, left, width);
    let played_columns = ((thumb - left) as i32).clamp(0, columns);

    let rectified = frame.style.rectified;
    let baseline = if rectified { centre_y + half_height } else { centre_y };
    let amplitude = if rectified { 2. * half_height } else { half_height };

    rect(window, px(left), px(baseline), px(width), px(1.), track);

    let scale = |value: u8| -> f64 {
        if value == 0 {
            return 0.0;
        }
        let linear = f64::from(value) / 255.0;
        if !frame.style.logarithmic {
            return linear;
        }
        let db = 20.0 * linear.log10();
        (1.0 - db / LOG_FLOOR_DB).clamp(0.0, 1.0)
    };
    let level = |values: &[u8], x: i32| -> f32 {
        let first = (f64::from(x) * buckets_per_column) as usize;
        let last = first.max(((f64::from(x + 1) * buckets_per_column) as usize).saturating_sub(1));
        let peak = values.iter().skip(first).take(last - first + 1).copied().max().unwrap_or(0);
        (scale(peak) * f64::from(amplitude)) as f32
    };
    // One column of the shape per pixel, the way the Cairo path stepped it:
    // above the baseline, and mirrored below it unless rectified.
    let mut columns_of = |values: &[u8], from: i32, to: i32, colour: Hsla| {
        for x in from..to {
            let h = level(values, x);
            if h <= 0. {
                continue;
            }
            let (top, height) = if rectified { (baseline - h, h) } else { (baseline - h, 2. * h) };
            rect(window, px(left + x as f32), px(top), px(1.), px(height), colour);
        }
    };

    let split = played_columns.min(analysed_columns);
    columns_of(&shape.peak, 0, split, played_peak);
    columns_of(&shape.peak, split, analysed_columns, unplayed(PEAK_ALPHA));
    columns_of(&shape.rms, 0, split, accent);
    columns_of(&shape.rms, split, analysed_columns, unplayed(RMS_ALPHA));

    // Not analysed yet: the plain groove, so the bar reads as a bar while the
    // shape is still arriving.
    if analysed_columns < columns {
        let top = if rectified { baseline - GROOVE_HEIGHT } else { centre_y - GROOVE_HEIGHT / 2. };
        let x = left + analysed_columns as f32;
        let rest = width - analysed_columns as f32;
        rounded(window, px(x), px(top), px(rest), px(GROOVE_HEIGHT), px(GROOVE_HEIGHT / 2.), track);
        if played_columns > analysed_columns {
            rounded(
                window,
                px(x),
                px(top),
                px((played_columns - analysed_columns) as f32),
                px(GROOVE_HEIGHT),
                px(GROOVE_HEIGHT / 2.),
                accent,
            );
        }
    }

    if frame.focused {
        rect(
            window,
            px(thumb - PLAYHEAD_WIDTH / 2. - 2.),
            px(centre_y - half_height),
            px(PLAYHEAD_WIDTH + 4.),
            px(2. * half_height),
            frame.ring.opacity(0.5),
        );
    }
    rect(
        window,
        px(thumb - PLAYHEAD_WIDTH / 2.),
        px(centre_y - half_height),
        px(PLAYHEAD_WIDTH),
        px(2. * half_height),
        foreground.opacity(THUMB_OUTLINE_ALPHA),
    );
}

fn listen(bar: &Entity<SeekBar>, bounds: Bounds<Pixels>, hitbox: &Hitbox, window: &mut Window) {
    let pressed_bar = bar.clone();
    let hitbox = hitbox.clone();
    window.on_mouse_event(move |event: &MouseDownEvent, phase, window, cx| {
        if phase == DispatchPhase::Bubble
            && event.button == MouseButton::Left
            && hitbox.is_hovered(window)
        {
            pressed_bar.update(cx, |bar, cx| {
                window.focus(&bar.focus, cx);
                bar.press(event.position.x, bounds, cx);
            });
        }
    });
    // Moves and the release are taken wherever the pointer is: a drag that
    // wanders off the bar is still that drag.
    let moved_bar = bar.clone();
    window.on_mouse_event(move |event: &MouseMoveEvent, phase, _, cx| {
        if phase == DispatchPhase::Capture && moved_bar.read(cx).pressed {
            moved_bar.update(cx, |bar, cx| bar.drag(event.position.x, bounds, cx));
        }
    });
    let released_bar = bar.clone();
    window.on_mouse_event(move |event: &MouseUpEvent, phase, _, cx| {
        if phase == DispatchPhase::Capture
            && event.button == MouseButton::Left
            && released_bar.read(cx).pressed
        {
            released_bar.update(cx, |bar, cx| bar.release(event.position.x, bounds, cx));
        }
    });
}

impl Render for SeekBar {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let theme = cx.theme();
        let frame = Frame {
            duration: self.duration,
            position: self.position,
            painted: self.painted(),
            focused: self.focus.is_focused(window),
            style: self.style.clone(),
            waveform: if self.painted() { self.waveform.clone() } else { Waveform::default() },
            foreground: theme.foreground,
            accent: theme.primary,
            ring: theme.ring,
        };
        let bar = cx.entity();
        let enabled = self.duration > 0.0;

        div()
            .id("seek-bar")
            .role(Role::Slider)
            .aria_label(tr("Position"))
            .aria_min_numeric_value(0.0)
            .aria_max_numeric_value(self.duration)
            .aria_numeric_value(self.position)
            .aria_numeric_value_step(STEP)
            .aria_value(ffi::format_clock(self.position))
            .track_focus(&self.focus)
            .on_key_down(cx.listener(Self::key))
            .flex_1()
            .min_w(px(120.))
            .h(px(self.height()))
            .when_enabled(enabled)
            .child(
                canvas(
                    |bounds, window, _| window.insert_hitbox(bounds, HitboxBehavior::Normal),
                    move |bounds, hitbox, window, _| {
                        if frame.painted {
                            paint_waveform(&frame, bounds, window);
                        } else {
                            paint_plain(&frame, bounds, window);
                        }
                        listen(&bar, bounds, &hitbox, window);
                    },
                )
                .size_full(),
            )
    }
}

/// A bar with nothing to seek within is drawn, and looks it.
trait WhenEnabled {
    fn when_enabled(self, enabled: bool) -> Self;
}

impl<T: gpui_kit::Styled> WhenEnabled for T {
    fn when_enabled(self, enabled: bool) -> Self {
        if enabled { self.cursor_pointer() } else { self.opacity(0.6) }
    }
}
