//! The main window: menu bar, transport, playlist tabs, the playlist, status.
//!
//! Laid out as the GTK player's `window.blp` was, top to bottom. Everything a
//! menu item, a key or a button can do arrives here as one [`Command`], is
//! offered to the session first (`Player::invoke`), and only what needs a
//! window — a file chooser, a question, a pane — is carried out in this file.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

use gpui_kit::component::button::{Button, ButtonVariant, ButtonVariants as _};
use gpui_kit::component::input::{Input, InputEvent, InputState};
use gpui_kit::component::menu::{DropdownMenu as _, PopupMenu, PopupMenuItem};
use gpui_kit::component::progress::Progress;
use gpui_kit::component::slider::{Slider, SliderEvent, SliderState};
use gpui_kit::component::tab::{Tab, TabBar};
use gpui_kit::component::{
    ActiveTheme as _, Disableable as _, IconName, Sizable as _, TitleBar, WindowExt as _, h_flex, v_flex,
};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    App, AppContext as _, Context, Entity, FocusHandle, Focusable, InteractiveElement as _,
    IntoElement, ParentElement as _, PathPromptOptions, Render, Role, SharedString,
    StatefulInteractiveElement as _, Styled as _, Subscription, Window, div, px,
};

use crate::assets::Glyph;
use crate::commands::{self, Command, Menu, WINDOW_CONTEXT};
use crate::events::{Effect, Event};
use crate::ffi::ffi::{self, CommandState, MenuEntry, PlaylistTab};
use crate::player::Player;
use crate::playlist_table::{PlaylistTable, TableEvent};
use crate::seek_bar::{SeekBar, SeekEvent, WaveformStyle};
use crate::tr::{tr, trf, trnf};

/// Where the window's size is kept between runs: `width,height`.
pub const GEOMETRY_KEY: &str = "xpcog.gpui.window.geometry";

/// Enabled and checked for every command, as last asked. Shared with the menus,
/// which are built when opened and must not reach back into the window to ask.
type States = Rc<RefCell<HashMap<i32, CommandState>>>;

pub struct MainWindow {
    player: Entity<Player>,
    focus: FocusHandle,
    table: Entity<PlaylistTable>,
    seek: Entity<SeekBar>,
    volume: Entity<SliderState>,
    filter: Entity<InputState>,
    menus: Vec<Menu>,
    context_menu: Rc<Vec<MenuEntry>>,
    states: States,
    tabs: Vec<PlaylistTab>,
    /// The time under the pointer while the seek bar is dragged.
    scrub: Option<f64>,
    /// Set while this window writes the filter box itself, so that the echo is
    /// not sent back to the session as if typed.
    setting_filter: bool,
    _subscriptions: Vec<Subscription>,
}

impl Focusable for MainWindow {
    fn focus_handle(&self, _: &App) -> FocusHandle {
        self.focus.clone()
    }
}

impl MainWindow {
    pub fn new(player: Entity<Player>, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let table = cx.new(|cx| PlaylistTable::new(player.clone(), cx));
        let seek = {
            let player = player.clone();
            cx.new(|cx| {
                let style = WaveformStyle::from_settings(player.read(cx));
                let waveform_mode = player.read(cx).setting_bool("waveformSeekBar");
                SeekBar::new(waveform_mode, style, cx)
            })
        };
        let gain = player.read(cx).volume;
        let volume = cx.new(|_| {
            SliderState::new().min(0.).max(100.).step(1.).default_value((gain * 100.0) as f32)
        });
        let filter = cx.new(|cx| InputState::new(window, cx).placeholder(tr("Filter")));

        let subscriptions = vec![
            cx.subscribe_in(&player, window, Self::on_player_event),
            cx.subscribe_in(&table, window, Self::on_table_event),
            cx.subscribe(&seek, Self::on_seek_event),
            cx.subscribe(&volume, |this, _, event: &SliderEvent, cx| {
                let (SliderEvent::Change(value) | SliderEvent::Release(value)) = event;
                let gain = f64::from(value.start()) / 100.0;
                this.player.update(cx, |player, cx| player.set_volume(gain, cx));
            }),
            cx.subscribe(&filter, |this, input, event: &InputEvent, cx| {
                if matches!(event, InputEvent::Change) && !this.setting_filter {
                    let text = input.read(cx).value();
                    this.player.update(cx, |player, _| player.ffi_mut().set_filter(&text));
                    cx.notify();
                }
            }),
        ];

        window.on_window_should_close(cx, {
            let player = player.clone();
            let table = table.clone();
            move |window, cx| {
                persist(&player, &table, window, cx);
                cx.quit();
                true
            }
        });

        let mut this = Self {
            tabs: player.read(cx).ffi().playlist_tabs(),
            player,
            focus: cx.focus_handle(),
            table,
            seek,
            volume,
            filter,
            menus: commands::menus(),
            context_menu: Rc::new(ffi::playlist_menu_layout()),
            states: States::default(),
            scrub: None,
            setting_filter: false,
            _subscriptions: subscriptions,
        };
        this.refresh_states(cx);
        this.sync_title(window, cx);
        window.focus(&this.table.focus_handle(cx), cx);
        this
    }

    pub fn selection(&self, cx: &App) -> Vec<u64> {
        self.table.read(cx).selected_tracks(cx)
    }

    fn refresh_states(&mut self, cx: &mut Context<Self>) {
        let selection = self.selection(cx);
        let states = self.player.update(cx, |player, _| player.ffi_mut().command_states(&selection));
        *self.states.borrow_mut() = states.into_iter().map(|state| (state.id, state)).collect();
    }

    fn sync_title(&self, window: &mut Window, cx: &App) {
        let display = &self.player.read(cx).now.display;
        let title = if display.is_empty() {
            "XPCog".to_owned()
        } else {
            format!("{display} — XPCog")
        };
        window.set_window_title(&title);
    }

    // --- what the session says ---------------------------------------------------

    fn on_player_event(
        &mut self,
        _: &Entity<Player>,
        event: &Event,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match event {
            Event::TrackChanged { .. } => {
                self.sync_title(window, cx);
                let (duration, shape) = {
                    let player = self.player.read(cx);
                    (player.duration, player.ffi().waveform())
                };
                self.seek.update(cx, |seek, cx| {
                    seek.set_duration(duration, cx);
                    seek.set_waveform(shape, cx);
                });
            }
            Event::PositionChanged { seconds, duration } => {
                let (seconds, duration) = (*seconds, *duration);
                self.seek.update(cx, |seek, cx| {
                    seek.set_duration(duration, cx);
                    seek.set_position(seconds, cx);
                });
            }
            Event::WaveformUpdated => {
                let shape = self.player.read(cx).ffi().waveform();
                self.seek.update(cx, |seek, cx| seek.set_waveform(shape, cx));
            }
            Event::VolumeChanged(gain) => {
                let value = (*gain * 100.0) as f32;
                self.volume.update(cx, |state, cx| state.set_value(value, window, cx));
            }
            Event::FilterChanged(text) => {
                self.setting_filter = true;
                let text = text.clone();
                self.filter.update(cx, |input, cx| input.set_value(text, window, cx));
                self.setting_filter = false;
            }
            Event::PlaylistsChanged => {
                self.tabs = self.player.read(cx).ffi().playlist_tabs();
                // Each playlist keeps its own filter; show the one now in view.
                let text = self.player.read(cx).ffi().filter();
                if self.filter.read(cx).value().as_ref() != text {
                    self.setting_filter = true;
                    self.filter.update(cx, |input, cx| input.set_value(text, window, cx));
                    self.setting_filter = false;
                }
            }
            Event::EffectApplied { effect: Effect::WaveformSeekBar, .. } => {
                let (on, style) = {
                    let player = self.player.read(cx);
                    (player.setting_bool("waveformSeekBar"), WaveformStyle::from_settings(player))
                };
                self.seek.update(cx, |seek, cx| {
                    seek.set_waveform_mode(on, cx);
                    seek.set_style(style, cx);
                });
            }
            Event::RaiseRequested => {
                window.activate_window();
                cx.activate(true);
            }
            Event::QuitRequested => self.quit(window, cx),
            _ => {}
        }
        self.refresh_states(cx);
        cx.notify();
    }

    fn on_table_event(
        &mut self,
        _: &Entity<PlaylistTable>,
        event: &TableEvent,
        _: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match event {
            TableEvent::Activated(track) => {
                let track = *track;
                self.player.update(cx, |player, _| player.ffi_mut().play_track(track));
            }
            TableEvent::SelectionChanged => {}
        }
        self.refresh_states(cx);
        cx.notify();
    }

    fn on_seek_event(&mut self, _: Entity<SeekBar>, event: &SeekEvent, cx: &mut Context<Self>) {
        match event {
            SeekEvent::Scrub(seconds) => self.scrub = Some(*seconds),
            SeekEvent::Seek(seconds) => {
                self.scrub = None;
                let seconds = *seconds;
                self.player.update(cx, |player, _| player.ffi_mut().seek(seconds));
            }
        }
        cx.notify();
    }

    // --- commands ----------------------------------------------------------------

    fn on_command(&mut self, command: &Command, window: &mut Window, cx: &mut Context<Self>) {
        self.run(command.0, window, cx);
    }

    pub fn run(&mut self, id: i32, window: &mut Window, cx: &mut Context<Self>) {
        if self.states.borrow().get(&id).is_some_and(|state| !state.enabled) {
            return;
        }
        let selection = self.selection(cx);
        let handled = self.player.update(cx, |player, _| player.invoke(id, &selection));
        if !handled {
            self.run_here(id, selection, window, cx);
        }
        self.refresh_states(cx);
        cx.notify();
    }

    /// The commands that need this window.
    fn run_here(&mut self, id: i32, selection: Vec<u64>, window: &mut Window, cx: &mut Context<Self>) {
        let ids = commands::ids();
        if id == ids.file_open {
            self.open_paths(false, cx);
        } else if id == ids.file_open_folder {
            self.open_paths(true, cx);
        } else if id == ids.file_open_url {
            self.open_url(window, cx);
        } else if id == ids.file_save_playlist {
            self.save_playlist(Vec::new(), cx);
        } else if id == ids.playlist_save_selection {
            self.save_playlist(selection, cx);
        } else if id == ids.file_quit {
            self.quit(window, cx);
        } else if id == ids.file_rename_playlist {
            self.rename_playlist(window, cx);
        } else if id == ids.file_delete_playlist {
            if let Some(tab) = self.tabs.iter().find(|tab| tab.shown).cloned() {
                self.delete_playlist(tab, window, cx);
            }
        } else if id == ids.edit_select_all {
            self.table.update(cx, |table, cx| table.select_all(cx));
        } else if id == ids.playlist_trash {
            self.trash(selection, window, cx);
        } else if id == ids.view_next_playlist || id == ids.view_previous_playlist {
            self.step_playlist(id == ids.view_next_playlist, cx);
        } else if id == ids.help_about {
            self.about(window, cx);
        }
    }

    fn quit(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        persist(&self.player, &self.table, window, cx);
        cx.quit();
    }

    fn open_paths(&mut self, folders: bool, cx: &mut Context<Self>) {
        let chosen = cx.prompt_for_paths(PathPromptOptions {
            files: !folders,
            directories: folders,
            multiple: true,
            prompt: None,
        });
        cx.spawn(async move |this, cx| {
            let Ok(Ok(Some(paths))) = chosen.await else { return };
            let paths: Vec<String> =
                paths.iter().map(|path| path.to_string_lossy().into_owned()).collect();
            this.update(cx, |this: &mut Self, cx| {
                this.player.update(cx, |player, _| player.ffi_mut().add_paths(&paths, -1));
            })
            .ok();
        })
        .detach();
    }

    fn save_playlist(&mut self, selection: Vec<u64>, cx: &mut Context<Self>) {
        let directory = std::env::home_dir().unwrap_or_default();
        let title = self.tabs.iter().find(|tab| tab.shown).map(|tab| tab.title.clone());
        let suggested = format!("{}.m3u8", title.unwrap_or_else(|| tr("Playlist")));
        let chosen = cx.prompt_for_new_path(&directory, Some(&suggested));
        cx.spawn(async move |this, cx| {
            let Ok(Ok(Some(path))) = chosen.await else { return };
            let path = path.to_string_lossy().into_owned();
            this.update(cx, |this: &mut Self, cx| {
                this.player.update(cx, |player, _| {
                    // A failure is reported on the status line by the session.
                    player.ffi_mut().save_playlist(&path, &selection);
                });
            })
            .ok();
        })
        .detach();
    }

    fn open_url(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let input =
            cx.new(|cx| InputState::new(window, cx).placeholder("https://example.com/stream"));
        let player = self.player.clone();
        let field = input.clone();
        window.open_alert_dialog(cx, move |dialog, _, _| {
            let player = player.clone();
            let value = field.clone();
            dialog
                .title(tr("Open URL"))
                .description(Input::new(&field).aria_label(tr("Address")))
                .confirm()
                .ok_text(tr("Open"))
                .cancel_text(tr("Cancel"))
                .on_ok(move |_, _, cx| {
                    let url = value.read(cx).value().trim().to_owned();
                    if url.is_empty() {
                        return false;
                    }
                    player.update(cx, |player, _| player.ffi_mut().add_urls(&[url], -1));
                    true
                })
        });
        window.focus(&input.focus_handle(cx), cx);
    }

    fn rename_playlist(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(tab) = self.tabs.iter().find(|tab| tab.shown).cloned() else { return };
        let input = cx.new(|cx| InputState::new(window, cx).default_value(tab.title.clone()));
        let player = self.player.clone();
        let field = input.clone();
        window.open_alert_dialog(cx, move |dialog, _, _| {
            let player = player.clone();
            let value = field.clone();
            dialog
                .title(tr("Rename Playlist"))
                .description(Input::new(&field).aria_label(tr("Name")))
                .confirm()
                .ok_text(tr("Rename"))
                .cancel_text(tr("Cancel"))
                .on_ok(move |_, _, cx| {
                    let name = value.read(cx).value().trim().to_owned();
                    if name.is_empty() {
                        return false;
                    }
                    player.update(cx, |player, _| player.ffi_mut().rename_playlist(tab.id, &name));
                    true
                })
        });
        window.focus(&input.focus_handle(cx), cx);
    }

    /// Deleting a playlist with tracks in it asks first; an empty one just goes.
    fn delete_playlist(&mut self, tab: PlaylistTab, window: &mut Window, cx: &mut Context<Self>) {
        let count = self.player.read(cx).ffi().playlist_track_count(tab.id);
        if count == 0 {
            self.player.update(cx, |player, _| player.ffi_mut().delete_playlist(tab.id));
            return;
        }
        let player = self.player.clone();
        window.open_alert_dialog(cx, move |alert, _, _| {
            let player = player.clone();
            let id = tab.id;
            alert
                .title(trf("Delete “%s”?", &[&tab.title]))
                .description(trnf(
                    "The playlist and its %zu track will be removed. The files stay where they are.",
                    "The playlist and its %zu tracks will be removed. The files stay where they are.",
                    count,
                    &[&count],
                ))
                .confirm()
                .ok_text(tr("Delete"))
                .ok_variant(ButtonVariant::Danger)
                .cancel_text(tr("Cancel"))
                .on_ok(move |_, _, cx| {
                    player.update(cx, |player, _| player.ffi_mut().delete_playlist(id));
                    true
                })
        });
    }

    fn trash(&mut self, selection: Vec<u64>, window: &mut Window, cx: &mut Context<Self>) {
        let files = self.player.read(cx).ffi().local_file_count(&selection);
        if files == 0 {
            return;
        }
        if self.player.read(cx).setting_bool("trashAskedConsent") {
            self.player.update(cx, |player, _| player.ffi_mut().trash_tracks(&selection));
            return;
        }
        let player = self.player.clone();
        window.open_alert_dialog(cx, move |alert, _, _| {
            let player = player.clone();
            let selection = selection.clone();
            alert
                .title(trnf(
                    "Move %zu file to the trash?",
                    "Move %zu files to the trash?",
                    files,
                    &[&files],
                ))
                .description(tr(
                    "The files are removed from the playlist and moved to the trash, where they can be restored.",
                ))
                .confirm()
                .ok_text(tr("Move to Trash"))
                .ok_variant(ButtonVariant::Danger)
                .cancel_text(tr("Cancel"))
                .on_ok(move |_, _, cx| {
                    player.update(cx, |player, _| player.ffi_mut().trash_tracks(&selection));
                    true
                })
        });
    }

    fn step_playlist(&mut self, forward: bool, cx: &mut Context<Self>) {
        let count = self.tabs.len();
        let Some(shown) = self.tabs.iter().position(|tab| tab.shown) else { return };
        if count < 2 {
            return;
        }
        let next = if forward { (shown + 1) % count } else { (shown + count - 1) % count };
        let id = self.tabs[next].id;
        self.player.update(cx, |player, _| player.ffi_mut().show_playlist(id));
    }

    fn about(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        window.open_alert_dialog(cx, |alert, _, _| {
            alert
                .title(ffi::version_banner())
                .description(tr("An audio player for Windows and Linux, ported from Cog."))
                .ok_text(tr("Close"))
        });
    }

    // --- drawing -----------------------------------------------------------------

    fn menu_bar(&self) -> impl IntoElement {
        let focus = self.focus.clone();
        h_flex().id("menu-bar").role(Role::MenuBar).gap_0p5().children(
            self.menus.iter().enumerate().map(|(ix, menu)| {
                let items = menu.items.clone();
                let states = self.states.clone();
                let focus = focus.clone();
                Button::new(("menu", ix))
                    .ghost()
                    .small()
                    .label(menu.label.clone())
                    .dropdown_menu(move |popup, _, _| {
                        fill_menu(popup.action_context(focus.clone()), &items, &states)
                    })
            }),
        )
    }

    fn transport_button(
        &self,
        id: &'static str,
        icon: impl Into<gpui_kit::component::Icon>,
        command: i32,
        cx: &mut Context<Self>,
    ) -> Button {
        let enabled = self.states.borrow().get(&command).is_none_or(|state| state.enabled);
        let label = ffi::command_label(command);
        Button::new(id)
            .ghost()
            .icon(icon.into())
            .accessibility_label(label.clone())
            .tooltip(label)
            .disabled(!enabled)
            .on_click(cx.listener(move |this, _, window, cx| this.run(command, window, cx)))
    }

    fn transport(&self, cx: &mut Context<Self>) -> impl IntoElement {
        let ids = commands::ids();
        let (playing, paused, position, duration) = {
            let player = self.player.read(cx);
            (player.playing, player.paused, player.position, player.duration)
        };
        let shown = self.scrub.unwrap_or(position);
        let clock: SharedString =
            format!("{} / {}", ffi::format_clock(shown), ffi::format_clock(duration)).into();
        let play_icon = if playing && !paused {
            Glyph::Pause
        } else {
            Glyph::Play
        };

        h_flex()
            .id("transport")
            .role(Role::Toolbar)
            .aria_label(tr("Playback"))
            .w_full()
            .px_2()
            .py_1()
            .gap_1()
            .child(self.transport_button(
                "previous",
                Glyph::SkipBack,
                ids.playback_previous,
                cx,
            ))
            .child(self.transport_button("play-pause", play_icon, ids.playback_play_pause, cx))
            .child(self.transport_button(
                "stop",
                Glyph::Square,
                ids.playback_stop,
                cx,
            ))
            .child(self.transport_button(
                "next",
                Glyph::SkipForward,
                ids.playback_next,
                cx,
            ))
            .child(self.seek.clone())
            .child(
                div()
                    .id("clock")
                    .role(Role::Label)
                    .aria_label(clock.clone())
                    .flex_shrink_0()
                    .text_sm()
                    .text_color(cx.theme().muted_foreground)
                    .child(clock),
            )
            .child(
                div().w(px(110.)).flex_shrink_0().child(
                    Slider::new(&self.volume).horizontal().accessibility_label(tr("Volume")),
                ),
            )
            .child(
                div().w(px(200.)).flex_shrink_0().child(
                    Input::new(&self.filter).small().cleanable(true).aria_label(tr("Filter")),
                ),
            )
    }

    fn tab_bar(&self, cx: &mut Context<Self>) -> impl IntoElement {
        let ids = commands::ids();
        let selected = self.tabs.iter().position(|tab| tab.shown).unwrap_or(0);
        let tabs: Vec<(i64, SharedString)> = self
            .tabs
            .iter()
            .map(|tab| {
                // The playlist that is playing says so, when it is not the one in view.
                let title = if tab.playing && !tab.shown {
                    format!("▶ {}", tab.title)
                } else {
                    tab.title.clone()
                };
                (tab.id, title.into())
            })
            .collect();
        let targets: Vec<i64> = tabs.iter().map(|(id, _)| *id).collect();
        let new_playlist = ids.file_new_playlist;

        TabBar::new("playlists")
            .selected_index(selected)
            .on_click(cx.listener(move |this, index: &usize, _, cx| {
                if let Some(&id) = targets.get(*index) {
                    this.player.update(cx, |player, _| player.ffi_mut().show_playlist(id));
                }
            }))
            .children(tabs.into_iter().map(|(_, title)| Tab::new().label(title)))
            .suffix(
                Button::new("new-playlist")
                    .ghost()
                    .small()
                    .icon(IconName::Plus)
                    .accessibility_label(ffi::command_label(new_playlist))
                    .tooltip(ffi::command_label(new_playlist))
                    .on_click(cx.listener(move |this, _, window, cx| {
                        this.run(new_playlist, window, cx);
                    })),
            )
    }

    fn status_bar(&self, cx: &mut Context<Self>) -> impl IntoElement {
        let (status, scan, now) = {
            let player = self.player.read(cx);
            let status = if player.status.is_empty() {
                player.ffi().status_summary()
            } else {
                player.status.clone()
            };
            (status, player.scan, player.now.display.clone())
        };
        let theme = cx.theme();
        h_flex()
            .id("status-bar")
            .role(Role::Status)
            .w_full()
            .h(px(26.))
            .flex_shrink_0()
            .px_2()
            .gap_2()
            .text_xs()
            .bg(theme.status_bar)
            .border_t_1()
            .border_color(theme.status_bar_border)
            .text_color(theme.muted_foreground)
            .child(div().truncate().child(status))
            .when_some(scan, |this, (done, total)| {
                let fraction = if total > 0 { done as f32 / total as f32 * 100. } else { 0. };
                this.child(
                    div().w(px(120.)).child(
                        Progress::new("scan-progress")
                            .value(fraction)
                            .loading(total <= 0)
                            .accessibility_label(tr("Reading files")),
                    ),
                )
                .child(
                    Button::new("scan-cancel")
                        .ghost()
                        .xsmall()
                        .label(tr("Cancel"))
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.player.update(cx, |player, _| player.ffi_mut().cancel_scans());
                        })),
                )
            })
            .child(div().flex_1())
            .child(div().truncate().child(now))
    }
}

/// Fills a popup from rows of the command table, with each row's state as it
/// stands now.
fn fill_menu(mut popup: PopupMenu, items: &[MenuEntry], states: &States) -> PopupMenu {
    let states = states.borrow();
    for entry in items {
        if entry.separator_before {
            popup = popup.separator();
        }
        let state = states.get(&entry.id);
        popup = popup.item(
            PopupMenuItem::new(entry.label.clone())
                .action(Box::new(Command(entry.id)))
                .checked(state.is_some_and(|state| state.checked))
                .disabled(state.is_some_and(|state| !state.enabled)),
        );
    }
    popup
}

/// Writes what the next run restores: the window's size, the columns, and the
/// session's own state.
fn persist(player: &Entity<Player>, table: &Entity<PlaylistTable>, window: &Window, cx: &mut App) {
    let size = window.bounds().size;
    let geometry = format!("{:.0},{:.0}", f32::from(size.width), f32::from(size.height));
    let columns = table.read(cx).widths_text();
    player.update(cx, |player, _| {
        player.ffi_mut().set_state(crate::playlist_table::WIDTHS_KEY, &columns);
        player.ffi_mut().set_state(GEOMETRY_KEY, &geometry);
        player.ffi_mut().save();
    });
}

impl Render for MainWindow {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let menu_bar = self.menu_bar().into_any_element();
        let transport = self.transport(cx).into_any_element();
        let tab_bar = self.tab_bar(cx).into_any_element();
        let status_bar = self.status_bar(cx).into_any_element();
        let context_menu = self.context_menu.clone();
        let states = self.states.clone();
        let focus = self.focus.clone();
        let theme = cx.theme();

        v_flex()
            .id("main-window")
            .key_context(WINDOW_CONTEXT)
            .track_focus(&self.focus)
            .on_action(cx.listener(Self::on_command))
            .size_full()
            .bg(theme.background)
            .text_color(theme.foreground)
            .child(TitleBar::new().child(menu_bar))
            .child(transport)
            .child(tab_bar)
            .child(
                gpui_kit::component::menu::ContextMenuExt::context_menu(
                    div().id("playlist-area").flex_1().min_h_0().w_full().child(self.table.clone()),
                    move |popup, _, _| {
                        fill_menu(popup.action_context(focus.clone()), &context_menu, &states)
                    },
                ),
            )
            .child(status_bar)
    }
}
