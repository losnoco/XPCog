//! The Signal Inspector: what is between the file and the speakers, stage by
//! stage, and whether any of it is changing the samples. A window of its own,
//! beside the player rather than inside it, so that it can stay up while a
//! setting is changed and show what the change did.
//!
//! What it says is `uicore`'s (`describeSignal`); this lays it out and asks
//! again four times a second.

use std::time::Duration;

use gpui_kit::component::{ActiveTheme as _, Icon, Sizable as _, TitleBar, h_flex, v_flex};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    App, AppContext as _, Context, Entity, InteractiveElement as _, IntoElement, ParentElement as _, Render, Role,
    StatefulInteractiveElement as _, Styled as _, Task, Window, div, px,
};

use crate::assets::Glyph;
use crate::ffi::ffi::SignalChain;
use crate::player::Player;
use crate::tr::tr;
use crate::visualizers::{Kind, Visual};

const POLL: Duration = Duration::from_millis(250);

pub struct SignalInspector {
    player: Entity<Player>,
    meter: Entity<Visual>,
    chain: SignalChain,
    _poll: Task<()>,
}

impl SignalInspector {
    pub fn new(player: Entity<Player>, cx: &mut Context<Self>) -> Self {
        let meter = {
            let player = player.clone();
            cx.new(|cx| {
                let mut meter = Visual::new(player, Kind::InspectorMeter);
                meter.set_active(true, cx);
                meter
            })
        };
        let poll = cx.spawn(async move |this, cx| {
            loop {
                cx.background_executor().timer(POLL).await;
                if this.update(cx, |this, cx| this.refresh(cx)).is_err() {
                    break;
                }
            }
        });
        let chain = player.read(cx).ffi().signal_chain();
        Self { player, meter, chain, _poll: poll }
    }

    fn refresh(&mut self, cx: &mut Context<Self>) {
        let chain = self.player.read(cx).ffi().signal_chain();
        let changed = chain.summary != self.chain.summary
            || chain.live != self.chain.live
            || chain.stages.len() != self.chain.stages.len()
            || chain.stages.iter().zip(&self.chain.stages).any(|(new, old)| {
                new.name != old.name || new.detail != old.detail || new.state != old.state
            });
        if changed {
            self.chain = chain;
            cx.notify();
        }
    }

    /// How many stages the path has, as last asked.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn stage_count(&self) -> usize {
        self.chain.stages.len()
    }

    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn summary(&self) -> &str {
        &self.chain.summary
    }
}

impl Render for SignalInspector {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let theme = cx.theme();
        let stages = self.chain.stages.iter().enumerate().map(|(ix, stage)| {
            // Passing is a tick, changing a pencil, and a stage that is off
            // has nothing: it is not in the path to do either.
            let (icon, spoken) = match stage.state {
                0 => (Some(Glyph::Check), tr("Passing the samples through")),
                1 => (Some(Glyph::Pencil), tr("Changing the samples")),
                _ => (None, tr("Not in use")),
            };
            h_flex()
                .id(("stage", ix))
                .role(Role::ListItem)
                .aria_label(format!("{}. {}. {}", stage.name, stage.detail, spoken))
                .w_full()
                .px_3()
                .py_1p5()
                .gap_2()
                .when(ix > 0, |this| this.border_t_1().border_color(theme.border))
                .child(
                    v_flex()
                        .flex_1()
                        .min_w_0()
                        .child(div().text_sm().child(stage.name.clone()))
                        .child(
                            div()
                                .text_xs()
                                .text_color(theme.muted_foreground)
                                .whitespace_normal()
                                .child(stage.detail.clone()),
                        ),
                )
                .when_some(icon, |this, icon| {
                    this.child(Icon::new(icon).small().text_color(theme.muted_foreground))
                })
        });

        v_flex()
            .size_full()
            .bg(theme.background)
            .text_color(theme.foreground)
            .child(TitleBar::new().child(div().text_sm().child(tr("Signal Inspector"))))
            .child(
                v_flex()
                    .id("signal-inspector")
                    .flex_1()
                    .min_h_0()
                    .overflow_y_scroll()
                    .p_3()
                    .gap_3()
                    .child(
                        div()
                            .id("signal-verdict")
                            .role(Role::Status)
                            .text_sm()
                            .font_weight(gpui_kit::FontWeight::SEMIBOLD)
                            .whitespace_normal()
                            .child(self.chain.summary.clone()),
                    )
                    .when(!self.chain.stages.is_empty(), |this| {
                        this.child(
                            v_flex()
                                .id("signal-stages")
                                .role(Role::List)
                                .aria_label(tr("Signal path"))
                                .w_full()
                                .rounded(theme.radius)
                                .border_1()
                                .border_color(theme.border)
                                .children(stages),
                        )
                    })
                    .child(self.meter.clone())
                    .child(
                        div()
                            .text_xs()
                            .text_color(theme.muted_foreground)
                            .whitespace_normal()
                            .child(self.chain.live.join("\n")),
                    ),
            )
    }
}

/// The size the window opens at: the GTK player's.
pub fn default_size() -> gpui_kit::Size<gpui_kit::Pixels> {
    gpui_kit::size(px(380.), px(560.))
}

/// Tells `closed` when the inspector's window goes away, however it went.
pub fn on_closed(
    inspector: &Entity<SignalInspector>,
    cx: &mut App,
    closed: impl FnOnce(&mut App) + 'static,
) {
    cx.observe_release(inspector, move |_, cx| closed(cx)).detach();
}
