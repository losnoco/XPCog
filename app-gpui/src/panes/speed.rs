//! Pitch and tempo.
//!
//! The sliders are not linear in the ratio: `SpeedCurve.hpp` spends most of
//! the travel near 1× where the ear can tell, and that curve is asked of the
//! bridge rather than repeated here.

use gpui_kit::component::button::Button;
use gpui_kit::component::checkbox::Checkbox;
use gpui_kit::component::slider::{Slider, SliderEvent, SliderState};
use gpui_kit::component::{ActiveTheme as _, Sizable as _, h_flex, v_flex};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AppContext as _, Context, Entity, EventEmitter, InteractiveElement as _, IntoElement,
    ParentElement as _, Render, Role, StatefulInteractiveElement as _, Styled as _, Subscription,
    Window, div, px,
};

use crate::ffi::ffi;
use crate::player::Player;
use crate::tr::tr;

/// The pane's one request of the window: show the preferences, where the
/// engine is chosen.
pub struct SettingsRequested;

pub struct SpeedPane {
    player: Entity<Player>,
    pitch: Entity<SliderState>,
    tempo: Entity<SliderState>,
    syncing: bool,
    /// Inside Preferences: no button that leads there, and no word about a
    /// missing engine, which the page's own picker is showing.
    embedded: bool,
    _subscriptions: Vec<Subscription>,
}

impl EventEmitter<SettingsRequested> for SpeedPane {}

impl SpeedPane {
    pub fn new(player: Entity<Player>, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let max = ffi::speed_slider_max() as f32;
        let slider = |cx: &mut Context<Self>| {
            cx.new(|_| SliderState::new().min(0.).max(max).step(1.).default_value(0.))
        };
        let pitch = slider(cx);
        let tempo = slider(cx);
        let subscriptions = vec![
            cx.subscribe_in(&pitch, window, |pane, _, event: &SliderEvent, window, cx| {
                pane.moved("pitch", event, window, cx);
            }),
            cx.subscribe_in(&tempo, window, |pane, _, event: &SliderEvent, window, cx| {
                pane.moved("tempo", event, window, cx);
            }),
        ];
        let mut pane =
            Self { player, pitch, tempo, syncing: false, embedded: false, _subscriptions: subscriptions };
        pane.refresh(window, cx);
        pane
    }

    pub fn embedded(player: Entity<Player>, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let mut pane = Self::new(player, window, cx);
        pane.embedded = true;
        pane
    }

    pub fn refresh(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let (pitch, tempo) = {
            let player = self.player.read(cx);
            (player.setting_f64("pitch"), player.setting_f64("tempo"))
        };
        self.syncing = true;
        self.pitch.update(cx, |state, cx| {
            state.set_value(ffi::slider_from_speed(pitch) as f32, window, cx);
        });
        self.tempo.update(cx, |state, cx| {
            state.set_value(ffi::slider_from_speed(tempo) as f32, window, cx);
        });
        self.syncing = false;
        cx.notify();
    }

    fn moved(&mut self, key: &str, event: &SliderEvent, window: &mut Window, cx: &mut Context<Self>) {
        if self.syncing {
            return;
        }
        let (SliderEvent::Change(value) | SliderEvent::Release(value)) = event;
        let ratio = ffi::speed_from_slider(value.start().round() as i32);
        self.write(key, ratio, window, cx);
    }

    fn write(&mut self, key: &str, ratio: f64, window: &mut Window, cx: &mut Context<Self>) {
        self.player.update(cx, |player, _| player.ffi_mut().speed_set(key, ratio));
        // The other slider follows while the two are locked.
        self.refresh(window, cx);
    }
}

fn ratio_label(ratio: f64) -> String {
    format!("{ratio:.2}×")
}

impl Render for SpeedPane {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let (pitch, tempo, lock, engine) = {
            let player = self.player.read(cx);
            (
                player.setting_f64("pitch"),
                player.setting_f64("tempo"),
                player.setting_bool("speedLock"),
                player.setting("rubberbandEngine"),
            )
        };
        let disabled = engine == "disabled";
        let varispeed = engine == "varispeed";
        let muted = cx.theme().muted_foreground;

        let row = |caption: String, state: &Entity<SliderState>, value: f64| {
            h_flex()
                .gap_2()
                .child(div().w(px(56.)).flex_shrink_0().child(caption.clone()))
                .child(div().flex_1().min_w(px(160.)).child(
                    Slider::new(state).horizontal().accessibility_label(caption),
                ))
                .child(div().w(px(56.)).flex_shrink_0().text_right().child(ratio_label(value)))
        };

        v_flex()
            .id("speed-pane")
            .role(Role::Group)
            .aria_label(tr("Speed"))
            .when(!self.embedded, |this| this.min_w(px(340.)))
            .when(self.embedded, |this| this.w_full())
            .px_2()
            .py_1()
            .gap_1p5()
            .text_sm()
            // Varispeed is a tape deck: one control, and pitch goes with it.
            .when(!varispeed, |this| this.child(row(tr("Pitch"), &self.pitch, pitch)))
            .child(row(tr("Tempo"), &self.tempo, tempo))
            .when(!varispeed, |this| {
                this.child(
                    Checkbox::new("speed-lock")
                        .label(tr("Lock pitch and tempo together"))
                        .checked(lock)
                        .on_click(cx.listener(|pane, on: &bool, _, cx| {
                            let on = *on;
                            pane.player.update(cx, |player, _| player.set_setting_bool("speedLock", on));
                            cx.notify();
                        })),
                )
            })
            .when(disabled && !self.embedded, |this| {
                this.child(
                    div()
                        .text_xs()
                        .text_color(muted)
                        .child(tr("No engine is chosen, so these do nothing yet.")),
                )
            })
            .child(
                h_flex()
                    .gap_2()
                    .child(Button::new("speed-reset").small().label(tr("Reset to 1.00×")).on_click(
                        cx.listener(|pane, _, window, cx| {
                            pane.write("pitch", 1.0, window, cx);
                            pane.write("tempo", 1.0, window, cx);
                        }),
                    ))
                    .when(!self.embedded, |this| {
                        this.child(
                            Button::new("speed-preferences")
                                .small()
                                .label(tr("Preferences…"))
                                .on_click(cx.listener(|_, _, _, cx| cx.emit(SettingsRequested))),
                        )
                    }),
            )
    }
}
