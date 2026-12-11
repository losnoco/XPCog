//! The Lyrics pane: the words, and the line being sung when they are timed.
//!
//! Where the words come from — the file's own tag, a `.lrc` beside it, a
//! lookup — and what is said when there are none is `uicore`'s
//! (`LyricsText.hpp`). This draws them and follows the clock.

use gpui_kit::component::button::{Button, ButtonVariants as _};
use gpui_kit::component::{ActiveTheme as _, Selectable as _, Sizable as _, h_flex, v_flex};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    Context, Entity, FontWeight, InteractiveElement as _, IntoElement, ParentElement as _, Render,
    Role, ScrollHandle, SharedString, StatefulInteractiveElement as _, Styled as _, Window, div,
};

use crate::commands::{self, Command};
use crate::player::Player;
use crate::tr::tr;

/// How many lines past the sung one are kept in view, so the singer is not
/// always reading off the bottom edge.
const LOOK_AHEAD: usize = 3;

pub struct LyricsPane {
    player: Entity<Player>,
    track: u64,
    heading: SharedString,
    lines: Vec<SharedString>,
    source: SharedString,
    timeable: bool,
    /// When each line is sung; empty when the words are not being followed.
    times: Vec<f64>,
    /// The track shown is the one playing, so the clock means something.
    playing: bool,
    sung: Option<usize>,
    scroll: ScrollHandle,
}

impl LyricsPane {
    pub fn new(player: Entity<Player>) -> Self {
        Self {
            player,
            track: 0,
            heading: SharedString::default(),
            lines: Vec::new(),
            source: SharedString::default(),
            timeable: false,
            times: Vec::new(),
            playing: false,
            sung: None,
            scroll: ScrollHandle::new(),
        }
    }

    /// Asks for `track`'s lyrics and shows what is known at once.
    pub fn show(&mut self, track: u64, playing: bool, cx: &mut Context<Self>) {
        self.track = track;
        self.playing = playing && track != 0;
        self.player.update(cx, |player, _| player.ffi_mut().show_lyrics(track));
        self.present(cx);
    }

    /// Takes the words as the session now has them: called after `show`, and
    /// again when a lookup answers.
    pub fn present(&mut self, cx: &mut Context<Self>) {
        let lyrics = self.player.read(cx).ffi().lyrics();
        self.heading = lyrics.heading.into();
        self.lines = lyrics.body.split('\n').map(|line| SharedString::from(line.to_owned())).collect();
        self.source = lyrics.source.into();
        self.timeable = lyrics.timeable;
        self.times = lyrics.times;
        self.sung = None;
        self.scroll.scroll_to_item(0);
        let position = self.player.read(cx).position;
        self.follow(position, cx);
        cx.notify();
    }

    /// Moves the sung line to wherever `position` is.
    pub fn follow(&mut self, position: f64, cx: &mut Context<Self>) {
        let line = if self.playing { line_at(&self.times, position) } else { None };
        if line == self.sung {
            return;
        }
        self.sung = line;
        if let Some(line) = line {
            let last = self.lines.len().saturating_sub(1);
            // The line a few ahead first, then the line itself: the second
            // wins if both do not fit, and otherwise the first leaves room.
            self.scroll.scroll_to_item((line + LOOK_AHEAD).min(last));
            self.scroll.scroll_to_item(line);
        }
        cx.notify();
    }

    pub fn line_count(&self) -> usize {
        self.lines.len()
    }
}

/// The line being sung at `seconds`: the last one whose time has come. `None`
/// before the first, and when nothing is timed.
fn line_at(times: &[f64], seconds: f64) -> Option<usize> {
    times.partition_point(|&time| time <= seconds).checked_sub(1)
}

impl Render for LyricsPane {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let theme = cx.theme();
        let muted = theme.muted_foreground;
        let accent = theme.primary;
        let timed_command = commands::ids().view_timed_lyrics;
        let timed_on = self.player.read(cx).setting_bool("lyricsSynced");

        v_flex()
            .id("lyrics-pane")
            .role(Role::Group)
            .aria_label(tr("Lyrics"))
            .size_full()
            .p_2()
            .gap_1p5()
            .text_sm()
            .child(
                h_flex()
                    .gap_1p5()
                    .child(div().flex_1().min_w_0().truncate().text_color(muted).child(self.heading.clone()))
                    .when(self.timeable, |this| {
                        this.child(
                            Button::new("timed-lyrics")
                                .ghost()
                                .xsmall()
                                .label(tr("Timed"))
                                .selected(timed_on)
                                .tooltip(tr("Follow timed lyrics line by line"))
                                .on_click(move |_, window, cx| {
                                    window.dispatch_action(Box::new(Command(timed_command)), cx);
                                }),
                        )
                    }),
            )
            .child(
                v_flex()
                    .id("lyrics-text")
                    .role(Role::Document)
                    .flex_1()
                    .min_h_0()
                    .overflow_y_scroll()
                    .track_scroll(&self.scroll)
                    .px_1p5()
                    .children(self.lines.iter().enumerate().map(|(ix, line)| {
                        let sung = self.sung == Some(ix);
                        div()
                            .id(("lyric", ix))
                            .w_full()
                            .min_h_5()
                            .when(sung, |this| {
                                this.font_weight(FontWeight::BOLD).text_color(accent)
                            })
                            .child(line.clone())
                    })),
            )
            .when(!self.source.is_empty(), |this| {
                this.child(div().text_xs().text_color(muted).child(self.source.clone()))
            })
    }
}

#[cfg(test)]
mod tests {
    use super::line_at;

    #[test]
    fn the_sung_line_is_the_last_whose_time_has_come() {
        let times = [1.0, 2.5, 2.5, 9.0];
        assert_eq!(line_at(&times, 0.0), None);
        assert_eq!(line_at(&times, 1.0), Some(0));
        assert_eq!(line_at(&times, 2.4), Some(0));
        assert_eq!(line_at(&times, 2.5), Some(2));
        assert_eq!(line_at(&times, 100.0), Some(3));
        assert_eq!(line_at(&[], 5.0), None);
    }
}
