//! Start-up: the arguments, the application object, the first window.

use std::ffi::c_int;

use gpui_kit::{App, QuitMode, application};

use crate::ffi::ffi;
use crate::desktop::Shell;
use crate::player::Player;

pub fn run(arguments: Vec<String>) -> c_int {
    if arguments.iter().any(|a| a == "--version" || a == "-v") {
        println!("{}", ffi::version_banner());
        return 0;
    }
    crate::logging::install();

    #[cfg(feature = "selftest")]
    let rehearsal = arguments.iter().any(|a| a == "--selftest");
    #[cfg(not(feature = "selftest"))]
    let rehearsal = false;

    let opened: Vec<String> =
        arguments.into_iter().filter(|a| !a.starts_with('-')).map(|a| located(&a)).collect();

    // One player per session. A second launch gives the first what it was
    // started with and goes; decided here, before the library is opened.
    if !rehearsal && ffi::hand_over(&opened) {
        return 0;
    }

    application().with_assets(crate::assets::Assets).run(move |cx: &mut App| {
        gpui_kit::init(cx);
        crate::commands::bind_keys(cx);

        // Closing the last window is not quitting: the player may be in the
        // tray, or between its main window and its mini one.
        cx.set_quit_mode(QuitMode::Explicit);

        let player = Player::new(rehearsal, cx);
        crate::theme::ThemeDriver::install(player.clone(), cx);
        crate::motion::install(player.clone(), cx);
        crate::font::install(player.clone(), cx);
        let shell = Shell::install(player.clone(), cx);

        player.update(cx, |player, _| {
            player.start();
            if !opened.is_empty() {
                open(player, &opened);
            }
        });
        shell.update(cx, |shell, cx| shell.show_tray(cx));

        #[cfg(feature = "selftest")]
        if rehearsal {
            crate::selftest::start(player, cx);
        }
    });

    #[cfg(feature = "selftest")]
    if rehearsal {
        return crate::selftest::exit_code();
    }
    0
}

/// A launch's argument as something that means the same from any directory:
/// a URL as it is, a path made absolute. The player that ends up opening it
/// may be another process, started somewhere else.
fn located(argument: &str) -> String {
    if argument.contains("://") {
        return argument.to_owned();
    }
    std::path::absolute(argument)
        .map(|path| path.to_string_lossy().into_owned())
        .unwrap_or_else(|_| argument.to_owned())
}

/// Hands the session whatever a launch named: URLs as URLs, everything else as
/// a path, which is what a shell or a file manager passes.
pub fn open(player: &mut Player, arguments: &[String]) {
    let (urls, paths): (Vec<String>, Vec<String>) =
        arguments.iter().cloned().partition(|a| a.contains("://"));
    if !paths.is_empty() {
        player.ffi_mut().add_paths(&paths, -1);
    }
    if !urls.is_empty() {
        player.ffi_mut().add_urls(&urls, -1);
    }
}

#[cfg(test)]
mod tests {
    use super::located;

    #[test]
    fn a_url_is_left_alone_and_a_path_is_made_absolute() {
        assert_eq!(located("https://example.com/a.mp3"), "https://example.com/a.mp3");
        assert!(std::path::Path::new(&located("a.flac")).is_absolute());
    }
}
