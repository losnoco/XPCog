//! The family the interface is written in: the listener's, or the desktop's.

use gpui_kit::component::Theme;
use gpui_kit::{App, AppContext as _, Entity, Global, SharedString, Subscription};

use crate::events::Event;
use crate::ffi::ffi::Choice;
use crate::player::Player;
use crate::tr::tr;

/// The setting: a family's name, or empty for the desktop's own.
pub const SETTING: &str = "interfaceFont";

struct Font {
    player: Entity<Player>,
    /// What the kit wrote the interface in before anyone chose: what an
    /// empty setting goes back to.
    system: SharedString,
    _subscription: Subscription,
}

struct TheFont(Entity<Font>);

impl Global for TheFont {}

/// Remembers the desktop's family and starts following the setting.
pub fn install(player: Entity<Player>, cx: &mut App) {
    let system = Theme::global(cx).font_family.clone();
    let font = cx.new(|cx| {
        let subscription = cx.subscribe(&player, |_: &mut Font, _, event, cx| {
            if matches!(event, Event::EffectApplied { key, .. } if key == SETTING) {
                // Afterwards: `apply` reads this entity, which cannot be
                // read while it is the one being told.
                cx.defer(apply);
            }
        });
        Font { player, system, _subscription: subscription }
    });
    cx.set_global(TheFont(font));
    apply(cx);
}

/// Writes the interface in the family the setting names. Also called when the
/// desktop goes light or dark, because the kit loads the other mode's theme
/// then, and that theme names a family of its own.
pub fn apply(cx: &mut App) {
    let Some(font) = cx.try_global::<TheFont>().map(|font| font.0.clone()) else {
        return;
    };
    let (wanted, system) = {
        let font = font.read(cx);
        (font.player.read(cx).setting(SETTING), font.system.clone())
    };
    let family = chosen(&wanted, &families(cx)).map_or(system, SharedString::from);
    if Theme::global(cx).font_family != family {
        Theme::update(cx, |theme| theme.font_family = family);
    }
}

/// The families installed here, in the order a person looks for one.
pub fn families(cx: &App) -> Vec<String> {
    sorted(cx.text_system().all_font_names())
}

/// What Preferences offers: the desktop's own first, under an empty name.
pub fn choices(cx: &App) -> Vec<Choice> {
    let mut choices = vec![Choice { value: String::new(), label: tr("The system's font") }];
    choices.extend(
        families(cx).into_iter().map(|family| Choice { value: family.clone(), label: family }),
    );
    choices
}

/// Without the platform's hidden families (their names start with a dot),
/// without repeats, and in alphabetical order whatever the case.
fn sorted(mut names: Vec<String>) -> Vec<String> {
    names.retain(|name| !name.is_empty() && !name.starts_with('.'));
    names.sort_by_key(|name| name.to_lowercase());
    names.dedup();
    names
}

/// The family to use for a setting, if it names one that is installed.
fn chosen(wanted: &str, installed: &[String]) -> Option<String> {
    installed.iter().find(|family| family.as_str() == wanted).cloned()
}

#[cfg(test)]
mod tests {
    use super::{chosen, sorted};

    #[test]
    fn families_are_listed_once_each_in_order_without_the_hidden_ones() {
        let names = ["Noto Sans", ".SystemUIFont", "cantarell", "Noto Sans", "", "Hack"];
        let names = names.iter().map(|name| name.to_string()).collect();
        assert_eq!(sorted(names), ["cantarell", "Hack", "Noto Sans"]);
    }

    #[test]
    fn a_family_that_is_not_installed_is_not_chosen() {
        let installed = ["Hack".to_owned(), "Noto Sans".to_owned()];
        assert_eq!(chosen("Hack", &installed).as_deref(), Some("Hack"));
        assert_eq!(chosen("Segoe UI", &installed), None);
        assert_eq!(chosen("", &installed), None);
    }
}
