//! Whether the interface moves, and the one way it does.
//!
//! Two things can ask it to keep still: the listener, in Preferences, and the
//! desktop, through its accessibility settings. Either is enough. The answer
//! goes to GPUI as `reduce_motion`, which every animation made through
//! `with_animation` -- the kit's own as much as the ones here -- already obeys
//! by drawing its last frame and asking for no more.
//!
//! What the music draws is not in this: a spectrum that stopped would be a
//! broken spectrum, not a calmer one.

use std::time::Duration;

use gpui_kit::{
    Animation, AnimationElement, AnimationExt as _, App, AppContext as _, ElementId, Entity,
    Global, Styled, Subscription, ease_out_quint, px,
};

use crate::events::Event;
use crate::player::Player;

/// The setting: on, and the interface animates where the desktop lets it.
pub const SETTING: &str = "interfaceAnimations";

/// How long something takes to arrive. Short: it is a cue, not a show.
const ARRIVAL: Duration = Duration::from_millis(180);

struct Motion {
    player: Entity<Player>,
    _subscription: Subscription,
}

struct TheMotion(Entity<Motion>);

impl Global for TheMotion {}

/// Reads both answers and starts following the setting.
pub fn install(player: Entity<Player>, cx: &mut App) {
    let motion = cx.new(|cx| {
        let subscription = cx.subscribe(&player, |_: &mut Motion, player, event, cx| {
            if matches!(event, Event::EffectApplied { key, .. } if key == SETTING) {
                apply(&player, cx);
            }
        });
        Motion { player: player.clone(), _subscription: subscription }
    });
    cx.set_global(TheMotion(motion));
    apply(&player, cx);
}

/// Asks the desktop again. Its switch can be thrown while the player runs, and
/// nothing announces it, so this is called when a window comes forward --
/// which is what happens after a visit to the system's settings.
pub fn refresh(cx: &mut App) {
    if let Some(player) = cx.try_global::<TheMotion>().map(|motion| motion.0.read(cx).player.clone()) {
        apply(&player, cx);
    }
}

fn apply(player: &Entity<Player>, cx: &mut App) {
    let reduce = {
        let player = player.read(cx);
        still(player.setting_bool(SETTING), player.ffi().prefers_reduced_motion())
    };
    cx.set_reduce_motion(reduce);
}

/// Still, if either the listener or the desktop says so.
fn still(animations: bool, desktop_reduces: bool) -> bool {
    !animations || desktop_reduces
}

/// Something that has just appeared: it fades in, a little to the right of
/// where it ends up. Once, for as long as `id` stays on screen; an element
/// that goes away and comes back arrives again.
pub fn arriving<E>(element: E, id: impl Into<ElementId>) -> AnimationElement<E>
where
    E: Styled + gpui_kit::IntoElement + 'static,
{
    element.with_animation(
        id,
        Animation::new(ARRIVAL).with_easing(ease_out_quint()),
        |element, t| element.opacity(t).relative().left(px(12. * (1. - t))),
    )
}

/// The same, for something that comes up from below.
pub fn rising<E>(element: E, id: impl Into<ElementId>) -> AnimationElement<E>
where
    E: Styled + gpui_kit::IntoElement + 'static,
{
    element.with_animation(
        id,
        Animation::new(ARRIVAL).with_easing(ease_out_quint()),
        |element, t| element.opacity(t).relative().top(px(8. * (1. - t))),
    )
}

#[cfg(test)]
mod tests {
    use super::still;

    #[test]
    fn either_the_listener_or_the_desktop_is_enough_to_keep_it_still() {
        assert!(!still(true, false));
        assert!(still(false, false));
        assert!(still(true, true));
        assert!(still(false, true));
    }
}
