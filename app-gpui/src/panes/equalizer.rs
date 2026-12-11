//! The equaliser: a preamp and 31 bands, ±20 dB.
//!
//! Every rule about what moving one does — that it turns the equaliser on,
//! that it makes the preset Custom, that Flat is a preset and not a zeroing —
//! is in the bridge (`eq_set_band`, `eq_select_preset`, `eq_flatten`), ported
//! from the GTK pane. This is thirty-two sliders and the row above them.

use gpui_kit::component::button::Button;
use gpui_kit::component::checkbox::Checkbox;
use gpui_kit::component::menu::{DropdownMenu as _, PopupMenuItem};
use gpui_kit::component::slider::{Slider, SliderEvent, SliderState};
use gpui_kit::component::{ActiveTheme as _, Sizable as _, h_flex, v_flex};
use gpui_kit::{
    AppContext as _, Context, Entity, InteractiveElement as _, IntoElement, ParentElement as _,
    Render, Role, SharedString, StatefulInteractiveElement as _, Styled as _, Subscription, Window,
    div, px,
};

use crate::ffi::ffi::{self, EqBand};
use crate::player::Player;
use crate::tr::{tr, trf};

pub const RANGE_DB: f32 = 20.0;
pub const STEP_DB: f32 = 0.1;
/// How tall a band's slider is. Enough travel that a tenth of a decibel is not
/// a single pixel's worth of hand.
pub const SCALE_HEIGHT: f32 = 140.;

pub struct EqualizerPane {
    player: Entity<Player>,
    bands: Vec<EqBand>,
    sliders: Vec<Entity<SliderState>>,
    values: Vec<f32>,
    presets: Vec<SharedString>,
    /// Set while the sliders are being moved to match the settings, so that
    /// the move is not written back as a hand on each one.
    syncing: bool,
    _subscriptions: Vec<Subscription>,
}

impl EqualizerPane {
    pub fn new(player: Entity<Player>, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let bands = ffi::eq_bands();
        let mut sliders = Vec::with_capacity(bands.len());
        let mut subscriptions = Vec::with_capacity(bands.len());
        for (ix, _) in bands.iter().enumerate() {
            let state = cx.new(|_| {
                SliderState::new().min(-RANGE_DB).max(RANGE_DB).step(STEP_DB).default_value(0.)
            });
            subscriptions.push(cx.subscribe(&state, move |pane, _, event: &SliderEvent, cx| {
                let (SliderEvent::Change(value) | SliderEvent::Release(value)) = event;
                pane.moved(ix, value.start(), cx);
            }));
            sliders.push(state);
        }
        let mut presets: Vec<SharedString> =
            ffi::eq_presets().into_iter().map(SharedString::from).collect();
        presets.push(tr("Custom").into());

        let mut pane = Self {
            player,
            values: vec![0.; bands.len()],
            bands,
            sliders,
            presets,
            syncing: false,
            _subscriptions: subscriptions,
        };
        pane.refresh(window, cx);
        pane
    }

    /// Puts every slider where the settings say it is.
    pub fn refresh(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.syncing = true;
        for (ix, band) in self.bands.iter().enumerate() {
            let db = self.player.read(cx).setting_f64(&band.key) as f32;
            self.values[ix] = db;
            self.sliders[ix].update(cx, |state, cx| state.set_value(db, window, cx));
        }
        self.syncing = false;
        cx.notify();
    }

    fn moved(&mut self, ix: usize, db: f32, cx: &mut Context<Self>) {
        if self.syncing || (self.values[ix] - db).abs() < STEP_DB / 2. {
            return;
        }
        self.values[ix] = db;
        let key = self.bands[ix].key.clone();
        self.player.update(cx, |player, _| player.ffi_mut().eq_set_band(&key, f64::from(db)));
        cx.notify();
    }

    pub fn band_count(&self) -> usize {
        self.bands.len()
    }

    /// The preset the settings name, or Custom — the last entry — for anything
    /// that is not one of them.
    fn preset_index(&self, cx: &Context<Self>) -> usize {
        let custom = self.presets.len() - 1;
        usize::try_from(self.player.read(cx).setting_i32("GraphicEQpreset"))
            .ok()
            .filter(|&index| index < custom)
            .unwrap_or(custom)
    }
}

impl Render for EqualizerPane {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let (enabled, follow_genre) = {
            let player = self.player.read(cx);
            (player.setting_bool("GraphicEQenable"), player.setting_bool("GraphicEQtrackgenre"))
        };
        let preset = self.preset_index(cx);
        let presets = self.presets.clone();
        let pane = cx.entity();
        let muted = cx.theme().muted_foreground;

        v_flex()
            .id("equalizer-pane")
            .role(Role::Group)
            .aria_label(tr("Equalizer"))
            .px_2()
            .py_1()
            .gap_1p5()
            .text_sm()
            .child(
                h_flex()
                    .gap_3()
                    .child(
                        Checkbox::new("eq-enable")
                            .label(tr("Enable"))
                            .checked(enabled)
                            .tooltip(tr(
                                "Bypasses the equaliser without disturbing the curve, which is what comparing one against the original needs. A flat equaliser is skipped either way, so this costs nothing until a band is moved.",
                            ))
                            .on_click(cx.listener(|pane, on: &bool, _, cx| {
                                let on = *on;
                                pane.player.update(cx, |player, _| {
                                    player.set_setting_bool("GraphicEQenable", on);
                                });
                                cx.notify();
                            })),
                    )
                    .child(
                        Button::new("eq-preset")
                            .small()
                            .outline()
                            .label(presets[preset].clone())
                            .accessibility_label(trf("Preset: %s", &[&presets[preset]]))
                            .tooltip(tr(
                                "Presets store ten points; the 31 bands are interpolated from them. Moving any slider afterwards leaves the curve alone and changes this to Custom.",
                            ))
                            .dropdown_caret(true)
                            .dropdown_menu(move |mut menu, _, _| {
                                for (ix, name) in presets.iter().enumerate() {
                                    let pane = pane.clone();
                                    menu = menu.item(
                                        PopupMenuItem::new(name.clone()).checked(ix == preset).on_click(
                                            move |_, window, cx| {
                                                pane.update(cx, |pane, cx| {
                                                    pane.player.update(cx, |player, _| {
                                                        player.ffi_mut().eq_select_preset(ix as i32);
                                                    });
                                                    pane.refresh(window, cx);
                                                });
                                            },
                                        ),
                                    );
                                }
                                menu
                            }),
                    )
                    .child(
                        Checkbox::new("eq-follow-genre")
                            .label(tr("Follow the track's genre"))
                            .checked(follow_genre)
                            .tooltip(tr(
                                "Chooses the preset whose name matches each track's genre tag as it starts. A track with no genre, or one nothing matches, gets Flat -- so this rewrites the equaliser at every track boundary rather than only when it has something to say.",
                            ))
                            .on_click(cx.listener(|pane, on: &bool, _, cx| {
                                let on = *on;
                                pane.player.update(cx, |player, _| {
                                    player.set_setting_bool("GraphicEQtrackgenre", on);
                                });
                                cx.notify();
                            })),
                    ),
            )
            .child(
                h_flex().id("eq-bands").overflow_x_scroll().gap_0p5().children(
                    self.bands.iter().enumerate().map(|(ix, band)| {
                        let db = self.values[ix];
                        v_flex()
                            .w(px(36.))
                            .flex_shrink_0()
                            .items_center()
                            .gap_0p5()
                            .child(div().text_xs().text_color(muted).child(format!("{db:.1}")))
                            .child(
                                div().h(px(SCALE_HEIGHT)).child(
                                    Slider::new(&self.sliders[ix])
                                        .vertical()
                                        .accessibility_label(if ix == 0 {
                                            // The first is the preamp, which has no frequency.
                                            tr("Preamp, decibels")
                                        } else {
                                            trf("%s Hz, decibels", &[&band.caption])
                                        }),
                                ),
                            )
                            .child(div().text_xs().child(band.caption.clone()))
                    }),
                ),
            )
            .child(
                h_flex()
                    .gap_2()
                    .child(
                        Button::new("eq-flat")
                            .small()
                            .label(tr("Flat"))
                            .tooltip(tr(
                                "Selects the Flat preset: every band and the preamp back to 0 dB, which makes the equaliser bit-transparent again.",
                            ))
                            .on_click(cx.listener(|pane, _, window, cx| {
                                pane.player.update(cx, |player, _| player.ffi_mut().eq_flatten());
                                pane.refresh(window, cx);
                            })),
                    )
                    .child(div().flex_1().min_w_0().text_xs().text_color(muted).child(tr(
                        "31 bands, ±20 dB. Changes apply to the track already playing. A boost can clip; the preamp is the headroom for it.",
                    ))),
            )
    }
}
