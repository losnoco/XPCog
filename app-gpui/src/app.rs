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

    let opened: Vec<String> = arguments.into_iter().filter(|a| !a.starts_with('-')).collect();

    application().with_assets(crate::assets::Assets).run(move |cx: &mut App| {
        gpui_kit::init(cx);
        crate::commands::bind_keys(cx);

        // Closing the last window is not quitting: the player may be in the
        // tray, or between its main window and its mini one.
        cx.set_quit_mode(QuitMode::Explicit);

        let player = Player::new(rehearsal, cx);
        let shell = Shell::install(player.clone(), cx);

        player.update(cx, |player, _| {
            player.start(0);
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

/// Hands the session whatever a launch named: URLs as URLs, everything else as
/// a path, which is what a shell or a file manager passes.
pub fn open(player: &mut Player, arguments: &[String]) {
    let (urls, paths): (Vec<String>, Vec<String>) =
        arguments.iter().cloned().partition(|a| a.contains("://"));
    if !paths.is_empty() {
        let absolute: Vec<String> = paths
            .iter()
            .map(|p| {
                std::path::absolute(p)
                    .map(|a| a.to_string_lossy().into_owned())
                    .unwrap_or_else(|_| p.clone())
            })
            .collect();
        player.ffi_mut().add_paths(&absolute, -1);
    }
    if !urls.is_empty() {
        player.ffi_mut().add_urls(&urls, -1);
    }
}
