//! The main window: menu bar, transport, playlist tabs, the playlist, status.
//!
//! Laid out as the GTK player's `window.blp` was, top to bottom. Everything a
//! menu item, a key or a button can do arrives here as one [`Command`], is
//! offered to the session first (`Player::invoke`), and only what needs a
//! window — a file chooser, a question, a pane — is carried out in this file.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

use gpui_kit::component::checkbox::Checkbox;
use gpui_kit::component::button::{Button, ButtonVariant, ButtonVariants as _};
use gpui_kit::component::input::{Input, InputEvent, InputState};
use gpui_kit::component::menu::{DropdownMenu as _, PopupMenu, PopupMenuItem};
use gpui_kit::component::progress::Progress;
use gpui_kit::component::dock::{
    DockArea, DockAreaState, DockLayout, DockPlacement, DockSkin, PanelHandle, register_panel,
};
use gpui_kit::component::slider::{Slider, SliderEvent, SliderState};
use gpui_kit::component::tab::{Tab, TabBar};
use gpui_kit::component::{
    ActiveTheme as _, Disableable as _, IconName, Selectable as _, Sizable as _, TitleBar, WindowExt as _, h_flex, v_flex,
};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyWindowHandle, App, AppContext as _, Bounds, Context, Entity, FocusHandle, Focusable, InteractiveElement as _,
    IntoElement, ParentElement as _, PathPromptOptions, Render, Role, SharedString,
    StatefulInteractiveElement as _, Styled as _, Subscription, Window, WindowBounds,
    WindowOptions, div, px, size,
};

use crate::assets::Glyph;
use crate::commands::{self, Command, Menu, SHORTCUTS, WINDOW_CONTEXT};
use crate::desktop::Shell;
use crate::dialogs::{self, AboutBox, OpenUrl};
use crate::events::{Effect, Event};
use crate::ffi::ffi::{self, CommandState, MenuEntry, PlaylistTab};
use crate::panes::equalizer::EqualizerPane;
use crate::panes::file_tree::{FileTreeEvent, FileTreePane};
use crate::panes::info::InfoPane;
use crate::preferences::{self, Page, Preferences};
use crate::sc55::{self, Sc55Panel};
use crate::signal_inspector::{self, SignalInspector};
use crate::tag_editor::TagEditorView;
use crate::visualizers::{self, Kind, Visual};
use crate::panes::lyrics::LyricsPane;
use crate::panes::speed::{SettingsRequested, SpeedPane};
use crate::panes::dock::{Content, Pane};
use crate::panes::SidePage;
use crate::player::Player;
use crate::playlist_table::{PlaylistTable, TableEvent};
use crate::seek_bar::{SeekBar, SeekEvent, WaveformStyle};
use crate::tr::{tr, trf, trnf};

/// Where the window's size is kept between runs: `width,height`.
pub const GEOMETRY_KEY: &str = "xpcog.gpui.window.geometry";
/// Which panes were open: their names, comma-separated.
const PANES_KEY: &str = "xpcog.gpui.window.panes";
/// Where each pane was dragged to, as the dock writes it.
const DOCK_KEY: &str = "xpcog.gpui.window.dock";
/// Of the saved layout. A layout written under another number is not read.
const DOCK_VERSION: usize = 1;
/// The folder the file tree browses. Shared with every frontend there has been.
const FILE_TREE_ROOT_KEY: &str = "xpcog.fileTree.root";

/// The tools the strip can hold, in the order it holds them, each with the
/// command that shows it.
fn tool_commands() -> [(&'static str, i32); 7] {
    let ids = commands::ids();
    [
        ("spectrum", ids.view_spectrum),
        ("scope", ids.view_oscilloscope),
        ("meter", ids.view_vu_meter),
        ("envelope", ids.view_envelope),
        ("equalizer", ids.view_equalizer),
        ("speed", ids.view_speed),
        ("sc55", ids.view_sc55_panel),
    ]
}

/// The painted tools, by the name the strip knows each by.
const VISUALS: [(&str, Kind); 4] = [
    ("spectrum", Kind::Spectrum),
    ("scope", Kind::Scope),
    ("meter", Kind::Meter),
    ("envelope", Kind::Envelope),
];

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
    info: Entity<InfoPane>,
    lyrics: Entity<LyricsPane>,
    equalizer: Entity<EqualizerPane>,
    speed: Entity<SpeedPane>,
    file_tree: Entity<FileTreePane>,
    file_tree_shown: bool,
    /// In `VISUALS`' order.
    visuals: Vec<Entity<Visual>>,
    sc55: Entity<Sc55Panel>,
    /// The Signal Inspector's window and view, while it is open.
    inspector: Option<(AnyWindowHandle, gpui_kit::WeakEntity<SignalInspector>)>,
    /// Preferences' window and view, while it is open.
    /// Weakly: the window owns the view, and a strong handle here would keep
    /// it alive after its window closed -- so its release, which is how this
    /// is cleared, would never come.
    preferences: Option<(AnyWindowHandle, gpui_kit::WeakEntity<Preferences>)>,
    tag_editor: Option<gpui_kit::WeakEntity<TagEditorView>>,
    about_box: Option<gpui_kit::WeakEntity<AboutBox>>,
    /// What the side pane shows, when it is open.
    side: Option<SidePage>,
    /// The tools shown, by name.
    tools: Vec<&'static str>,
    /// Where the panes are: around the playlist, and draggable from there.
    dock: Entity<DockArea>,
    /// Every pane the dock holds, shown or not, by name.
    panes: Vec<(&'static str, Entity<Pane>)>,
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
        let appearance = window.observe_window_appearance(|window, cx| {
            crate::theme::ThemeDriver::appearance_changed(window, cx);
        });
        let native = crate::desktop::native_window(window);
        player.update(cx, |player, _| player.ffi_mut().set_window(native));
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

        let info = cx.new(|_| InfoPane::new(player.clone()));
        let lyrics = cx.new(|_| LyricsPane::new(player.clone()));
        let equalizer = cx.new(|cx| EqualizerPane::new(player.clone(), window, cx));
        let speed = cx.new(|cx| SpeedPane::new(player.clone(), window, cx));

        let file_tree = {
            let (extensions, saved) = {
                let player = player.read(cx);
                (player.ffi().audio_extensions(), player.setting(FILE_TREE_ROOT_KEY))
            };
            cx.new(|cx| {
                let mut pane = FileTreePane::new(extensions, &saved, cx);
                // Never chosen, or gone since: the music folder, or failing
                // that the home folder, which at least exists.
                if pane.row_count() == 0 && saved.is_empty() {
                    let home = std::env::home_dir().unwrap_or_default();
                    let music = home.join("Music");
                    if !pane.set_root(&music.to_string_lossy(), cx) {
                        pane.set_root(&home.to_string_lossy(), cx);
                    }
                }
                pane
            })
        };

        let saved_panes = player.read(cx).setting(PANES_KEY);
        let was_open = |name: &str| saved_panes.split(',').any(|pane| pane == name);
        let side = if was_open("lyrics") {
            Some(SidePage::Lyrics)
        } else if was_open("info") {
            Some(SidePage::Info)
        } else {
            None
        };
        let tools: Vec<&'static str> =
            tool_commands().iter().map(|(name, _)| *name).filter(|name| was_open(name)).collect();

        let file_tree_shown = was_open("files");

        let visuals: Vec<Entity<Visual>> = VISUALS
            .iter()
            .map(|&(name, kind)| {
                let player = player.clone();
                let shown = tools.contains(&name);
                cx.new(|cx| {
                    let mut visual = Visual::new(player, kind);
                    visual.set_active(shown, cx);
                    visual
                })
            })
            .collect();

        // A layout saved by a build that had the panel, opened by one that
        // has not: the section is dropped rather than shown empty.
        let tools: Vec<&'static str> =
            tools.into_iter().filter(|name| *name != "sc55" || sc55::AVAILABLE).collect();
        let sc55 = {
            let player = player.clone();
            let shown = tools.contains(&"sc55");
            cx.new(|cx| {
                let mut panel = Sc55Panel::new(player);
                panel.set_active(shown, cx);
                panel
            })
        };

        let mut subscriptions = vec![
            appearance,
            cx.subscribe(&file_tree, |this, _, event: &FileTreeEvent, cx| match event {
                FileTreeEvent::Activated(paths) => {
                    this.player.update(cx, |player, _| player.ffi_mut().add_paths(paths, -1));
                }
                FileTreeEvent::RootChosen(root) => {
                    this.player.update(cx, |player, _| {
                        player.ffi_mut().set_state(FILE_TREE_ROOT_KEY, root);
                    });
                    // Choosing a folder is asking to see it.
                    this.file_tree_shown = true;
                    this.refresh_states(cx);
                    cx.notify();
                }
            }),
            cx.subscribe(&speed, |this, _, _: &SettingsRequested, cx| {
                this.show_preferences(Page::PitchTempo, cx);
            }),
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
        for visual in &visuals {
            subscriptions.push(cx.subscribe(
                visual,
                |this, _, _: &visualizers::SettingsRequested, cx| {
                    this.show_preferences(Page::Visualizers, cx);
                },
            ));
        }

        // The desktop's switch for less motion can be thrown while the player
        // runs; coming back to the window is when to ask again.
        cx.observe_window_activation(window, |_, window, cx| {
            if window.is_window_active() {
                crate::motion::refresh(cx);
            }
        })
        .detach();

        window.on_window_should_close(cx, {
            let this = cx.entity().downgrade();
            move |window, cx| {
                if let Some(this) = this.upgrade() {
                    this.update(cx, |this, cx| this.persist(window, cx));
                }
                let shell = Shell::get(cx);
                shell.update(cx, |shell, cx| shell.main_closed(cx));
                true
            }
        });

        // The panes, each wrapped for the dock. All of them, shown or not: a
        // hidden pane keeps its place.
        let main = cx.weak_entity();
        let ids = commands::ids();
        let mut panes: Vec<(&'static str, Entity<Pane>)> = Vec::new();
        {
            // The pane's own focus handle is made with it, unless it is given
            // one: the playlist's is its table's.
            let mut pane = |name: &'static str, title: String, content: Content, focus: Option<FocusHandle>, cx: &mut Context<Self>| {
                let main = main.clone();
                let pane = cx.new(|cx| {
                    let focus = focus.unwrap_or_else(|| cx.focus_handle());
                    Pane::new(name, title.into(), content, main, focus)
                });
                panes.push((name, pane));
            };
            let table_focus = table.focus_handle(cx);
            pane("playlist", tr("Playlist"), Content::Playlist, Some(table_focus), cx);
            pane(
                "files",
                ffi::command_label(ids.view_file_tree),
                Content::View(file_tree.clone().into()),
                None,
                cx,
            );
            pane("side", tr("Info and Lyrics"), Content::Side, None, cx);
            for (name, command) in tool_commands() {
                let view: gpui_kit::AnyView = match name {
                    "equalizer" => equalizer.clone().into(),
                    "speed" => speed.clone().into(),
                    "sc55" => sc55.clone().into(),
                    other => match VISUALS.iter().position(|(visual, _)| *visual == other) {
                        Some(ix) => visuals[ix].clone().into(),
                        None => continue,
                    },
                };
                pane(name, ffi::command_label(command), Content::View(view), None, cx);
            }
        }
        let (dock, skin) = DockSkin::dock_area("main", Some(DOCK_VERSION), window, cx);
        // The View menu opens and closes panes; the dock's own buttons for
        // collapsing a whole edge would be a second answer to the same thing.
        skin.set_toggle_button_visible(false, cx);
        skin.set_collapsed_tab_bar_visible(false, cx);
        let saved_layout = player.read(cx).setting(DOCK_KEY);
        // The dock draws a pane once and keeps the drawing until the pane says
        // it has changed. Two of them are drawn from this window's own state,
        // so they are told whenever the window is.
        subscriptions.push(cx.observe_self(|this, cx| {
            for name in ["playlist", "side"] {
                if let Some(pane) = this.pane(name).cloned() {
                    pane.update(cx, |_, cx| cx.notify());
                }
            }
        }));
        subscriptions.push(cx.subscribe(&dock, |_, _, _: &gpui_kit::component::dock::DockEvent, cx| {
            // A drag moved something: the rest of the window has to make room.
            cx.notify();
        }));

        let mut this = Self {
            tabs: player.read(cx).ffi().playlist_tabs(),
            player,
            focus: cx.focus_handle(),
            table,
            seek,
            volume,
            filter,
            info,
            lyrics,
            equalizer,
            speed,
            file_tree,
            file_tree_shown,
            visuals,
            sc55,
            inspector: None,
            preferences: None,
            tag_editor: None,
            about_box: None,
            side,
            tools,
            dock,
            panes,
            menus: commands::menus(),
            context_menu: Rc::new(ffi::playlist_menu_layout()),
            states: States::default(),
            scrub: None,
            setting_filter: false,
            _subscriptions: subscriptions,
        };
        this.arrange(&saved_layout, window, cx);
        this.refresh_states(cx);
        this.refresh_panels(cx);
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
        let mut states: HashMap<i32, CommandState> =
            states.into_iter().map(|state| (state.id, state)).collect();
        // What is open is this window's to know; the session cannot say.
        let ids = commands::ids();
        let mut check = |id: i32, checked: bool| {
            states.entry(id).or_insert(CommandState { id, enabled: true, checked: false }).checked =
                checked;
        };
        check(ids.view_file_tree, self.file_tree_shown);
        check(ids.view_signal_inspector, self.inspector.is_some());
        check(ids.view_info, self.side == Some(SidePage::Info));
        check(ids.view_lyrics, self.side == Some(SidePage::Lyrics));
        for (name, id) in tool_commands() {
            check(id, self.tools.contains(&name));
        }
        if !sc55::AVAILABLE {
            // No emulator in this build, so no panel to show.
            if let Some(state) = states.get_mut(&ids.view_sc55_panel) {
                state.enabled = false;
            }
        }
        *self.states.borrow_mut() = states;
        self.sync_panes(cx);
    }

    // --- the panes ---------------------------------------------------------------

    /// Shows `page` in the side pane, or closes the pane if that is what it
    /// is already showing: each of View → Info and View → Lyrics is a toggle.
    fn toggle_side(&mut self, page: SidePage, cx: &mut Context<Self>) {
        self.side = if self.side == Some(page) { None } else { Some(page) };
        self.refresh_panels(cx);
    }

    fn show_tool(&mut self, name: &'static str, show: bool, cx: &mut Context<Self>) {
        if let Some(ix) = VISUALS.iter().position(|(visual, _)| *visual == name) {
            // A painted tool follows the audio only while it is on screen.
            self.visuals[ix].update(cx, |visual, cx| visual.set_active(show, cx));
        }
        if name == "sc55" {
            // Shown is enough: the panel explains itself when nothing is
            // playing on a machine that has one.
            self.sc55.update(cx, |panel, cx| panel.set_active(show, cx));
        }
        self.tools.retain(|tool| *tool != name);
        if show {
            // Kept in the strip's own order, whatever order they were opened in.
            self.tools.push(name);
            let order = tool_commands();
            self.tools.sort_by_key(|tool| order.iter().position(|(name, _)| name == tool));
        }
    }

    pub fn side(&self) -> Option<SidePage> {
        self.side
    }

    pub fn info_fields(&self, cx: &App) -> usize {
        self.info.read(cx).field_count()
    }

    pub fn lyric_lines(&self, cx: &App) -> usize {
        self.lyrics.read(cx).line_count()
    }

    /// Points the file tree at `folder`; how many rows it then has.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn browse(&mut self, folder: &str, cx: &mut Context<Self>) -> usize {
        self.file_tree.update(cx, |pane, cx| {
            pane.set_root(folder, cx);
            pane.row_count()
        })
    }

    /// Whether the painted tool `name` has anything to show.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn visual_has_signal(&self, name: &str, cx: &App) -> bool {
        VISUALS
            .iter()
            .position(|(visual, _)| *visual == name)
            .is_some_and(|ix| self.visuals[ix].read(cx).has_signal())
    }

    pub fn file_tree_shown(&self) -> bool {
        self.file_tree_shown
    }

    pub fn tool_shown(&self, name: &str) -> bool {
        self.tools.contains(&name)
    }

    /// Has the open side pane describe the track it should: the playing one or
    /// the selected one, as the listener chose in Preferences.
    fn refresh_panels(&mut self, cx: &mut Context<Self>) {
        let Some(page) = self.side else { return };
        let selection = self.selection(cx);
        let (track, current) = {
            let player = self.player.read(cx).ffi();
            (player.panel_track(&selection), player.current_track())
        };
        match page {
            SidePage::Info => self.info.update(cx, |info, cx| info.show(track, cx)),
            SidePage::Lyrics => self.lyrics.update(cx, |lyrics, cx| {
                lyrics.show(track, track != 0 && track == current, cx);
            }),
        }
    }

    fn panes_text(&self) -> String {
        let mut open: Vec<&str> = self.tools.clone();
        if self.file_tree_shown {
            open.push("files");
        }
        match self.side {
            Some(SidePage::Info) => open.push("info"),
            Some(SidePage::Lyrics) => open.push("lyrics"),
            None => {}
        }
        open.join(",")
    }

    /// Writes what the next run restores: the window's size, the columns, the
    /// open panes, and the session's own state.
    pub fn persist(&mut self, window: &Window, cx: &mut Context<Self>) {
        let size = window.bounds().size;
        let geometry = format!("{:.0},{:.0}", f32::from(size.width), f32::from(size.height));
        let columns = self.table.read(cx).widths_text();
        let panes = self.panes_text();
        let layout = self.layout_text(cx);
        self.player.update(cx, |player, _| {
            player.ffi_mut().set_state(crate::playlist_table::WIDTHS_KEY, &columns);
            player.ffi_mut().set_state(GEOMETRY_KEY, &geometry);
            player.ffi_mut().set_state(PANES_KEY, &panes);
            player.ffi_mut().set_state(DOCK_KEY, &layout);
            player.ffi_mut().save();
        });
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
                self.refresh_panels(cx);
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
                if self.side == Some(SidePage::Lyrics) {
                    self.lyrics.update(cx, |lyrics, cx| lyrics.follow(seconds, cx));
                }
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
            Event::LyricsChanged => self.lyrics.update(cx, |lyrics, cx| lyrics.present(cx)),
            Event::ChaptersChanged(files) => self.follow_chapters(files.clone(), window, cx),
            Event::TracksUpdated | Event::PlaybackStateChanged { .. } => self.refresh_panels(cx),
            Event::EffectApplied { effect: Effect::RefreshPanels, .. } => self.refresh_panels(cx),
            Event::EffectApplied {
                effect: Effect::EqualizerCurve | Effect::GenreEqualizer,
                ..
            } => self.equalizer.update(cx, |pane, cx| pane.refresh(window, cx)),
            Event::EffectApplied { effect: Effect::RefreshSpeed, .. } => {
                self.speed.update(cx, |pane, cx| pane.refresh(window, cx));
            }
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
            TableEvent::SelectionChanged => self.refresh_panels(cx),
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
        } else if id == commands::ids().view_timed_lyrics {
            self.refresh_panels(cx);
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
            self.quit(cx);
        } else if id == ids.view_mini_player {
            cx.defer(|cx| {
                let shell = Shell::get(cx);
                shell.update(cx, |shell, cx| shell.set_mini(true, cx));
            });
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
        } else if id == ids.playlist_edit_tags {
            self.edit_tags(window, cx);
        } else if id == ids.file_preferences {
            self.show_preferences(Page::Playlist, cx);
        } else if id == ids.help_about {
            self.about(window, cx);
        } else if id == SHORTCUTS {
            self.shortcuts(window, cx);
        } else if id == ids.view_signal_inspector {
            self.toggle_inspector(cx);
        } else if id == ids.view_file_tree {
            self.file_tree_shown = !self.file_tree_shown;
            if self.file_tree_shown {
                self.file_tree.update(cx, |pane, cx| pane.reload(cx));
            }
        } else if id == ids.view_file_tree_root {
            self.file_tree.update(cx, |pane, cx| pane.prompt_for_root(cx));
        } else if id == ids.view_info {
            self.toggle_side(SidePage::Info, cx);
        } else if id == ids.view_lyrics {
            self.toggle_side(SidePage::Lyrics, cx);
        } else if id == ids.view_sc55_panel && !sc55::AVAILABLE {
            // Disabled in the menu; this is the key binding's way in.
        } else if let Some((name, _)) = tool_commands().into_iter().find(|(_, tool)| *tool == id) {
            let show = !self.tools.contains(&name);
            self.show_tool(name, show, cx);
        }
    }

    /// Deferred, because the shell saves this window's state on the way out
    /// and cannot reach it while it is the one being updated.
    fn quit(&mut self, cx: &mut Context<Self>) {
        cx.defer(|cx| {
            let shell = Shell::get(cx);
            shell.update(cx, |shell, cx| shell.quit(cx));
        });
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
        let player = self.player.clone();
        let view = cx.new(|cx| OpenUrl::new(player, window, cx));
        let input = view.read(cx).input().clone();
        window.open_dialog(cx, move |dialog, _, _| {
            dialog.title(tr("Open URL")).width(px(480.)).child(view.clone())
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
        let again = Rc::new(std::cell::Cell::new(false));
        window.open_alert_dialog(cx, move |alert, _, _| {
            let player = player.clone();
            let selection = selection.clone();
            let (ticked, again) = (again.clone(), again.clone());
            alert
                .title(trnf(
                    "Move %zu file to the trash?",
                    "Move %zu files to the trash?",
                    files,
                    &[&files],
                ))
                .description(
                    v_flex()
                        .gap_3()
                        .child(tr("The files are removed from the playlist and moved to the trash, where they can be restored."))
                        .child(Checkbox::new("trash-again").label(tr("Do not ask again")).on_click(
                            move |on: &bool, _, _| ticked.set(*on),
                        )),
                )
                .confirm()
                .ok_text(tr("Move to Trash"))
                .ok_variant(ButtonVariant::Danger)
                .cancel_text(tr("Cancel"))
                .on_ok(move |_, _, cx| {
                    player.update(cx, |player, _| {
                        if again.get() {
                            player.set_setting_bool("trashAskedConsent", true);
                        }
                        player.ffi_mut().trash_tracks(&selection);
                    });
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

    /// Opens the tag editor on the selection.
    fn edit_tags(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let selection = self.selection(cx);
        let editor = self.player.update(cx, |player, _| player.ffi_mut().tag_editor(&selection));
        if editor.is_null() {
            return;
        }
        let view = cx.new(|cx| TagEditorView::new(editor, window, cx));
        self.tag_editor = Some(view.downgrade());
        window.open_dialog(cx, move |dialog, _, _| {
            dialog.title(tr("Edit Tags")).width(px(560.)).child(view.clone())
        });
    }

    /// The tag editor, while its dialog is open.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn tag_editor(&self) -> Option<Entity<TagEditorView>> {
        self.tag_editor.as_ref().and_then(|view| view.upgrade())
    }

    /// Asks what to do about playlist rows for files whose chapters a save
    /// changed, unless the answer was given once and for all.
    fn follow_chapters(&mut self, files: Vec<String>, window: &mut Window, cx: &mut Context<Self>) {
        if files.is_empty() {
            return;
        }
        match self.player.read(cx).setting("tagEditorChapterRows").as_str() {
            "rebuild" => {
                self.player.update(cx, |player, _| player.ffi_mut().rebuild_chapter_rows(&files));
                return;
            }
            "keep" => return,
            _ => {}
        }
        let heading = self.player.read(cx).ffi().chapters_heading(&files);
        let again = Rc::new(std::cell::Cell::new(false));
        let player = self.player.clone();
        window.open_alert_dialog(cx, move |alert, _, _| {
            let ticked = again.clone();
            let (rebuild, keep) = (again.clone(), again.clone());
            let (rebuild_player, keep_player) = (player.clone(), player.clone());
            let files = files.clone();
            alert
                .title(heading.clone())
                .description(
                    v_flex()
                        .gap_3()
                        .child(tr("Rebuild their rows in the playlists to match? Rows for the old chapters are replaced with rows for the new ones."))
                        .child(Checkbox::new("chapters-again").label(tr("Do this every time")).on_click(
                            move |on: &bool, _, _| ticked.set(*on),
                        )),
                )
                .confirm()
                .ok_text(tr("Rebuild Rows"))
                .cancel_text(tr("Keep Rows"))
                .on_ok(move |_, _, cx| {
                    rebuild_player.update(cx, |player, _| {
                        if rebuild.get() {
                            player.set_setting("tagEditorChapterRows", "rebuild");
                        }
                        player.ffi_mut().rebuild_chapter_rows(&files);
                    });
                    true
                })
                .on_cancel(move |_, _, cx| {
                    if keep.get() {
                        keep_player.update(cx, |player, _| {
                            player.set_setting("tagEditorChapterRows", "keep");
                        });
                    }
                    true
                })
        });
    }

    /// Opens Preferences at `page`, or brings the open one forward and turns
    /// it there.
    fn show_preferences(&mut self, page: Page, cx: &mut Context<Self>) {
        if let Some((window, view)) = self.preferences.clone() {
            // Open only if both are still there. A window closed by its own
            // button is gone before the release that clears this is delivered.
            let shown = view.update(cx, |view, cx| view.show(page, cx)).is_ok()
                && window.update(cx, |_, window, _| window.activate_window()).is_ok();
            if shown {
                return;
            }
            self.preferences = None;
        }
        let player = self.player.clone();
        let options = WindowOptions {
            window_bounds: Some(WindowBounds::Windowed(Bounds::centered(
                None,
                preferences::default_size(),
                cx,
            ))),
            window_min_size: Some(size(px(360.), px(294.))),
            app_id: Some(ffi::desktop_id()),
            ..crate::desktop::window_chrome()
        };
        let has_tray = self.player.read(cx).ffi().has_tray();
        let opening = gpui_kit::open_window(options, cx, move |window, cx| {
            cx.new(|cx| Preferences::new(player, page, has_tray, window, cx))
        });
        cx.spawn(async move |this, cx| {
            let Ok((window, view)) = opening.await else { return };
            this.update(cx, |this, cx| {
                let main = cx.entity().downgrade();
                // Deferred: a window can go while this one is in the middle
                // of something -- closing it, or quitting -- and an entity
                // cannot be told anything while it is being told something.
                cx.observe_release(&view, move |_, _, cx| {
                    cx.defer(move |cx| {
                        main.update(cx, |this, _| this.preferences = None).ok();
                    });
                })
                .detach();
                this.preferences = Some((window, view.downgrade()));
            })
            .ok();
        })
        .detach();
    }

    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn preferences(&self) -> Option<Entity<Preferences>> {
        self.preferences.as_ref().and_then(|(_, view)| view.upgrade())
    }

    /// The window Preferences is in, if it is open.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn preferences_window(&self) -> Option<gpui_kit::AnyWindowHandle> {
        self.preferences.as_ref().map(|(window, _)| (*window).into())
    }

    /// Closes Preferences, if it is open.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn close_preferences(&mut self, cx: &mut Context<Self>) {
        if let Some((window, _)) = self.preferences.take() {
            window.update(cx, |_, window, _| window.remove_window()).ok();
        }
    }

    /// Opens the Signal Inspector, or closes it if it is open.
    fn toggle_inspector(&mut self, cx: &mut Context<Self>) {
        if let Some((window, _)) = self.inspector.take() {
            // Closed here only if it was still open; one that went by its own
            // button is opened again instead.
            if window.update(cx, |_, window, _| window.remove_window()).is_ok() {
                return;
            }
        }
        let player = self.player.clone();
        let options = WindowOptions {
            window_bounds: Some(WindowBounds::Windowed(Bounds::centered(
                None,
                signal_inspector::default_size(),
                cx,
            ))),
            window_min_size: Some(size(px(300.), px(240.))),
            app_id: Some(ffi::desktop_id()),
            ..crate::desktop::window_chrome()
        };
        let opening = gpui_kit::open_window(options, cx, move |_, cx| {
            cx.new(|cx| SignalInspector::new(player, cx))
        });
        cx.spawn(async move |this, cx| {
            let Ok((window, view)) = opening.await else { return };
            this.update(cx, |this, cx| {
                // However the window goes -- its own close button as much as
                // the menu -- the View menu's tick goes with it.
                let main = cx.entity().downgrade();
                signal_inspector::on_closed(&view, cx, move |cx| {
                    cx.defer(move |cx| {
                        main.update(cx, |this, cx| {
                            this.inspector = None;
                            this.refresh_states(cx);
                            cx.notify();
                        })
                        .ok();
                    });
                });
                this.inspector = Some((window, view.downgrade()));
                this.refresh_states(cx);
                cx.notify();
            })
            .ok();
        })
        .detach();
    }

    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn inspector(&self) -> Option<Entity<SignalInspector>> {
        self.inspector.as_ref().and_then(|(_, view)| view.upgrade())
    }

    fn about(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let about = dialogs::about(self.player.read(cx));
        let view = cx.new(|_| AboutBox::new(about));
        self.about_box = Some(view.downgrade());
        window.open_dialog(cx, move |dialog, _, _| {
            dialog.title(tr("About XPCog")).width(px(520.)).child(view.clone())
        });
    }

    /// The About box, while its dialog is open.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn about_box(&self) -> Option<Entity<AboutBox>> {
        self.about_box.as_ref().and_then(|view| view.upgrade())
    }

    fn shortcuts(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let menus = self.menus.clone();
        window.open_dialog(cx, move |dialog, _, _| {
            dialog.title(tr("Keyboard Shortcuts")).width(px(440.)).child(dialogs::shortcuts(&menus))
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
            .child(
                div()
                    .id("status-text")
                    .truncate()
                    .cursor_pointer()
                    .on_click(cx.listener(|this, _, window, cx| {
                        // The status line says what is playing and how; the
                        // inspector is the long form of the same answer.
                        if this.inspector.is_none() {
                            this.run(commands::ids().view_signal_inspector, window, cx);
                        }
                    }))
                    .child(status),
            )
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

impl MainWindow {
    /// The side pane's title: Info and Lyrics, as the two buttons that turn
    /// between them.
    pub fn side_title(&mut self, _: &mut Window, cx: &mut Context<Self>) -> gpui_kit::AnyElement {
        let ids = commands::ids();
        let page = self.side;
        let tab = |id: &'static str, command: i32, shown: SidePage, cx: &mut Context<Self>| {
            Button::new(id)
                .ghost()
                .xsmall()
                .label(ffi::command_label(command))
                .selected(page == Some(shown))
                .on_click(cx.listener(move |this, _, _, cx| {
                    if this.side != Some(shown) {
                        this.side = Some(shown);
                        this.refresh_panels(cx);
                        this.refresh_states(cx);
                        cx.notify();
                    }
                }))
        };
        h_flex()
            .id("side-tabs")
            .role(Role::TabList)
            .gap_0p5()
            .child(tab("side-info", ids.view_info, SidePage::Info, cx))
            .child(tab("side-lyrics", ids.view_lyrics, SidePage::Lyrics, cx))
            .into_any_element()
    }

    /// What the side pane shows under that title.
    pub fn side_body(&mut self, _: &mut Window, cx: &mut Context<Self>) -> gpui_kit::AnyElement {
        let Some(page) = self.side else {
            return div().into_any_element();
        };
        let theme = cx.theme();
        div()
            .id("side-pane")
            .size_full()
            .bg(theme.sidebar)
            .child(crate::motion::arriving(
                div().size_full().map(|this| match page {
                    SidePage::Info => this.child(self.info.clone()),
                    SidePage::Lyrics => this.child(self.lyrics.clone()),
                }),
                // Named for the page, so turning to the other one arrives too.
                match page {
                    SidePage::Info => "side-arrives-info",
                    SidePage::Lyrics => "side-arrives-lyrics",
                },
            ))
            .into_any_element()
    }

    /// The playlist's tabs and its table: the pane in the middle.
    pub fn playlist_pane(&mut self, _: &mut Window, cx: &mut Context<Self>) -> gpui_kit::AnyElement {
        let tab_bar = self.tab_bar(cx).into_any_element();
        let context_menu = self.context_menu.clone();
        let states = self.states.clone();
        let focus = self.focus.clone();
        v_flex()
            .size_full()
            .child(tab_bar)
            .child(gpui_kit::component::menu::ContextMenuExt::context_menu(
                div().id("playlist-area").flex_1().min_h_0().w_full().child(self.table.clone()),
                move |popup, _, _| {
                    fill_menu(popup.action_context(focus.clone()), &context_menu, &states)
                },
            ))
            .into_any_element()
    }

    /// A pane's own close button.
    pub fn close_pane(&mut self, name: &'static str, cx: &mut Context<Self>) {
        match name {
            "files" => self.file_tree_shown = false,
            "side" => self.side = None,
            tool => self.show_tool(tool, false, cx),
        }
        self.refresh_states(cx);
        cx.notify();
    }

    /// Where every pane is, as the next run reads it back. Empty if it cannot
    /// be written, and the next run then lays the panes out afresh.
    pub fn layout_text(&self, cx: &App) -> String {
        serde_json::to_string(&self.dock.read(cx).dump(cx)).unwrap_or_default()
    }

    /// Whether `text` is a layout this build would restore: the right version,
    /// readable, and naming every pane.
    #[cfg_attr(not(feature = "selftest"), allow(dead_code))]
    pub fn layout_is_whole(&self, text: &str) -> bool {
        serde_json::from_str::<DockAreaState>(text)
            .is_ok_and(|state| state.version == Some(DOCK_VERSION))
            && self.panes.iter().all(|(name, _)| text.contains(&format!("\"{name}\"")))
    }

    fn pane(&self, name: &str) -> Option<&Entity<Pane>> {
        self.panes.iter().find(|(pane, _)| *pane == name).map(|(_, pane)| pane)
    }

    /// Tells each pane whether it is shown. The dock asks the pane, and draws
    /// an edge with nothing shown in it as no edge at all.
    fn sync_panes(&mut self, cx: &mut Context<Self>) {
        for (name, pane) in &self.panes {
            let shown = match *name {
                "playlist" => true,
                "files" => self.file_tree_shown,
                "side" => self.side.is_some(),
                tool => self.tools.contains(&tool),
            };
            pane.update(cx, |pane, cx| pane.set_shown(shown, cx));
        }
        self.dock.update(cx, |_, cx| cx.notify());
    }

    /// The panes where they start, with nothing to drag: what is drawn while
    /// a screen reader is listening.
    ///
    /// The dock keeps each pane's drawing from one frame to the next, and GPUI
    /// leaves a pane it did not draw again out of that frame's accessibility
    /// tree -- so in the dock, the playlist would come and go from under a
    /// screen reader as other things on the window changed. Dragging a pane is
    /// a pointer's business; being told what is in one is not optional.
    fn plain_panes(&self, cx: &mut Context<Self>) -> gpui_kit::AnyElement {
        let theme = cx.theme();
        let border = theme.border;
        let muted = theme.muted_foreground;
        let headed = |name: &'static str, cx: &mut Context<Self>| -> Option<gpui_kit::AnyElement> {
            let pane = self.pane(name)?.clone();
            let label: SharedString = match name {
                "files" => ffi::command_label(commands::ids().view_file_tree).into(),
                "side" => tr("Info and Lyrics").into(),
                tool => tool_commands()
                    .into_iter()
                    .find(|(tool_name, _)| *tool_name == tool)
                    .map(|(_, command)| ffi::command_label(command))?
                    .into(),
            };
            Some(
                v_flex()
                    .size_full()
                    .child(
                        h_flex()
                            .px_2()
                            .pt_1()
                            .gap_1p5()
                            .text_xs()
                            .text_color(muted)
                            .child(div().flex_1().child(label.clone()))
                            .child(
                                Button::new(gpui_kit::ElementId::Name(format!("close-{name}").into()))
                                    .ghost()
                                    .xsmall()
                                    .icon(IconName::Close)
                                    .accessibility_label(trf("Close %s", &[&label]))
                                    .on_click(cx.listener(move |this, _, _, cx| {
                                        this.close_pane(name, cx);
                                    })),
                            ),
                    )
                    .child(div().flex_1().min_h_0().child(pane))
                    .into_any_element(),
            )
        };
        let files = self.file_tree_shown.then(|| headed("files", cx)).flatten();
        let side = self.side.is_some().then(|| headed("side", cx)).flatten();
        let tools: Vec<gpui_kit::AnyElement> =
            self.tools.clone().into_iter().filter_map(|name| headed(name, cx)).collect();
        let playlist = self.pane("playlist").cloned();
        h_flex()
            .size_full()
            .items_stretch()
            .when_some(files, |this, files| {
                this.child(div().w(px(240.)).flex_shrink_0().border_r_1().border_color(border).child(files))
            })
            .child(
                v_flex()
                    .flex_1()
                    .min_w_0()
                    .child(div().flex_1().min_h_0().children(playlist))
                    .when(!tools.is_empty(), |this| {
                        this.child(
                            h_flex()
                                .id("tools-strip")
                                .role(Role::Group)
                                .h(px(220.))
                                .flex_shrink_0()
                                .items_stretch()
                                .border_t_1()
                                .border_color(border)
                                .children(tools.into_iter().map(|tool| {
                                    div().flex_1().min_w_0().border_r_1().border_color(border).child(tool)
                                })),
                        )
                    }),
            )
            .when_some(side, |this, side| {
                this.child(div().w(px(320.)).flex_shrink_0().border_l_1().border_color(border).child(side))
            })
            .into_any_element()
    }

    /// Closes an edge with nothing shown in it and opens one with something:
    /// a closed edge takes no room, and an open one keeps its width even when
    /// every pane in it is hidden.
    fn fit_docks(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.dock.update(cx, |dock, cx| {
            for placement in [DockPlacement::Left, DockPlacement::Right, DockPlacement::Bottom] {
                if !dock.has_dock(placement) {
                    continue;
                }
                let wanted = !dock.is_empty(placement, cx);
                if dock.is_dock_open(placement) != wanted {
                    dock.toggle_dock(placement, window, cx);
                }
            }
        });
    }

    /// Puts the panes where the last run left them, or where they start: the
    /// files on the left, Info and Lyrics on the right, the tools side by side
    /// along the bottom.
    fn arrange(&mut self, saved: &str, window: &mut Window, cx: &mut Context<Self>) {
        // How a saved layout finds a pane again: by name, as the one already
        // made. The dock would otherwise build a second.
        for (name, pane) in &self.panes {
            let pane = pane.clone();
            register_panel(cx, name, move |_, _, _| std::sync::Arc::new(PanelHandle::new(pane.clone())));
        }
        let saved: Option<DockAreaState> = serde_json::from_str(saved).ok();
        let restored = saved.is_some_and(|state| {
            state.version == Some(DOCK_VERSION)
                && self.dock.update(cx, |dock, cx| dock.load(state, window, cx)).is_ok()
        });
        // Every pane has to be somewhere. A layout from a build without one
        // of them, or one that did not read at all, starts over: half a
        // layout is worse than the plain one.
        let complete = restored && {
            let dock = self.dock.read(cx);
            self.panes.iter().all(|(_, pane)| dock.panel(pane.entity_id().into()).is_some())
        };
        if complete {
            return;
        }
        let handle = |this: &Self, name: &str| -> Option<std::sync::Arc<dyn gpui_kit::component::dock::BasePanelView>> {
            this.pane(name).map(|pane| {
                std::sync::Arc::new(PanelHandle::new(pane.clone()))
                    as std::sync::Arc<dyn gpui_kit::component::dock::BasePanelView>
            })
        };
        let tabs = |this: &Self, name: &str, cx: &App| {
            handle(this, name).map(|pane| DockLayout::tabs().panel_view(pane, cx))
        };
        let (Some(center), Some(left), Some(right)) =
            (tabs(self, "playlist", cx), tabs(self, "files", cx), tabs(self, "side", cx))
        else {
            return;
        };
        let mut bottom = DockLayout::h_split();
        for (name, _) in tool_commands() {
            if let Some(tool) = tabs(self, name, cx) {
                bottom = bottom.child(tool, None);
            }
        }
        self.dock.update(cx, |dock, cx| {
            dock.set_center(center, window, cx);
            dock.set_dock(DockPlacement::Left, left, window, cx);
            dock.set_dock(DockPlacement::Right, right, window, cx);
            dock.set_dock(DockPlacement::Bottom, bottom, window, cx);
            dock.set_dock_size(DockPlacement::Left, px(240.), window, cx);
            dock.set_dock_size(DockPlacement::Right, px(320.), window, cx);
            dock.set_dock_size(DockPlacement::Bottom, px(220.), window, cx);
        });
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

impl Render for MainWindow {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        // Here because this is where there is a window to tell the dock about;
        // it does nothing unless a pane was shown or hidden since last time.
        self.fit_docks(window, cx);
        // See `plain_panes`.
        let spoken = window.is_a11y_active();
        let menu_bar = self.menu_bar().into_any_element();
        let transport = self.transport(cx).into_any_element();
        let status_bar = self.status_bar(cx).into_any_element();
        let theme = cx.theme();

        v_flex()
            .id("main-window")
            .key_context(WINDOW_CONTEXT)
            .track_focus(&self.focus)
            .on_action(cx.listener(Self::on_command))
            .size_full()
            .bg(theme.background)
            .text_color(theme.foreground)
            .child(
                TitleBar::new()
                    // The bar's own close button, on Linux, removes the window
                    // without asking it -- so nothing was saved and nobody was
                    // told, and the player neither quit nor went to the tray
                    // by choice. It is put through the same door as every
                    // other way of closing.
                    .on_close_window(cx.listener(|this, _, window, cx| {
                        this.persist(window, cx);
                        // Afterwards: quitting reaches back into this window,
                        // which cannot be done while it is the one talking.
                        cx.defer(|cx| {
                            let shell = Shell::get(cx);
                            shell.update(cx, |shell, cx| shell.main_closed(cx));
                        });
                        window.remove_window();
                    }))
                    // The player's name, where a title bar has one. The track
                    // is in the window's title, which is what a taskbar shows.
                    // One child, so the bar keeps the two together at its
                    // start instead of spreading them to its ends.
                    .child(
                        h_flex()
                            .gap_3()
                            .child(
                                div()
                                    .id("app-name")
                                    .text_sm()
                                    .font_weight(gpui_kit::FontWeight::SEMIBOLD)
                                    .child("XPCog"),
                            )
                            .child(menu_bar),
                    ),
            )
            .child(transport)
            .child(div().flex_1().min_h_0().w_full().map(|this| {
                if spoken {
                    this.child(self.plain_panes(cx))
                } else {
                    this.child(self.dock.clone())
                }
            }))
            .child(status_bar)
    }
}
