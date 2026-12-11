//! The mini player: the transport, the seek bar and the volume, and nothing
//! else. It stands in for the main window, which is closed while this is up.

use gpui_kit::component::button::{Button, ButtonVariants as _};
use gpui_kit::component::slider::{Slider, SliderEvent, SliderState};
use gpui_kit::component::{ActiveTheme as _, TitleBar, h_flex, v_flex};
use gpui_kit::{
    AppContext as _, Context, Entity, FocusHandle, InteractiveElement as _, IntoElement,
    ParentElement as _, Render, Role, SharedString, StatefulInteractiveElement as _, Styled as _,
    Subscription, Window, div, px,
};

use crate::assets::Glyph;
use crate::commands::{self, Command, WINDOW_CONTEXT};
use crate::desktop::Shell;
use crate::events::{Effect, Event};
use crate::ffi::ffi;
use crate::player::Player;
use crate::seek_bar::{SeekBar, SeekEvent, WaveformStyle};
use crate::tr::tr;

pub struct MiniPlayer {
    player: Entity<Player>,
    focus: FocusHandle,
    seek: Entity<SeekBar>,
    volume: Entity<SliderState>,
    /// Where the seek bar is being dragged to, while it is.
    scrub: Option<f64>,
    _subscriptions: [Subscription; 4],
}

impl MiniPlayer {
    pub fn new(player: Entity<Player>, window: &mut Window, cx: &mut Context<Self>) -> Self {
        // A fresh window has read nothing; it is handed the shape the track
        // has now, or it opens mid-track with a plain bar until the next one.
        let seek = cx.new(|cx| {
            let (mode, style, waveform, duration, position) = {
                let state = player.read(cx);
                (
                    state.setting_bool("waveformSeekBar"),
                    WaveformStyle::from_settings(state),
                    state.ffi().waveform(),
                    state.duration,
                    state.position,
                )
            };
            let mut seek = SeekBar::new(mode, style, cx);
            seek.set_waveform(waveform, cx);
            seek.set_duration(duration, cx);
            seek.set_position(position, cx);
            seek
        });
        let gain = player.read(cx).volume;
        let volume = cx.new(|_| {
            SliderState::new().min(0.).max(100.).step(1.).default_value((gain * 100.0) as f32)
        });
        let appearance = window.observe_window_appearance(|window, cx| {
            crate::theme::ThemeDriver::appearance_changed(window, cx);
        });
        let subscriptions = [
            appearance,
            cx.subscribe_in(&player, window, Self::on_player_event),
            cx.subscribe(&seek, |this, _, event: &SeekEvent, cx| {
                match event {
                    SeekEvent::Scrub(seconds) => this.scrub = Some(*seconds),
                    SeekEvent::Seek(seconds) => {
                        this.scrub = None;
                        let seconds = *seconds;
                        this.player.update(cx, |player, _| player.ffi_mut().seek(seconds));
                    }
                }
                cx.notify();
            }),
            cx.subscribe(&volume, |this, _, event: &SliderEvent, cx| {
                let (SliderEvent::Change(value) | SliderEvent::Release(value)) = event;
                let gain = f64::from(value.start()) / 100.0;
                this.player.update(cx, |player, cx| player.set_volume(gain, cx));
            }),
        ];
        window.on_window_should_close(cx, |_, cx| {
            let shell = Shell::get(cx);
            shell.update(cx, |shell, cx| shell.mini_closed(cx));
            true
        });
        let focus = cx.focus_handle();
        window.focus(&focus, cx);
        let this = Self { player, focus, seek, volume, scrub: None, _subscriptions: subscriptions };
        this.sync_title(window, cx);
        this
    }

    fn sync_title(&self, window: &mut Window, cx: &Context<Self>) {
        let display = &self.player.read(cx).now.display;
        let title = if display.is_empty() { "XPCog".to_owned() } else { format!("{display} — XPCog") };
        window.set_window_title(&title);
    }

    fn on_player_event(
        &mut self,
        _: &Entity<Player>,
        event: &Event,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match event {
            Event::TrackChanged { .. } => self.sync_title(window, cx),
            Event::PositionChanged { seconds, duration } => {
                let (seconds, duration) = (*seconds, *duration);
                self.seek.update(cx, |seek, cx| {
                    seek.set_duration(duration, cx);
                    seek.set_position(seconds, cx);
                });
            }
            Event::WaveformUpdated => {
                let shape = self.player.read(cx).ffi().waveform();
                self.seek.update(cx, |seek, cx| seek.set_waveform(shape, cx));
            }
            Event::VolumeChanged(gain) => {
                let value = (*gain * 100.0) as f32;
                self.volume.update(cx, |state, cx| state.set_value(value, window, cx));
            }
            Event::EffectApplied { effect: Effect::WaveformSeekBar, .. } => {
                let (on, style) = {
                    let player = self.player.read(cx);
                    (player.setting_bool("waveformSeekBar"), WaveformStyle::from_settings(player))
                };
                self.seek.update(cx, |seek, cx| {
                    seek.set_waveform_mode(on, cx);
                    seek.set_style(style, cx);
                });
            }
            _ => {}
        }
        cx.notify();
    }

    /// A shortcut or a button. The session's commands work here as anywhere;
    /// the ones that belong to the main window have no window to act on.
    fn on_command(&mut self, command: &Command, _: &mut Window, cx: &mut Context<Self>) {
        self.run(command.0, cx);
    }

    fn run(&mut self, id: i32, cx: &mut Context<Self>) {
        let ids = commands::ids();
        if id == ids.view_mini_player {
            cx.defer(|cx| {
                let shell = Shell::get(cx);
                shell.update(cx, |shell, cx| shell.set_mini(false, cx));
            });
        } else if id == ids.file_quit {
            cx.defer(|cx| {
                let shell = Shell::get(cx);
                shell.update(cx, |shell, cx| shell.quit(cx));
            });
        } else {
            self.player.update(cx, |player, _| player.invoke(id, &[]));
        }
        cx.notify();
    }

    fn button(&self, id: &'static str, icon: Glyph, command: i32, cx: &mut Context<Self>) -> Button {
        let label = ffi::command_label(command);
        Button::new(id)
            .ghost()
            .icon(icon)
            .accessibility_label(label.clone())
            .tooltip(label)
            .on_click(cx.listener(move |this, _, _, cx| this.run(command, cx)))
    }
}

impl Render for MiniPlayer {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let ids = commands::ids();
        let (playing, paused, position, duration, title, artist) = {
            let player = self.player.read(cx);
            (
                player.playing,
                player.paused,
                player.position,
                player.duration,
                player.now.title.clone(),
                player.now.artist.clone(),
            )
        };
        let shown = self.scrub.unwrap_or(position);
        let clock: SharedString =
            format!("{} / {}", ffi::format_clock(shown), ffi::format_clock(duration)).into();
        let play_icon = if playing && !paused { Glyph::Pause } else { Glyph::Play };
        let heading: SharedString = match (title.is_empty(), artist.is_empty()) {
            (true, _) => "XPCog".into(),
            (false, true) => title.into(),
            (false, false) => format!("{title} — {artist}").into(),
        };
        let previous = self.button("mini-previous", Glyph::SkipBack, ids.playback_previous, cx);
        let play = self.button("mini-play-pause", play_icon, ids.playback_play_pause, cx);
        let next = self.button("mini-next", Glyph::SkipForward, ids.playback_next, cx);
        let leave = self.button("mini-leave", Glyph::PictureInPicture2, ids.view_mini_player, cx);
        let on_command = cx.listener(Self::on_command);
        let theme = cx.theme();

        v_flex()
            .id("mini-player")
            .key_context(WINDOW_CONTEXT)
            .track_focus(&self.focus)
            .on_action(on_command)
            .size_full()
            .bg(theme.background)
            .text_color(theme.foreground)
            .child(
                TitleBar::new()
                    // The bar's own close button removes the window without
                    // asking it; see the main window's.
                    .on_close_window(|_, window, cx| {
                        cx.defer(|cx| {
                            let shell = Shell::get(cx);
                            shell.update(cx, |shell, cx| shell.mini_closed(cx));
                        });
                        window.remove_window();
                    })
                    .child(
                    div()
                        .id("mini-title")
                        .role(Role::Label)
                        .aria_label(heading.clone())
                        .flex_1()
                        .min_w_0()
                        .text_sm()
                        .truncate()
                        .child(heading),
                ),
            )
            .child(
                h_flex()
                    .id("mini-transport")
                    .role(Role::Toolbar)
                    .aria_label(tr("Playback"))
                    .w_full()
                    .flex_1()
                    .px_2()
                    .gap_1()
                    .child(previous)
                    .child(play)
                    .child(next)
                    .child(self.seek.clone())
                    .child(
                        div()
                            .id("mini-clock")
                            .role(Role::Label)
                            .aria_label(clock.clone())
                            .flex_shrink_0()
                            .text_sm()
                            .text_color(theme.muted_foreground)
                            .child(clock),
                    )
                    .child(div().w(px(80.)).flex_shrink_0().child(
                        Slider::new(&self.volume).horizontal().accessibility_label(tr("Volume")),
                    ))
                    .child(leave),
            )
    }
}
