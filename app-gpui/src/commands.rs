//! Commands: what a menu item, a key and a toolbar button all name.
//!
//! The tables are `uicore`'s (`Commands.hpp`) — which commands exist, what each
//! is called, which menu it sits in and what key it has — and they stay there,
//! because the tray menu and the remote control read them too. This file turns
//! them into what GPUI wants: one [`Command`] action carrying the id, and key
//! bindings read off the table's own accelerator column.

use std::sync::OnceLock;

use gpui_kit::{Action, App, KeyBinding};

use crate::ffi::ffi::{self, CommandIds, MenuEntry};

/// Dispatched by every menu item, shortcut and button. The window that has
/// focus carries it out.
#[derive(Action, Clone, Debug, PartialEq)]
#[action(namespace = xpcog, no_json)]
pub struct Command(pub i32);

/// The one menu item that is not a command of the table: the list of the
/// table's own shortcuts. Its number is one no command has.
pub const SHORTCUTS: i32 = -2;

/// The key context of a player window. Shortcuts with a modifier are bound here.
pub const WINDOW_CONTEXT: &str = "XPCog";
/// The key context of the playlist table. Bare keys — `Q`, `Del` — are bound
/// here and nowhere wider, so that typing a Q into the filter types a Q.
pub const PLAYLIST_CONTEXT: &str = "Playlist";

pub fn ids() -> &'static CommandIds {
    static IDS: OnceLock<CommandIds> = OnceLock::new();
    IDS.get_or_init(ffi::command_ids)
}

/// One top-level menu and the rows in it.
#[derive(Clone, Debug)]
pub struct Menu {
    pub label: String,
    pub items: Vec<MenuEntry>,
}

/// The menu bar, grouped. The table lists rows in order with their menu's name
/// on each, so a change of name is a new menu.
pub fn menus() -> Vec<Menu> {
    let mut menus: Vec<(String, Menu)> = Vec::new();
    for entry in ffi::menu_layout() {
        match menus.last_mut() {
            Some((key, menu)) if *key == entry.menu => menu.items.push(entry),
            _ => menus.push((
                entry.menu.clone(),
                Menu { label: entry.menu_label.clone(), items: vec![entry] },
            )),
        }
    }
    let mut menus: Vec<Menu> = menus.into_iter().map(|(_, menu)| menu).collect();
    // Beside About, wherever the table put that.
    let about = ids().help_about;
    for menu in &mut menus {
        if let Some(at) = menu.items.iter().position(|item| item.id == about) {
            let mut entry = menu.items[at].clone();
            entry.id = SHORTCUTS;
            entry.label = crate::tr::tr("&Keyboard Shortcuts").replace('&', "");
            entry.accelerator = String::new();
            entry.kind = 0;
            entry.separator_before = false;
            menu.items.insert(at, entry);
            break;
        }
    }
    menus
}

/// `Ctrl+Shift+O` as the table spells it, as GPUI spells it: `ctrl-shift-o`.
/// `None` for an empty accelerator.
pub fn keystroke(accelerator: &str) -> Option<String> {
    if accelerator.is_empty() {
        return None;
    }
    // The key is whatever follows the last `+`, except that a trailing `+` is
    // itself the key ("Ctrl++").
    let (modifiers, key) = match accelerator.strip_suffix('+') {
        Some(rest) => (rest.trim_end_matches('+'), "+"),
        None => match accelerator.rsplit_once('+') {
            Some((modifiers, key)) => (modifiers, key),
            None => ("", accelerator),
        },
    };
    let mut out = String::new();
    for modifier in modifiers.split('+').filter(|m| !m.is_empty()) {
        out.push_str(match modifier {
            "Ctrl" => "ctrl",
            "Shift" => "shift",
            "Alt" => "alt",
            other => return unknown(accelerator, other),
        });
        out.push('-');
    }
    let key = match key {
        "Del" => "delete".to_owned(),
        "PageDown" => "pagedown".to_owned(),
        "PageUp" => "pageup".to_owned(),
        "Return" => "enter".to_owned(),
        other => other.to_lowercase(),
    };
    out.push_str(&key);
    Some(out)
}

fn unknown(accelerator: &str, part: &str) -> Option<String> {
    debug_assert!(false, "accelerator {accelerator:?} has a modifier this does not know: {part:?}");
    None
}

/// True for a shortcut that is a key on its own, with no Ctrl or Alt held.
fn is_bare(keystroke: &str) -> bool {
    !(keystroke.contains("ctrl-") || keystroke.contains("alt-"))
}

pub fn bind_keys(cx: &mut App) {
    let mut bindings = Vec::new();
    let mut seen = std::collections::HashSet::new();
    for entry in ffi::menu_layout().into_iter().chain(ffi::playlist_menu_layout()) {
        let Some(keys) = keystroke(&entry.accelerator) else { continue };
        if !seen.insert((keys.clone(), entry.id)) {
            continue;
        }
        let context = if is_bare(&keys) { PLAYLIST_CONTEXT } else { WINDOW_CONTEXT };
        // Leaked, once, at start-up: the binding table wants the spelling for
        // as long as the program runs, and there are a few dozen of them.
        let keys: &'static str = Box::leak(keys.into_boxed_str());
        bindings.push(KeyBinding::new(keys, Command(entry.id), Some(context)));
    }
    cx.bind_keys(bindings);
}

#[cfg(test)]
mod tests {
    use super::keystroke;

    #[test]
    fn accelerators_become_keystrokes() {
        assert_eq!(keystroke("Ctrl+O").as_deref(), Some("ctrl-o"));
        assert_eq!(keystroke("Ctrl+Shift+O").as_deref(), Some("ctrl-shift-o"));
        assert_eq!(keystroke("Ctrl+,").as_deref(), Some("ctrl-,"));
        assert_eq!(keystroke("Ctrl+PageDown").as_deref(), Some("ctrl-pagedown"));
        assert_eq!(keystroke("Del").as_deref(), Some("delete"));
        assert_eq!(keystroke("Q").as_deref(), Some("q"));
        assert_eq!(keystroke("Ctrl+Alt+I").as_deref(), Some("ctrl-alt-i"));
        assert_eq!(keystroke(""), None);
    }
}
