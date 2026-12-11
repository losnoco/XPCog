//! Start-up: the arguments, the application object, the first window.

use std::ffi::c_int;

use gpui_kit::component::TitleBar;
use gpui_kit::{
    App, AppContext as _, Bounds, WindowBounds, WindowOptions, application, px, size,
};

use crate::ffi::ffi;
use crate::main_window::{GEOMETRY_KEY, MainWindow};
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

        let player = Player::new(rehearsal, cx);
        let window_player = player.clone();
        let (width, height) = saved_size(&player.read(cx).setting(GEOMETRY_KEY));
        let options = WindowOptions {
            window_bounds: Some(WindowBounds::Windowed(Bounds::centered(
                None,
                size(px(width), px(height)),
                cx,
            ))),
            window_min_size: Some(size(px(640.), px(360.))),
            app_id: Some(ffi::desktop_id()),
            ..TitleBar::window_options()
        };
        let window = gpui_kit::open_window(options, cx, move |window, cx| {
            cx.new(|cx| MainWindow::new(window_player, window, cx))
        });

        player.update(cx, |player, _| {
            player.start(0);
            if !opened.is_empty() {
                open(player, &opened);
            }
        });

        #[cfg(feature = "selftest")]
        if rehearsal {
            crate::selftest::start(player, window, cx);
            return;
        }
        window.detach();
    });

    #[cfg(feature = "selftest")]
    if rehearsal {
        return crate::selftest::exit_code();
    }
    0
}

/// `width,height` as the last run left it, or the size the window starts at.
fn saved_size(text: &str) -> (f32, f32) {
    const DEFAULT: (f32, f32) = (1100., 680.);
    let mut parts = text.split(',').map(|part| part.trim().parse::<f32>());
    match (parts.next(), parts.next()) {
        (Some(Ok(width)), Some(Ok(height))) if width >= 320. && height >= 200. => (width, height),
        _ => DEFAULT,
    }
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

#[cfg(test)]
mod tests {
    use super::saved_size;

    #[test]
    fn a_saved_size_is_two_numbers_or_the_default() {
        assert_eq!(saved_size("900,600"), (900., 600.));
        assert_eq!(saved_size(""), (1100., 680.));
        assert_eq!(saved_size("900"), (1100., 680.));
        assert_eq!(saved_size("10,10"), (1100., 680.));
        assert_eq!(saved_size("a,b"), (1100., 680.));
    }
}
