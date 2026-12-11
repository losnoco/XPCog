//! XPCog's interface, on GPUI Kit.
//!
//! The player is a C++ executable that links this crate as a static library and
//! calls [`xpcog_gpui_main`]; `app-gpui/CMakeLists.txt` says why it is that way
//! round. Everything the interface is an interface *to* is reached through
//! [`ffi`], and `bridge/Bridge.hpp` is where that seam is described.

mod app;
mod assets;
mod commands;
mod desktop;
mod dialogs;
mod events;
mod ffi;
mod font;
mod logging;
mod main_window;
mod mini_player;
mod motion;
mod paint;
mod panes;
mod player;
mod preferences;
mod playlist_table;
mod sc55;
mod seek_bar;
mod signal_inspector;
mod tag_editor;
#[cfg(feature = "selftest")]
mod selftest;
mod theme;
mod tr;
mod visualizers;

use std::ffi::{CStr, c_char, c_int};

/// The player's `main`. `argv` is the process's own: `argv[0]` is skipped, and
/// each remaining argument is a file, a folder or a URL to open.
///
/// # Safety
///
/// `argv` must point to `argc` NUL-terminated strings, as `main`'s does.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn xpcog_gpui_main(argc: c_int, argv: *const *const c_char) -> c_int {
    let mut arguments = Vec::new();
    for i in 1..usize::try_from(argc).unwrap_or(0) {
        // SAFETY: the caller's contract, above.
        let argument = unsafe { CStr::from_ptr(*argv.add(i)) };
        arguments.push(argument.to_string_lossy().into_owned());
    }
    app::run(arguments)
}
