//! The player outside any one window: which windows are open, the tray, and
//! what closing a window means.
//!
//! GPUI cannot hide a window and show it again, so nothing here tries to. The
//! main window is closed when the mini player takes over or the player goes to
//! the tray, and opened afresh when it is wanted back; everything it shows is
//! the session's, and what it remembers about itself it writes to the settings
//! on its way out. The application therefore quits when told to, not when its
//! last window goes.

use gpui_kit::component::TitleBar;
use gpui_kit::{
    AnyWindowHandle, App, AppContext as _, Bounds, Context, Entity, Global, Subscription,
    WeakEntity, WindowBounds, WindowKind, WindowOptions, px, size,
};

use crate::commands::{self, Command};
use crate::events::Event;
use crate::ffi::ffi::{self, TrayPicture};
use crate::main_window::{GEOMETRY_KEY, MainWindow};
use crate::mini_player::MiniPlayer;
use crate::player::Player;

pub struct Shell {
    player: Entity<Player>,
    main: Option<(AnyWindowHandle, WeakEntity<MainWindow>)>,
    mini: Option<AnyWindowHandle>,
    /// A window has been asked for and is not up yet; asking again would
    /// make two.
    opening: bool,
    _subscription: Subscription,
}

struct TheShell(Entity<Shell>);

impl Global for TheShell {}

impl Shell {
    /// Makes the shell and opens the window the last run was left in.
    pub fn install(player: Entity<Player>, cx: &mut App) -> Entity<Self> {
        let shell = cx.new(|cx| {
            let subscription = cx.subscribe(&player, Self::on_player_event);
            Self { player, main: None, mini: None, opening: false, _subscription: subscription }
        });
        cx.set_global(TheShell(shell.clone()));
        shell.update(cx, |shell, cx| {
            if shell.player.read(cx).setting_bool("miniMode") {
                shell.open_mini(cx);
            } else {
                shell.open_main(cx);
            }
        });
        shell
    }

    pub fn get(cx: &App) -> Entity<Self> {
        cx.global::<TheShell>().0.clone()
    }

    /// Puts the player in the tray, if the desktop has one. After
    /// `Player::start`, which is what finds that out.
    pub fn show_tray(&mut self, cx: &mut Context<Self>) {
        if !self.player.read(cx).ffi().has_tray() {
            return;
        }
        let pictures = tray_pictures();
        self.player.update(cx, |player, _| player.ffi_mut().set_tray_icon(pictures));
    }

    /// The main window, when it is open.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn main(&self) -> Option<(AnyWindowHandle, Entity<MainWindow>)> {
        let (handle, view) = self.main.as_ref()?;
        Some((*handle, view.upgrade()?))
    }

    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn mini(&self) -> Option<AnyWindowHandle> {
        self.mini
    }

    fn on_player_event(&mut self, _: Entity<Player>, event: &Event, cx: &mut Context<Self>) {
        match event {
            Event::RaiseRequested | Event::ShowRequested => self.show(cx),
            Event::QuitRequested => self.quit(cx),
            Event::TrayCommand(id) => self.run(*id, cx),
            _ => {}
        }
    }

    /// A command from somewhere that is not a window: the tray's menu.
    fn run(&mut self, id: i32, cx: &mut Context<Self>) {
        let ids = commands::ids();
        if id == ids.file_quit {
            self.quit(cx);
        } else if id == ids.view_mini_player {
            self.set_mini(self.mini.is_none(), cx);
        } else if !self.player.update(cx, |player, _| player.invoke(id, &[])) {
            // Not the session's, so a window's: the main window knows it, and
            // only if it is there to be asked.
            if let Some((handle, _)) = self.main {
                handle
                    .update(cx, |_, window, cx| window.dispatch_action(Box::new(Command(id)), cx))
                    .ok();
            }
        }
    }

    /// Brings the player to the front in whichever shape it is in.
    pub fn show(&mut self, cx: &mut Context<Self>) {
        match self.mini.or(self.main.as_ref().map(|(handle, _)| *handle)) {
            Some(handle) => {
                let raised = handle.update(cx, |_, window, cx| {
                    window.activate_window();
                    cx.activate(true);
                });
                if raised.is_err() {
                    // Gone without saying so. Forget it and start again.
                    self.main = None;
                    self.mini = None;
                    self.open_main(cx);
                }
            }
            None => self.open_main(cx),
        }
    }

    fn open_main(&mut self, cx: &mut Context<Self>) {
        if self.opening {
            return;
        }
        self.opening = true;
        let player = self.player.clone();
        let (width, height) = saved_size(&player.read(cx).setting(GEOMETRY_KEY));
        let options = WindowOptions {
            window_bounds: Some(WindowBounds::Windowed(Bounds::centered(
                None,
                size(px(width), px(height)),
                cx,
            ))),
            window_min_size: Some(size(px(640.), px(360.))),
            app_id: Some(ffi::desktop_id()),
            ..window_chrome()
        };
        let window = gpui_kit::open_window(options, cx, move |window, cx| {
            cx.new(|cx| MainWindow::new(player, window, cx))
        });
        cx.spawn(async move |this, cx| {
            let opened = window.await;
            this.update(cx, |this, _| {
                this.opening = false;
                match opened {
                    Ok((handle, view)) => this.main = Some((handle, view.downgrade())),
                    Err(error) => log::error!("the main window did not open: {error}"),
                }
            })
            .ok();
        })
        .detach();
    }

    fn open_mini(&mut self, cx: &mut Context<Self>) {
        if self.opening {
            return;
        }
        self.opening = true;
        let player = self.player.clone();
        let floating = player.read(cx).setting_bool("floatingMiniWindow");
        let options = WindowOptions {
            window_bounds: Some(WindowBounds::Windowed(Bounds::centered(
                None,
                size(px(520.), px(112.)),
                cx,
            ))),
            window_min_size: Some(size(px(380.), px(112.))),
            kind: if floating { WindowKind::Floating } else { WindowKind::Normal },
            app_id: Some(ffi::desktop_id()),
            ..window_chrome()
        };
        let window = gpui_kit::open_window(options, cx, move |window, cx| {
            cx.new(|cx| MiniPlayer::new(player, window, cx))
        });
        cx.spawn(async move |this, cx| {
            let opened = window.await;
            this.update(cx, |this, cx| {
                this.opening = false;
                match opened {
                    Ok((handle, _)) => {
                        this.mini = Some(handle);
                        // The mode may have been left again while the window
                        // was on its way.
                        if !this.player.read(cx).setting_bool("miniMode") {
                            this.set_mini(false, cx);
                        }
                    }
                    Err(error) => {
                        log::error!("the mini player did not open: {error}");
                        this.open_main(cx);
                    }
                }
            })
            .ok();
        })
        .detach();
    }

    /// Swaps the main window for the mini player, or back. Recorded as it
    /// changes, which is where Cog records it: after a crash, the mode you
    /// were last in is the one you come back to.
    pub fn set_mini(&mut self, on: bool, cx: &mut Context<Self>) {
        self.player.update(cx, |player, _| player.set_setting_bool("miniMode", on));
        if on {
            if self.mini.is_none() {
                self.open_mini(cx);
            }
            if let Some((handle, view)) = self.main.take() {
                handle
                    .update(cx, |_, window, cx| {
                        if let Some(view) = view.upgrade() {
                            view.update(cx, |view, cx| view.persist(window, cx));
                        }
                        window.remove_window();
                    })
                    .ok();
                self.player.update(cx, |player, _| player.ffi_mut().set_window(0));
            }
        } else {
            if let Some(mini) = self.mini.take() {
                mini.update(cx, |_, window, _| window.remove_window()).ok();
            }
            self.show(cx);
        }
    }

    /// The main window is closing, by its own close button; it has saved what
    /// it remembers. Either the player lives on in the tray or this is the end.
    pub fn main_closed(&mut self, cx: &mut Context<Self>) {
        self.main = None;
        self.player.update(cx, |player, _| player.ffi_mut().set_window(0));
        if self.mini.is_some() {
            return;
        }
        if self.player.read(cx).ffi().closes_to_tray() {
            self.player.update(cx, |player, _| player.ffi_mut().announce_hidden());
        } else {
            self.quit(cx);
        }
    }

    /// The mini player's own close button: back to the full window, which is
    /// what dismissing it means.
    pub fn mini_closed(&mut self, cx: &mut Context<Self>) {
        self.mini = None;
        self.player.update(cx, |player, _| player.set_setting_bool("miniMode", false));
        self.show(cx);
    }

    pub fn quit(&mut self, cx: &mut Context<Self>) {
        if let Some((handle, view)) = self.main.take() {
            // Fails when the window is the one asking, and then it has
            // already saved.
            handle
                .update(cx, |_, window, cx| {
                    if let Some(view) = view.upgrade() {
                        view.update(cx, |view, cx| view.persist(window, cx));
                    }
                })
                .ok();
        }
        self.player.update(cx, |player, _| {
            player.ffi_mut().remove_tray();
            player.ffi_mut().save();
        });
        cx.quit();
    }
}

/// The window as the operating system names it, for what has to be told which
/// window is the player's: an HWND on Windows. Nothing elsewhere asks, so
/// elsewhere it is 0.
#[cfg(target_os = "windows")]
pub fn native_window(window: &gpui_kit::Window) -> usize {
    use raw_window_handle::{HasWindowHandle, RawWindowHandle};
    // Named in full: `Window` has a method of its own called `window_handle`,
    // and it answers with GPUI's handle, not the system's.
    match HasWindowHandle::window_handle(window).map(|handle| handle.as_raw()) {
        Ok(RawWindowHandle::Win32(handle)) => handle.hwnd.get() as usize,
        _ => 0,
    }
}

#[cfg(not(target_os = "windows"))]
pub fn native_window(_: &gpui_kit::Window) -> usize {
    0
}

/// `width,height` as the last run left it, or the size the window starts at.
/// What every window of the player opens with: its own title bar, drawn by
/// the kit, and no second one from the window manager around it. A request
/// and no more -- a session that cannot grant it decorates the window itself,
/// and the kit's bar then leaves its buttons out.
pub fn window_chrome() -> WindowOptions {
    WindowOptions {
        window_decorations: Some(gpui_kit::WindowDecorations::Client),
        ..TitleBar::window_options()
    }
}

fn saved_size(text: &str) -> (f32, f32) {
    const DEFAULT: (f32, f32) = (1100., 680.);
    let mut parts = text.split(',').map(|part| part.trim().parse::<f32>());
    match (parts.next(), parts.next()) {
        (Some(Ok(width)), Some(Ok(height))) if width >= 320. && height >= 200. => (width, height),
        _ => DEFAULT,
    }
}

/// The application's icon at the sizes a tray asks for, as the tray wants
/// them: straight alpha, A R G B.
fn tray_pictures() -> Vec<TrayPicture> {
    const ICONS: [&[u8]; 5] = [
        include_bytes!("../../assets/icons/xpcog-16.png"),
        include_bytes!("../../assets/icons/xpcog-24.png"),
        include_bytes!("../../assets/icons/xpcog-32.png"),
        include_bytes!("../../assets/icons/xpcog-48.png"),
        include_bytes!("../../assets/icons/xpcog-64.png"),
    ];
    ICONS
        .iter()
        .filter_map(|bytes| {
            let picture =
                image::load_from_memory_with_format(bytes, image::ImageFormat::Png).ok()?.to_rgba8();
            Some(TrayPicture {
                width: picture.width() as i32,
                height: picture.height() as i32,
                argb: argb(picture.as_raw()),
            })
        })
        .collect()
}

fn argb(rgba: &[u8]) -> Vec<u8> {
    rgba.chunks_exact(4).flat_map(|p| [p[3], p[0], p[1], p[2]]).collect()
}

#[cfg(test)]
mod tests {
    use super::{argb, saved_size};

    #[test]
    fn a_saved_size_is_two_numbers_or_the_default() {
        assert_eq!(saved_size("900,600"), (900., 600.));
        assert_eq!(saved_size(""), (1100., 680.));
        assert_eq!(saved_size("900"), (1100., 680.));
        assert_eq!(saved_size("10,10"), (1100., 680.));
        assert_eq!(saved_size("a,b"), (1100., 680.));
    }

    #[test]
    fn alpha_goes_first() {
        assert_eq!(argb(&[1, 2, 3, 4, 5, 6, 7, 8]), [4, 1, 2, 3, 8, 5, 6, 7]);
    }
}
