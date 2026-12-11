//! `xpcog-gpui --selftest`: the interface, walked.
//!
//! The real window on the real platform, over a player that plays to nowhere
//! and keeps its settings in memory. It is the counterpart of the GTK player's
//! `xpcog-gtk-tests`: open everything, do the things a listener does, and fail
//! on any step that did not come out as expected or any error GPUI logged on
//! the way. Needs a display; ctest runs it under Xvfb.
//!
//! `XPCOG_SELFTEST_HOLD=<step>` stops at the named step for a few seconds, so
//! that the screen can be looked at — or photographed — in that state.

use std::ffi::c_int;
use std::path::PathBuf;
use std::sync::atomic::{AtomicI32, Ordering};
use std::time::{Duration, Instant};

use gpui_kit::component::Theme;
use gpui_kit::{AnyWindowHandle, App, AsyncApp, Entity, Hsla, Rgba};

use crate::commands::{self, Command};
use crate::desktop::Shell;
use crate::ffi::ffi;
use crate::main_window::MainWindow;
use crate::panes::SidePage;
use crate::player::Player;
use crate::theme::{self, ThemeDriver, palette};

static EXIT: AtomicI32 = AtomicI32::new(1);

pub fn exit_code() -> c_int {
    EXIT.load(Ordering::Relaxed)
}

pub fn start(player: Entity<Player>, cx: &mut App) {
    cx.spawn(async move |cx| {
        let mut walk = match main_window(cx).await {
            Some((handle, view)) => {
                Walk { cx: cx.clone(), handle, view, player, failures: Vec::new() }
            }
            None => {
                eprintln!("selftest: the window did not open");
                cx.update(|cx| cx.quit());
                return;
            }
        };
        // Counted from here: what the platform says while it starts up is about
        // the display it found (a bare Xvfb has no pointer device, and GPUI
        // calls that an error), not about the interface.
        let before = crate::logging::errors();
        walk.run().await;

        let errors = crate::logging::errors() - before;
        if errors > 0 {
            walk.failures.push(format!("{errors} error(s) were logged"));
        }
        for failure in &walk.failures {
            eprintln!("selftest: FAILED: {failure}");
        }
        if walk.failures.is_empty() {
            eprintln!("selftest: passed");
            EXIT.store(0, Ordering::Relaxed);
        }
        cx.update(|cx| cx.quit());
    })
    .detach();
}

/// The main window, once the shell has it up. It is opened and closed more
/// than once in a run, so this is asked each time and not kept.
async fn main_window(cx: &mut AsyncApp) -> Option<(AnyWindowHandle, Entity<MainWindow>)> {
    for _ in 0..200 {
        if let Some(found) = cx.update(|cx| Shell::get(cx).read(cx).main()) {
            return Some(found);
        }
        cx.background_executor().timer(Duration::from_millis(50)).await;
    }
    None
}

struct Walk {
    cx: AsyncApp,
    handle: AnyWindowHandle,
    view: Entity<MainWindow>,
    player: Entity<Player>,
    failures: Vec<String>,
}

impl Walk {
    async fn run(&mut self) {
        let tracks = fixtures(5);
        let count = tracks.len();

        // Opening files reads them on another thread; the rows arrive later.
        self.player.update(&mut self.cx, |player, _| player.ffi_mut().add_paths(&tracks, -1));
        self.until("the opened files become rows", |walk| walk.rows() == count).await;
        let title = self.player.read_with(&self.cx, |player, _| player.ffi().cell_text(0, 2));
        self.check(&format!("the first row is titled for its file (it says {title:?})"), |_| {
            title.starts_with("tone-1")
        });
        self.hold("playlist").await;

        // Select All, by the command a menu item or Ctrl+A sends.
        self.command(commands::ids().edit_select_all);
        self.settle().await;
        self.check("Select All selects every row", |walk| walk.selection().len() == count);
        self.hold("selected").await;

        // Play, by the transport's command.
        self.command(commands::ids().playback_play_pause);
        self.until("playback starts", |walk| {
            walk.player.read_with(&walk.cx, |player, _| player.playing && !player.paused)
        })
        .await;
        self.until("the clock moves", |walk| {
            walk.player.read_with(&walk.cx, |player, _| player.position > 0.0 && player.duration > 0.0)
        })
        .await;
        self.check("the window is titled for the track", |walk| {
            walk.player.read_with(&walk.cx, |player, _| player.now.display.contains("tone-"))
        });
        self.hold("playing").await;

        // The panes, each by its View menu command, while there is a track
        // for them to be about.
        self.command(commands::ids().view_info);
        self.until("View > Info opens the side pane on Info", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.side() == Some(SidePage::Info))
        })
        .await;
        self.until("the Info pane describes the playing track", |walk| {
            walk.view.read_with(&walk.cx, |view, cx| view.info_fields(cx) > 0)
        })
        .await;
        self.hold("info").await;
        self.command(commands::ids().view_lyrics);
        self.until("View > Lyrics switches the side pane to Lyrics", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.side() == Some(SidePage::Lyrics))
        })
        .await;
        self.until("the Lyrics pane says something, if only that there are none", |walk| {
            walk.view.read_with(&walk.cx, |view, cx| view.lyric_lines(cx) > 0)
        })
        .await;
        self.hold("lyrics").await;
        self.command(commands::ids().view_lyrics);
        self.until("View > Lyrics again closes the side pane", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.side().is_none())
        })
        .await;
        self.command(commands::ids().view_file_tree);
        self.until("View > File Tree opens the file tree", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.file_tree_shown())
        })
        .await;
        let folder = std::path::Path::new(&tracks[0]).parent().unwrap().to_string_lossy().into_owned();
        let listed = self.view.update(&mut self.cx, |view, cx| view.browse(&folder, cx));
        self.check(&format!("the file tree lists the folder's {count} files (it lists {listed})"), |_| {
            listed == count
        });
        self.hold("files").await;
        self.command(commands::ids().view_file_tree);
        self.until("View > File Tree again closes it", |walk| {
            walk.view.read_with(&walk.cx, |view, _| !view.file_tree_shown())
        })
        .await;
        for (name, command) in [
            ("spectrum", commands::ids().view_spectrum),
            ("scope", commands::ids().view_oscilloscope),
            ("meter", commands::ids().view_vu_meter),
            ("envelope", commands::ids().view_envelope),
            ("equalizer", commands::ids().view_equalizer),
            ("speed", commands::ids().view_speed),
            #[cfg(feature = "sc55")]
            ("sc55", commands::ids().view_sc55_panel),
        ] {
            self.command(command);
            self.until(&format!("the {name} tool opens"), |walk| {
                walk.view.read_with(&walk.cx, |view, _| view.tool_shown(name))
            })
            .await;
        }
        for name in ["spectrum", "scope", "meter", "envelope"] {
            self.until(&format!("the {name} shows the music"), |walk| {
                walk.view.read_with(&walk.cx, |view, cx| view.visual_has_signal(name, cx))
            })
            .await;
        }
        self.hold("tools").await;
        self.command(commands::ids().view_speed);
        self.until("the speed tool closes", |walk| {
            walk.view.read_with(&walk.cx, |view, _| !view.tool_shown("speed"))
        })
        .await;

        // Preferences, page by page: each one has to lay out and draw
        // without an error being logged.
        self.command(commands::ids().file_preferences);
        self.until("File > Preferences opens its window", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.preferences().is_some())
        })
        .await;
        let preferences = self.view.read_with(&self.cx, |view, _| view.preferences()).unwrap();
        let pages = preferences.read_with(&self.cx, |view, cx| view.page_count(cx));
        self.check(&format!("Preferences has its pages ({pages})"), |_| pages >= 10);
        self.check("Preferences opens on Playlist", |walk| {
            preferences.read_with(&walk.cx, |view, cx| view.selected(cx)) == 1
        });
        let logged = crate::logging::errors();
        for page in 0..pages {
            preferences.update(&mut self.cx, |view, cx| view.select(page, cx));
            self.settle().await;
            if page == 2 {
                self.hold("preferences").await;
            }
        }
        self.check("every Preferences page draws without an error", |_| {
            crate::logging::errors() == logged
        });
        self.view.update(&mut self.cx, |view, cx| view.close_preferences(cx));
        self.until("Preferences closes", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.preferences().is_none())
        })
        .await;

        // The tag editor, on the playing track. Whether a file's tags can
        // be written is the codec's to say, so a build that cannot write
        // these says so here instead of passing silently.
        self.command(commands::ids().playlist_edit_tags);
        self.settle().await;
        match self.view.read_with(&self.cx, |view, _| view.tag_editor()) {
            Some(editor) => {
                self.check("Edit Tags opens the editor with its named fields", |walk| {
                    editor.read_with(&walk.cx, |editor, _| editor.field_count()) == 11
                });
                self.check("nothing is changed until something is typed", |walk| {
                    !editor.read_with(&walk.cx, |editor, _| editor.changed())
                });
                let typed = self.handle.update(&mut self.cx, |_, window, cx| {
                    editor.update(cx, |editor, cx| editor.type_into(3, "A title", window, cx));
                });
                self.check("typing a title makes the tags worth saving", |walk| {
                    typed.is_ok() && editor.read_with(&walk.cx, |editor, _| editor.changed())
                });
                self.hold("tags").await;
                self.close_dialog().await;
            }
            None => eprintln!("selftest: SKIPPED: the tag editor (these files' tags cannot be written)"),
        }

        // About: its three pages, and a credits table that names the
        // interface's own libraries.
        self.command(commands::ids().help_about);
        self.settle().await;
        match self.view.read_with(&self.cx, |view, _| view.about_box()) {
            Some(about) => {
                self.check("About lists who the player is built on", |walk| {
                    about.read_with(&walk.cx, |about, _| about.credit_count()) > 20
                });
                let before = crate::logging::errors();
                for _ in 0..3 {
                    about.update(&mut self.cx, |about, cx| about.turn(cx));
                    self.settle().await;
                }
                self.hold("about").await;
                self.check("every About page draws without an error", |_| crate::logging::errors() == before);
            }
            None => self.failures.push("About did not open".into()),
        }
        self.close_dialog().await;

        self.command(commands::SHORTCUTS);
        self.settle().await;
        self.hold("shortcuts").await;
        self.close_dialog().await;

        self.command(commands::ids().file_open_url);
        self.settle().await;
        self.hold("url").await;
        self.close_dialog().await;

        // The inspector is a window of its own, and says what the path is
        // while something is going down it.
        self.command(commands::ids().view_signal_inspector);
        self.until("View > Signal Inspector opens its window", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.inspector().is_some())
        })
        .await;
        self.until("the inspector lists the stages of the signal path", |walk| {
            walk.view.read_with(&walk.cx, |view, cx| {
                view.inspector().is_some_and(|inspector| {
                    let inspector = inspector.read(cx);
                    inspector.stage_count() > 0 && !inspector.summary().is_empty()
                })
            })
        })
        .await;
        self.hold("inspector").await;
        self.command(commands::ids().view_signal_inspector);
        self.until("View > Signal Inspector again closes it", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.inspector().is_none())
        })
        .await;

        self.command(commands::ids().playback_play_pause);
        self.until("playback pauses", |walk| {
            walk.player.read_with(&walk.cx, |player, _| player.paused)
        })
        .await;

        // The colours from the cover: the fixtures' folder has one, mostly
        // grey with a block of teal, and teal is what has to come out of it.
        // While paused, so that the track -- and its cover -- stays put.
        let plain = self.cx.update(|cx| Theme::global(cx).primary);
        self.check("the colours are the plain ones until asked for", |walk| {
            walk.cx.update(|cx| ThemeDriver::settled(cx)) == Some(None)
        });
        self.player.update(&mut self.cx, |player, _| player.set_setting_bool(theme::SETTING, true));
        self.until("the album art's colour is found and faded to", |walk| {
            matches!(walk.cx.update(|cx| ThemeDriver::settled(cx)), Some(Some(_)))
        })
        .await;
        self.check("the colour found is the cover's teal", |walk| {
            let Some(Some(seed)) = walk.cx.update(|cx| ThemeDriver::settled(cx)) else { return false };
            let found = palette::Oklab::from_srgb(seed);
            let teal = palette::Oklab::from_srgb(COVER_TEAL.map(|c| f32::from(c) / 255.0));
            (found.hue() - teal.hue()).abs() < 0.15
        });
        self.check("the accent took it, and what is written on it can be read", |walk| {
            walk.cx.update(|cx| {
                let theme = Theme::global(cx);
                let rgb = |colour: Hsla| {
                    let rgba = Rgba::from(colour);
                    [rgba.r, rgba.g, rgba.b]
                };
                theme.primary != plain
                    && palette::contrast(rgb(theme.primary), rgb(theme.primary_foreground))
                        >= theme::READABLE - 0.05
            })
        });
        self.hold("theme").await;
        self.player.update(&mut self.cx, |player, _| player.set_setting_bool(theme::SETTING, false));
        self.until("turning it off fades back to the plain colours", |walk| {
            walk.cx.update(|cx| {
                ThemeDriver::settled(cx) == Some(None) && Theme::global(cx).primary == plain
            })
        })
        .await;

        self.command(commands::ids().playback_stop);
        self.until("playback stops", |walk| {
            walk.player.read_with(&walk.cx, |player, _| !player.playing)
        })
        .await;

        // A second playlist, and back.
        self.command(commands::ids().file_new_playlist);
        self.until("New Playlist adds a tab", |walk| walk.tabs() == 2).await;
        self.check("the new playlist is the one shown, and empty", |walk| walk.rows() == 0);
        self.command(commands::ids().view_previous_playlist);
        self.until("Previous Playlist shows the first again", |walk| walk.rows() == count).await;
        self.hold("tabs").await;

        // Remove, and take it back.
        self.command(commands::ids().edit_select_all);
        self.settle().await;
        self.command(commands::ids().edit_remove);
        self.until("Remove empties the playlist", |walk| walk.rows() == 0).await;
        self.command(commands::ids().edit_undo);
        self.until("Undo puts the tracks back", |walk| walk.rows() == count).await;

        // The mini player takes the main window's place, and gives it back.
        // Last, because the main window that comes back is a new one.
        self.command(commands::ids().view_mini_player);
        self.until("Mini Player opens its window", |walk| {
            walk.cx.update(|cx| Shell::get(cx).read(cx).mini().is_some())
        })
        .await;
        self.check("the main window is closed while it is up", |walk| {
            walk.cx.update(|cx| Shell::get(cx).read(cx).main().is_none())
        });
        self.hold("mini").await;
        if let Some(mini) = self.cx.update(|cx| Shell::get(cx).read(cx).mini()) {
            let id = commands::ids().view_mini_player;
            mini.update(&mut self.cx, |_, window, cx| {
                window.dispatch_action(Box::new(Command(id)), cx);
            })
            .ok();
        }
        match main_window(&mut self.cx).await {
            Some((handle, view)) => {
                self.handle = handle;
                self.view = view;
                eprintln!("selftest: ok: leaving the mini player brings the main window back");
            }
            None => self.failures.push("the main window did not come back".into()),
        }
        self.check("the mini player is gone", |walk| {
            walk.cx.update(|cx| Shell::get(cx).read(cx).mini().is_none())
        });
        self.check("the playlist is as it was left", |walk| walk.rows() == count);
    }

    fn rows(&self) -> usize {
        self.player.read_with(&self.cx, |player, _| player.ffi().row_count())
    }

    fn tabs(&self) -> usize {
        self.player.read_with(&self.cx, |player, _| player.ffi().playlist_tabs().len())
    }

    fn selection(&self) -> Vec<u64> {
        self.view.read_with(&self.cx, |view, cx| view.selection(cx))
    }

    /// Sends a command the way a menu item does.
    async fn close_dialog(&mut self) {
        self.handle
            .update(&mut self.cx, |_, window, cx| {
                use gpui_kit::component::WindowExt as _;
                window.close_dialog(cx);
            })
            .ok();
        self.settle().await;
    }

    fn command(&mut self, id: i32) {
        let sent = self.handle.update(&mut self.cx, |_, window, cx| {
            window.dispatch_action(Box::new(Command(id)), cx);
        });
        if sent.is_err() {
            self.failures.push(format!("{}: the window is gone", ffi::command_label(id)));
        }
    }

    fn check(&mut self, what: &str, holds: impl Fn(&Self) -> bool) {
        if holds(self) {
            eprintln!("selftest: ok: {what}");
        } else {
            self.failures.push(what.to_owned());
        }
    }

    /// Waits for `holds`, and records a failure if it never does.
    async fn until(&mut self, what: &str, holds: impl Fn(&Self) -> bool) {
        let deadline = Instant::now() + Duration::from_secs(10);
        while !holds(self) {
            if Instant::now() >= deadline {
                self.failures.push(format!("{what}: not within ten seconds"));
                return;
            }
            self.sleep(Duration::from_millis(20)).await;
        }
        eprintln!("selftest: ok: {what}");
    }

    /// Long enough for a dispatched action and what it queued to be carried out.
    async fn settle(&mut self) {
        self.sleep(Duration::from_millis(100)).await;
    }

    async fn sleep(&self, duration: Duration) {
        self.cx.background_executor().timer(duration).await;
    }

    async fn hold(&mut self, step: &str) {
        if std::env::var("XPCOG_SELFTEST_HOLD").is_ok_and(|held| held == step) {
            eprintln!("selftest: holding at {step}");
            self.sleep(Duration::from_secs(4)).await;
        }
    }
}

/// `count` short WAV files in a fresh temporary directory: a tone each, of
/// different pitches and lengths, named so that their order is their number.
fn fixtures(count: usize) -> Vec<String> {
    let directory: PathBuf = std::env::temp_dir()
        .join("xpcog-gpui-selftest")
        .join(format!("music-{}", std::process::id()));
    std::fs::create_dir_all(&directory).expect("a temporary directory can be made");
    std::fs::write(directory.join("cover.png"), cover()).expect("a cover can be written");
    (1..=count)
        .map(|n| {
            let path = directory.join(format!("tone-{n}.wav"));
            std::fs::write(&path, wav(220.0 * n as f32, 2 + n as u32)).expect("a fixture can be written");
            path.to_string_lossy().into_owned()
        })
        .collect()
}

/// The colour the fixtures' cover is about.
const COVER_TEAL: [u8; 3] = [0, 150, 136];

/// A cover for the fixtures' folder: a grey sleeve with a teal block on it,
/// as a PNG. Most of it is grey on purpose -- the colour to be found is the
/// vivid one, not the common one.
fn cover() -> Vec<u8> {
    let picture = image::RgbaImage::from_fn(48, 48, |x, y| {
        let [r, g, b] = if (12..36).contains(&x) && (12..36).contains(&y) {
            COVER_TEAL
        } else {
            [96, 96, 98]
        };
        image::Rgba([r, g, b, 255])
    });
    let mut bytes = std::io::Cursor::new(Vec::new());
    picture.write_to(&mut bytes, image::ImageFormat::Png).expect("a PNG can be encoded");
    bytes.into_inner()
}

/// A mono 16-bit sine at 8 kHz: small, and every decoder's first format.
fn wav(frequency: f32, seconds: u32) -> Vec<u8> {
    const RATE: u32 = 8000;
    let frames = RATE * seconds;
    let data_bytes = frames * 2;
    let mut out = Vec::with_capacity(44 + data_bytes as usize);
    out.extend_from_slice(b"RIFF");
    out.extend_from_slice(&(36 + data_bytes).to_le_bytes());
    out.extend_from_slice(b"WAVEfmt ");
    out.extend_from_slice(&16u32.to_le_bytes());
    out.extend_from_slice(&1u16.to_le_bytes()); // PCM
    out.extend_from_slice(&1u16.to_le_bytes()); // mono
    out.extend_from_slice(&RATE.to_le_bytes());
    out.extend_from_slice(&(RATE * 2).to_le_bytes());
    out.extend_from_slice(&2u16.to_le_bytes());
    out.extend_from_slice(&16u16.to_le_bytes());
    out.extend_from_slice(b"data");
    out.extend_from_slice(&data_bytes.to_le_bytes());
    for frame in 0..frames {
        let phase = frame as f32 * frequency * std::f32::consts::TAU / RATE as f32;
        out.extend_from_slice(&((phase.sin() * 8000.0) as i16).to_le_bytes());
    }
    out
}
