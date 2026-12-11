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
use crate::tr::tr;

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

        // Where the panes are is written down for the next run, whole.
        self.check("the panes' arrangement is saved, and names every pane", |walk| {
            walk.view.read_with(&walk.cx, |view, cx| view.layout_is_whole(&view.layout_text(cx)))
        });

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
            if let Some(window) = self.view.read_with(&self.cx, |view, _| view.preferences_window()) {
                self.all_named(&format!("Preferences page {page}"), window).await;
            }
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

        // And again, after the window went by its own close button: the main
        // window is told nothing then, and has to notice on its own that what
        // it was holding is gone -- or Preferences opens once a run.
        self.command(commands::ids().file_preferences);
        self.until("File > Preferences opens a second time", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.preferences().is_some())
        })
        .await;
        if let Some(window) = self.view.read_with(&self.cx, |view, _| view.preferences_window()) {
            window.update(&mut self.cx, |_, window, _| window.remove_window()).ok();
        }
        self.settle().await;
        self.command(commands::ids().file_preferences);
        self.until("File > Preferences opens after its window was closed", |walk| {
            walk.view.read_with(&walk.cx, |view, _| view.preferences().is_some())
        })
        .await;
        self.view.update(&mut self.cx, |view, cx| view.close_preferences(cx));
        self.until("Preferences closes again", |walk| {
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
                let handle = self.handle;
                self.all_named("the tag editor", handle).await;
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

        self.accessibility().await;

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

        // Motion: on as it comes, off the moment the listener says so, and
        // nothing GPUI animates logs an error either way.
        let player = self.player.clone();
        self.check("the interface animates until told not to", |walk| {
            walk.cx.update(|cx| !cx.reduce_motion())
        });
        player.update(&mut self.cx, |player, _| {
            player.set_setting_bool(crate::motion::SETTING, false);
        });
        self.until("turning animations off stills the interface", |walk| {
            walk.cx.update(|cx| cx.reduce_motion())
        })
        .await;
        player.update(&mut self.cx, |player, _| {
            player.set_setting_bool(crate::motion::SETTING, true);
        });
        self.until("turning them on lets it move again", |walk| {
            walk.cx.update(|cx| !cx.reduce_motion())
        })
        .await;

        // The font: a family that is installed is what the interface is
        // written in, and an empty setting goes back to the one it had.
        let before = self.cx.update(|cx| gpui_kit::component::Theme::global(cx).font_family.clone());
        let family = self.cx.update(|cx| {
            crate::font::families(cx).into_iter().find(|family| *family != before.as_ref())
        });
        match family {
            Some(family) => {
                player.update(&mut self.cx, |player, _| {
                    player.set_setting(crate::font::SETTING, &family);
                });
                self.until("a chosen font is the one the interface is written in", |walk| {
                    walk.cx.update(|cx| {
                        gpui_kit::component::Theme::global(cx).font_family.as_ref() == family
                    })
                })
                .await;
                self.hold("font").await;
                player.update(&mut self.cx, |player, _| {
                    player.set_setting(crate::font::SETTING, "");
                });
                self.until("no choice goes back to the font it had", |walk| {
                    walk.cx.update(|cx| {
                        gpui_kit::component::Theme::global(cx).font_family == before
                    })
                })
                .await;
            }
            None => eprintln!("selftest: SKIPPED: no second font family is installed to choose"),
        }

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
        if let Some(mini) = self.cx.update(|cx| Shell::get(cx).read(cx).mini()) {
            self.all_named("the mini player", mini).await;
        }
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

    /// What a screen reader is told about the main window, while a track is
    /// paused in it.
    ///
    /// GPUI builds the accessibility tree only while an assistive technology
    /// is listening, so this needs one: on Linux, a session bus whose
    /// `org.a11y.Status.IsEnabled` is set (tests/gpui/with-accessibility.sh
    /// arranges that). Without one there is nothing to look at, and the step
    /// says so instead of passing.
    async fn accessibility(&mut self) {
        let handle = self.handle;
        let Some((nodes, tree)) = self.spoken(handle, true).await else {
            let message = "the accessibility tree was not built: no assistive technology is listening";
            if std::env::var_os("XPCOG_SELFTEST_ACCESSIBILITY").is_some() {
                self.failures.push(message.to_owned());
            } else {
                eprintln!("selftest: SKIPPED: {message}");
            }
            return;
        };
        if let Some(path) = std::env::var_os("XPCOG_SELFTEST_ACCESSIBILITY_DUMP") {
            std::fs::write(path, serde_json::to_string_pretty(&tree).unwrap_or_default()).ok();
        }

        let gone = !nodes.iter().any(|node| node.role == "Dialog");
        let headed: Vec<&str> = nodes
            .iter()
            .filter(|node| node.role == "ColumnHeader")
            .map(|node| node.label.as_str())
            .collect();
        let named = |role: &str, label: &str| {
            nodes.iter().find(|node| node.role == role && node.label == label)
        };
        let mut said = |what: &str, holds: bool| {
            if holds {
                eprintln!("selftest: ok: a screen reader is told {what}");
            } else {
                self.failures.push(format!("a screen reader is not told {what}"));
            }
        };

        for label in ["Previous", "Play", "Stop", "Next"] {
            let found = nodes.iter().any(|node| node.role == "Button" && node.label.contains(label))
                || (label == "Play" && nodes.iter().any(|n| n.role == "Button" && n.label.contains("Pause")));
            said(&format!("there is a {label} button"), found);
        }
        let position = named("Slider", &tr("Position"));
        said("the seek bar is a slider called Position", position.is_some());
        said(
            "where in the track it is, as a time and as a number",
            position.is_some_and(|node| node.value.contains(':') && node.number.is_some()),
        );
        said("the volume is a slider with a name", nodes.iter().any(|node| {
            node.role == "Slider" && node.label == tr("Volume") && node.number.is_some()
        }));
        said("the playlist is a table called Playlist", named("Table", &tr("Playlist")).is_some());
        said("nothing of a dialog that was closed", gone);
        said(&format!("a heading for all six columns ({headed:?})"), {
            headed.len() == 6 && headed.iter().all(|heading| !heading.is_empty())
        });
        said(
            "the equaliser's preamp as a preamp",
            nodes.iter().any(|node| node.role == "Slider" && node.label == tr("Preamp, decibels")),
        );
        said(
            "a cell's text",
            nodes.iter().any(|node| node.role == "Cell" && node.label.starts_with("tone-1")),
        );
        said(
            "its columns by their headings",
            ["Title", "Artist", "Album"].iter().all(|heading| {
                nodes.iter().any(|node| node.role == "ColumnHeader" && node.label == tr(heading))
            }),
        );
        let rows: Vec<&Spoken> =
            nodes.iter().filter(|node| node.role == "Row" && node.label.contains("tone-")).collect();
        // The table draws the rows that are on screen and no others, so how
        // many it has is the table's to say, not a count of the rows found.
        said("how many tracks the playlist has", {
            named("Table", &tr("Playlist")).is_some_and(|table| table.rows == Some(5))
        });
        said("each track on screen as a row named for it", {
            !rows.is_empty()
                && rows.len() == nodes.iter().filter(|n| n.role == "Row" && n.selected.is_some()).count()
        });
        said("which rows are selected", rows.iter().all(|row| row.selected == Some(true)));
        said(
            "the menu bar's menus by name",
            ["File", "View", "Playback"].iter().all(|menu| {
                nodes.iter().any(|node| node.label == tr(menu))
            }),
        );
        let meters: Vec<&Spoken> = nodes.iter().filter(|node| node.role == "Meter").collect();
        said(
            "each meter's channel and its level",
            !meters.is_empty() && meters.iter().all(|m| !m.label.is_empty() && m.number.is_some()),
        );
        // A control nobody named is a control a screen reader reads as
        // "button" and nothing else.
        let unnamed: Vec<&str> = nodes
            .iter()
            .filter(|node| {
                CONTROLS.contains(&node.role.as_str()) && node.label.is_empty() && !node.part_of_named
            })
            .map(|node| node.origin.as_str())
            .collect();
        said(
            &format!("a name for every control (unnamed: {unnamed:?})"),
            unnamed.is_empty(),
        );
    }

    /// What a window's accessibility tree holds, once it has drawn a frame
    /// with something in it -- and, with `settled`, one with no dialog in it:
    /// a dialog closed a moment ago is still leaving. `None` where no tree is
    /// being built.
    async fn spoken(
        &mut self,
        handle: AnyWindowHandle,
        settled: bool,
    ) -> Option<(Vec<Spoken>, serde_json::Value)> {
        let mut last = None;
        for _ in 0..40 {
            let tree = handle
                .update(&mut self.cx, |_, window, _| {
                    window.refresh();
                    window.is_a11y_active().then(|| window.debug_a11y_tree_json()).flatten()
                })
                .ok()
                .flatten()
                .and_then(|json| serde_json::from_str::<serde_json::Value>(&json).ok());
            if let Some(tree) = tree {
                let nodes = Spoken::all(&tree);
                let ready = nodes.len() > 3
                    && !(settled && nodes.iter().any(|node| node.role == "Dialog"));
                last = (nodes.len() > 3).then_some((nodes, tree));
                if ready {
                    break;
                }
            }
            self.sleep(Duration::from_millis(50)).await;
        }
        last
    }

    /// Fails for every control in a window that a screen reader would read as
    /// its kind and nothing else. Says nothing where no tree is being built;
    /// [`Walk::accessibility`] is the step that reports that.
    async fn all_named(&mut self, what: &str, handle: AnyWindowHandle) {
        let Some((nodes, tree)) = self.spoken(handle, false).await else { return };
        let unnamed: Vec<&str> = nodes
            .iter()
            .filter(|node| {
                CONTROLS.contains(&node.role.as_str()) && node.label.is_empty() && !node.part_of_named
            })
            .map(|node| node.origin.as_str())
            .collect();
        if unnamed.is_empty() {
            eprintln!("selftest: ok: every control in {what} has a name");
        } else {
            // The whole tree, for whoever has to find out which control it is.
            let dump = std::env::temp_dir()
                .join("xpcog-gpui-selftest")
                .join(format!("unnamed-{}.json", what.replace(' ', "-")));
            std::fs::write(&dump, serde_json::to_string_pretty(&tree).unwrap_or_default()).ok();
            self.failures.push(format!(
                "{what} has controls with no name: {unnamed:?} (the tree is in {})",
                dump.display()
            ));
        }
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

/// The roles a listener operates, and so the ones that have to have a name.
const CONTROLS: [&str; 9] = [
    "Button", "Slider", "CheckBox", "Switch", "TextInput", "ComboBox", "Tab", "MenuItem", "Link",
];

/// One node of the accessibility tree, as GPUI's dump has it.
struct Spoken {
    role: String,
    label: String,
    value: String,
    number: Option<f64>,
    selected: Option<bool>,
    /// For a table, how many rows it says it has.
    rows: Option<u64>,
    /// Where in the source the element is, for saying which one is wrong.
    origin: String,
    /// The typing part of a spin button that has a name: the component
    /// library builds a number field as a named spin button around a text
    /// field, and the name is read for the pair.
    part_of_named: bool,
}

impl Spoken {
    fn all(tree: &serde_json::Value) -> Vec<Self> {
        let Some(nodes) = tree["nodes"].as_object() else { return Vec::new() };
        let mut inside = std::collections::HashSet::new();
        for node in nodes.values() {
            if node["aria"]["role"] == "SpinButton"
                && node["aria"]["label"].as_str().is_some_and(|label| !label.is_empty())
            {
                for child in node["children"].as_array().into_iter().flatten() {
                    inside.insert(child.as_str().unwrap_or_default().to_owned());
                }
            }
        }
        nodes
            .iter()
            .map(|(id, node)| Self { part_of_named: inside.contains(id), ..Self::from(node) })
            .collect()
    }
}

impl From<&serde_json::Value> for Spoken {
    fn from(node: &serde_json::Value) -> Self {
        let aria = &node["aria"];
        let text = |value: &serde_json::Value| value.as_str().unwrap_or_default().to_owned();
        Self {
            role: text(&aria["role"]),
            label: text(&aria["label"]),
            value: text(&aria["value"]),
            number: aria["numeric_value"].as_f64(),
            selected: aria["selected"].as_bool(),
            rows: aria["row_count"].as_u64(),
            origin: format!("{} {}", text(&node["element_id"]), text(&node["source_location"])),
            part_of_named: false,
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
