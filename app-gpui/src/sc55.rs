//! The Roland SC-55's front panel, in step with what is coming out of the
//! speakers. `PanelFeed` (core) decides *when*, by holding states with a
//! position in their track and answering for the position the speaker has
//! reached; the bridge renders that state with the emulator; this puts the
//! pixels on screen.
//!
//! Each frame is a texture of its own, and the one it replaces is dropped by
//! hand: GPUI keeps an image in its atlas until told otherwise, and thirty a
//! second of them is a leak worth the two lines.

use std::sync::Arc;
use std::time::{Duration, Instant};

use gpui_kit::component::ActiveTheme as _;
use gpui_kit::{
    Context, Entity, ImageSource, InteractiveElement as _, IntoElement, ObjectFit,
    ParentElement as _, Render, RenderImage, Role, StatefulInteractiveElement as _, Styled as _,
    StyledImage as _, Window, div, img, px,
};
use image::{Frame, RgbaImage};
use smallvec::smallvec;

use crate::ffi::ffi;
use crate::player::Player;
use crate::tr::tr;

/// Thirty a second. The panel's own display refreshes no faster than that.
const REFRESH: Duration = Duration::from_millis(33);

/// The photograph the emulator composites onto: raw RGBA, part of the
/// emulator the way its ROMs are not.
#[cfg(feature = "sc55")]
static BACKGROUND: &[u8] = include_bytes!("../../vendor/nuked-sc55/data/back.data");
#[cfg(not(feature = "sc55"))]
static BACKGROUND: &[u8] = &[];

/// Whether this build can draw a panel at all. Without the MIDI build there
/// is no emulator, and the command that shows this is disabled.
pub const AVAILABLE: bool = cfg!(feature = "sc55");

pub struct Sc55Panel {
    player: Entity<Player>,
    active: bool,
    last: Option<Instant>,
    /// What `sc55_render` last answered; 2 is a frame.
    status: i32,
    frame: Option<Arc<RenderImage>>,
    pixels: Vec<u8>,
}

impl Sc55Panel {
    pub fn new(player: Entity<Player>) -> Self {
        Self { player, active: false, last: None, status: 0, frame: None, pixels: Vec::new() }
    }

    /// Starts and stops the refresh. Nothing is switched on in the *feed*
    /// here: states are recorded from the start of the track regardless,
    /// which is what lets this show the right one immediately.
    pub fn set_active(&mut self, active: bool, cx: &mut Context<Self>) {
        if self.active == active {
            return;
        }
        self.active = active;
        self.last = None;
        cx.notify();
    }

    fn refresh(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let now = Instant::now();
        if self.last.is_some_and(|last| now.duration_since(last) < REFRESH) {
            return;
        }
        self.last = Some(now);

        let mut pixels = std::mem::take(&mut self.pixels);
        self.status = self
            .player
            .update(cx, |player, _| player.ffi_mut().sc55_render(BACKGROUND, &mut pixels));
        let fresh = (self.status == 2)
            .then(|| RgbaImage::from_raw(ffi::sc55_width(), ffi::sc55_height(), pixels.clone()))
            .flatten()
            .map(|image| Arc::new(RenderImage::new(smallvec![Frame::new(image)])));
        self.pixels = pixels;

        // Back to the explanation when there is no state, and *back* is the
        // direction that matters: a panel that goes on drawing the last frame
        // it was handed is showing a machine that is no longer running.
        if let Some(old) = std::mem::replace(&mut self.frame, fresh) {
            cx.drop_image(old, Some(window));
        }
    }
}

impl Render for Sc55Panel {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        if self.active {
            self.refresh(window, cx);
            window.request_animation_frame();
        }
        let (width, height) = (ffi::sc55_width().max(3) as f32 / 3., ffi::sc55_height().max(3) as f32 / 3.);
        let body = match &self.frame {
            // Aspect preserved: the panel is a photograph of a real object,
            // and a stretched one looks like a mistake rather than a design.
            Some(frame) => img(ImageSource::Render(frame.clone()))
                .size_full()
                .object_fit(ObjectFit::Contain)
                .into_any_element(),
            None => {
                let text = if self.status == 1 {
                    tr("Waiting for the panel…")
                } else {
                    tr("Nothing is playing on the SC-55.\n\nChoose it under Preferences → MIDI; the OPL3 synthesisers have no display.")
                };
                div()
                    .size_full()
                    .flex()
                    .items_center()
                    .justify_center()
                    .px_3()
                    .text_sm()
                    .text_center()
                    .text_color(cx.theme().muted_foreground)
                    .child(div().max_w(px(280.)).whitespace_normal().child(text))
                    .into_any_element()
            }
        };
        div()
            .id("sc55-panel")
            .role(Role::Image)
            .aria_label(tr("SC-55 front panel"))
            .w(px(width.max(247.)))
            .h(px(height.max(120.)))
            .child(body)
    }
}
