//! The Info pane: the cover, and what the track says about itself.
//!
//! Which fields there are, what they are called and how each is worded is
//! `uicore`'s (`TrackText.hpp`); this lays them out.

use std::sync::Arc;

use gpui_kit::component::{ActiveTheme as _, WindowExt as _, h_flex, v_flex};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    Context, Entity, Image, ImageFormat, InteractiveElement as _, IntoElement, ObjectFit,
    ParentElement as _, Render, Role, SharedString, StatefulInteractiveElement as _, Styled as _,
    StyledImage as _, Window, div, img, px,
};

use crate::ffi::ffi::InfoField;
use crate::player::Player;
use crate::tr::tr;

const COVER_MIN_HEIGHT: f32 = 180.;

pub struct InfoPane {
    player: Entity<Player>,
    track: u64,
    fields: Vec<InfoField>,
    cover: Option<Arc<Image>>,
    cover_title: SharedString,
}

impl InfoPane {
    pub fn new(player: Entity<Player>) -> Self {
        Self { player, track: 0, fields: Vec::new(), cover: None, cover_title: SharedString::default() }
    }

    /// Describes `track`, or nothing for 0. Asked again for the same track it
    /// reads the fields again — a tag edit changes them — but keeps the cover
    /// it has decoded.
    pub fn show(&mut self, track: u64, cx: &mut Context<Self>) {
        let player = self.player.read(cx).ffi();
        self.fields = if track == 0 { Vec::new() } else { player.info_fields(track) };
        if track != self.track || self.fields.is_empty() {
            self.cover = None;
            if !self.fields.is_empty() {
                let bytes = player.artwork(track);
                if let Some(format) = sniff(&bytes) {
                    self.cover = Some(Arc::new(Image::from_bytes(format, bytes)));
                }
                self.cover_title = player.artwork_title(track).into();
            }
        }
        self.track = track;
        cx.notify();
    }

    pub fn has_cover(&self) -> bool {
        self.cover.is_some()
    }

    pub fn field_count(&self) -> usize {
        self.fields.len()
    }

    /// The cover on its own, as large as the window allows. A click anywhere
    /// puts it away.
    fn view_artwork(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(cover) = self.cover.clone() else { return };
        let title = self.cover_title.clone();
        let room = window.viewport_size();
        let side = (f32::from(room.width).min(f32::from(room.height)) * 0.8).max(240.);
        window.open_dialog(cx, move |dialog, _, _| {
            dialog.title(title.clone()).width(px(side + 32.)).child(
                img(cover.clone())
                    .id("artwork-large")
                    .role(Role::Image)
                    .aria_label(tr("Artwork"))
                    .w(px(side))
                    .h(px(side))
                    .object_fit(ObjectFit::Contain)
                    .cursor_pointer()
                    .on_click(|_, window, cx| window.close_dialog(cx)),
            )
        });
    }
}

/// What kind of picture these bytes are, by how they begin. Tags do not always
/// say, and when they do they are not always right.
fn sniff(bytes: &[u8]) -> Option<ImageFormat> {
    match bytes {
        [0x89, b'P', b'N', b'G', ..] => Some(ImageFormat::Png),
        [0xff, 0xd8, ..] => Some(ImageFormat::Jpeg),
        [b'G', b'I', b'F', b'8', ..] => Some(ImageFormat::Gif),
        [b'R', b'I', b'F', b'F', _, _, _, _, b'W', b'E', b'B', b'P', ..] => Some(ImageFormat::Webp),
        [b'B', b'M', ..] => Some(ImageFormat::Bmp),
        _ => None,
    }
}

impl Render for InfoPane {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let theme = cx.theme();
        let muted = theme.muted_foreground;

        v_flex()
            .id("info-pane")
            .role(Role::Group)
            .aria_label(tr("Info"))
            .size_full()
            .overflow_y_scroll()
            .p_3()
            .gap_1()
            .text_sm()
            .when(self.fields.is_empty(), |this| {
                this.child(div().text_color(muted).child(tr("Nothing selected or playing.")))
            })
            .when_some(self.cover.clone(), |this, cover| {
                this.child(
                    img(cover)
                        .id("cover")
                        .role(Role::Button)
                        .aria_label(tr("View Artwork"))
                        .w_full()
                        .min_h(px(COVER_MIN_HEIGHT))
                        .max_h(px(320.))
                        .object_fit(ObjectFit::Contain)
                        .cursor_pointer()
                        .on_click(cx.listener(|pane, _, window, cx| pane.view_artwork(window, cx))),
                )
            })
            .children(self.fields.iter().enumerate().map(|(ix, field)| {
                h_flex()
                    .id(("info-field", ix))
                    .role(Role::ListItem)
                    .aria_label(format!("{}: {}", field.label, field.value))
                    .items_start()
                    .gap_3()
                    .child(
                        div()
                            .w(px(96.))
                            .flex_shrink_0()
                            .text_right()
                            .text_color(muted)
                            .child(field.label.clone()),
                    )
                    .child(div().flex_1().min_w_0().child(field.value.clone()))
            }))
    }
}

#[cfg(test)]
mod tests {
    use gpui_kit::ImageFormat;

    use super::sniff;

    #[test]
    fn a_picture_is_known_by_its_first_bytes() {
        assert_eq!(sniff(&[0x89, b'P', b'N', b'G', 0x0d]), Some(ImageFormat::Png));
        assert_eq!(sniff(&[0xff, 0xd8, 0xff]), Some(ImageFormat::Jpeg));
        assert_eq!(sniff(b"GIF89a"), Some(ImageFormat::Gif));
        assert_eq!(sniff(b"RIFF\0\0\0\0WEBPVP8 "), Some(ImageFormat::Webp));
        assert_eq!(sniff(b"BM\0\0"), Some(ImageFormat::Bmp));
        assert_eq!(sniff(b""), None);
        assert_eq!(sniff(b"ID3"), None);
    }
}
