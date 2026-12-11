//! What crosses between Rust and C++, and nothing else.
//!
//! `bridge/Bridge.hpp` says what the C++ half is and why it is shaped the way it
//! is. This file is the same list from the other side, and the two are kept in
//! the same order so a change to one can be read against the other.

use crate::events::Sink;

#[cxx::bridge(namespace = "xpcog::bridge")]
pub mod ffi {
    /// One row of `uicore`'s menu tables (`Commands.hpp`'s `MenuItem`).
    #[derive(Clone, Debug)]
    struct MenuEntry {
        /// Which menu it is in, untranslated: the grouping key.
        menu: String,
        /// The same menu's name as the listener reads it.
        menu_label: String,
        id: i32,
        /// Translated, mnemonics stripped.
        label: String,
        /// As the table spells it: `Ctrl+O`, `Space`, or empty.
        accelerator: String,
        /// 0 normal, 1 check, 2 radio.
        kind: u8,
        separator_before: bool,
    }

    /// `uicore/src/Commands.hpp`'s `CommandId`, for the commands this side has to
    /// name: the ones it carries out itself, and the ones it puts on a button.
    /// Filled in by C++ from the enum, so the two cannot drift.
    #[derive(Clone, Copy, Debug)]
    struct CommandIds {
        file_open: i32,
        file_open_folder: i32,
        file_open_url: i32,
        file_save_playlist: i32,
        file_preferences: i32,
        file_quit: i32,
        file_new_playlist: i32,
        file_new_playlist_from_selection: i32,
        file_rename_playlist: i32,
        file_delete_playlist: i32,
        edit_undo: i32,
        edit_redo: i32,
        edit_select_all: i32,
        edit_remove: i32,
        edit_randomize: i32,
        edit_scroll_to_current: i32,
        playback_play_pause: i32,
        playback_stop: i32,
        playback_next: i32,
        playback_previous: i32,
        playback_enqueue: i32,
        view_file_tree: i32,
        view_file_tree_root: i32,
        view_spectrum: i32,
        view_oscilloscope: i32,
        view_waveform: i32,
        view_equalizer: i32,
        view_speed: i32,
        view_info: i32,
        view_lyrics: i32,
        view_timed_lyrics: i32,
        view_sc55_panel: i32,
        view_dock_panes: i32,
        view_mini_player: i32,
        view_vu_meter: i32,
        view_envelope: i32,
        view_signal_inspector: i32,
        view_next_playlist: i32,
        view_previous_playlist: i32,
        playlist_save_selection: i32,
        playlist_trash: i32,
        playlist_edit_tags: i32,
        help_about: i32,
    }

    #[derive(Clone, Copy, Debug)]
    struct CommandState {
        id: i32,
        enabled: bool,
        checked: bool,
    }

    #[derive(Clone, Debug)]
    struct PlaylistTab {
        id: i64,
        title: String,
        shown: bool,
        playing: bool,
    }

    /// The audible track, or all empty and `track == 0` for none.
    #[derive(Clone, Debug, Default)]
    struct NowPlaying {
        track: u64,
        title: String,
        artist: String,
        album: String,
        /// "Artist — Title", the way a title bar wants it.
        display: String,
    }

    /// `WaveformSummary`: a track's shape, as far as it has been analysed.
    #[derive(Clone, Debug, Default)]
    struct Waveform {
        bucket_count: u32,
        /// How many buckets, from the start, hold real values yet.
        analysed: u32,
        duration: f64,
        peak: Vec<u8>,
        rms: Vec<u8>,
    }

    /// One row of the Info pane: a translated label and what the track says.
    #[derive(Clone, Debug)]
    struct InfoField {
        label: String,
        value: String,
    }

    /// `LyricsText`, flattened.
    #[derive(Clone, Debug, Default)]
    struct Lyrics {
        heading: String,
        /// The words, a line per line, or the sentence saying why there are none.
        body: String,
        source: String,
        /// The track has timed lyrics, whether or not they are being followed.
        timeable: bool,
        /// When each line of `body` is sung, in seconds. Empty unless followed.
        times: Vec<f64>,
    }

    /// One slider of the equaliser.
    #[derive(Clone, Debug)]
    struct EqBand {
        caption: String,
        key: String,
    }

    /// The tray icon at one size: straight alpha, in the order the tray
    /// protocol wants it -- A, R, G, B a byte each.
    struct TrayPicture {
        width: i32,
        height: i32,
        argb: Vec<u8>,
    }

    /// One row of the About box's credits.
    #[derive(Clone, Debug)]
    struct Credit {
        /// The heading its table goes under, already translated.
        group: String,
        name: String,
        licence: String,
        purpose: String,
    }

    /// What the About box says.
    #[derive(Clone, Debug, Default)]
    struct About {
        version: String,
        comments: String,
        website: String,
        issues: String,
        copyright: String,
        /// Who Cog is by, a line each.
        ported_from: Vec<String>,
        /// Every decoder and the extensions it claims, as text to read or copy.
        formats: String,
        credits: Vec<Credit>,
    }

    /// One entry of a picker: what is stored, and what is shown for it.
    #[derive(Clone, Debug)]
    struct Choice {
        value: String,
        label: String,
    }

    /// A setting with no row of its own on a preferences page, for Advanced.
    #[derive(Clone, Debug)]
    struct SettingDesc {
        key: String,
        /// The setting's name in `settings.def`; the row's title.
        ident: String,
        /// `bool`, `int`, `double`, or anything else for text.
        kind: String,
        /// Internal state that lives in the same store: shown, not editable.
        internal: bool,
    }

    /// Where a scrobbling account stands, for its preferences page.
    #[derive(Clone, Debug, Default)]
    struct AccountState {
        /// The build has the service and the session made an account for it.
        present: bool,
        /// Built with HTTP, and the system password store is there to keep
        /// the token in.
        ready: bool,
        /// A connection attempt is running.
        working: bool,
        connected: bool,
        /// What to say about all that, already translated.
        text: String,
    }

    /// Where the remote control stands, for its preferences page.
    #[derive(Clone, Debug, Default)]
    struct RemoteState {
        /// The build has a server and the password store can keep a token.
        ready: bool,
        token: String,
        text: String,
    }

    /// What the spectrum shows this frame. Levels are 0..1 of the height.
    #[derive(Clone, Debug, Default)]
    struct SpectrumFrame {
        /// `SpectrumChannels`, in its order: mono, left, right, mirrored,
        /// stacked, overlaid.
        channels: i32,
        floor_db: f64,
        show_peaks: bool,
        bar_colour: String,
        peak_colour: String,
        bands: Vec<f32>,
        peaks: Vec<f32>,
        /// The right channel's, in the three stereo layouts; empty otherwise.
        right_bands: Vec<f32>,
        right_peaks: Vec<f32>,
    }

    /// What the oscilloscope shows this frame, already folded to one column
    /// per pixel: each trace is `low, high` pairs in -1..1.
    #[derive(Clone, Debug, Default)]
    struct ScopeFrame {
        /// `ScopeChannels`, in its order: mono, left, right, stacked, overlaid.
        channels: i32,
        /// How many samples the window holds; fewer than the columns means a
        /// line can be drawn through them, more means an envelope.
        frames: usize,
        colour: String,
        background: String,
        stroke: f64,
        fill: bool,
        frame_rate: i32,
        trace: Vec<f32>,
        /// The second trace of the stacked and overlaid layouts: the right channel.
        second: Vec<f32>,
    }

    /// One channel of the level meter, each level as 0..1 of the scale.
    #[derive(Clone, Copy, Debug, Default)]
    struct MeterChannel {
        peak: f32,
        rms: f32,
        hold: f32,
        /// The held peak is above the floor, so it is worth a mark.
        holding: bool,
        clipped: bool,
        /// The peak in dBFS, for whoever reads the meter rather than sees it.
        peak_db: f64,
    }

    #[derive(Clone, Copy, Debug, Default)]
    struct MeterFrame {
        left: MeterChannel,
        right: MeterChannel,
    }

    /// One stage of the signal path, as the Signal Inspector lists it.
    #[derive(Clone, Debug)]
    struct SignalStage {
        name: String,
        detail: String,
        /// 0 passing, 1 changing, 2 off.
        state: i32,
    }

    #[derive(Clone, Debug, Default)]
    struct SignalChain {
        active: bool,
        paused: bool,
        summary: String,
        live: Vec<String>,
        stages: Vec<SignalStage>,
    }

    extern "Rust" {
        type Sink;

        /// From any thread.
        fn post(self: &Sink, task: UniquePtr<Task>);

        // Everything below is called on the interface's thread.
        fn status(self: &Sink, text: &str);
        fn playlists_changed(self: &Sink);
        fn playlist_rebuilt(self: &Sink);
        fn playlist_row_changed(self: &Sink, row: usize);
        fn filter_changed(self: &Sink, text: &str);
        fn undo_changed(self: &Sink);
        fn scan_started(self: &Sink);
        fn scan_progress(self: &Sink, done: i32, total: i32);
        fn scan_finished(self: &Sink);
        fn track_changed(self: &Sink, now: NowPlaying, looping: bool);
        fn playback_state_changed(self: &Sink, playing: bool, paused: bool);
        fn position_changed(self: &Sink, seconds: f64, duration: f64);
        fn effect_applied(self: &Sink, effect: i32, key: &str);
        fn reveal_requested(self: &Sink, track: u64);
        fn raise_requested(self: &Sink);
        fn quit_requested(self: &Sink);
        fn volume_changed(self: &Sink, gain: f64);
        /// The tray was clicked, or its Show row chosen.
        fn show_requested(self: &Sink);
        /// A row of the tray's menu, by command.
        fn tray_command(self: &Sink, id: i32);
        fn waveform_updated(self: &Sink);
        fn tracks_updated(self: &Sink);
        fn chapters_changed(self: &Sink, files: Vec<String>);
        fn lyrics_changed(self: &Sink);
        /// A scrobbling account connected, failed to, or was forgotten.
        fn accounts_changed(self: &Sink);
    }

    unsafe extern "C++" {
        include!("Bridge.hpp");

        type Task;
        fn run(self: Pin<&mut Task>);

        /// The tag editor's model, for the tracks it was opened on: uicore's
        /// `TagEditorModel` and what saving it means. Made by
        /// `Player::tag_editor`, and to be dropped before the player is.
        type TagEditor;

        fn batch(self: &TagEditor) -> bool;
        /// The file being edited, or how many of them.
        fn heading(self: &TagEditor) -> String;
        fn field_count(self: &TagEditor) -> usize;
        fn field_label(self: &TagEditor, field: usize) -> String;
        fn field_value(self: &TagEditor, field: usize) -> String;
        fn set_field(self: Pin<&mut TagEditor>, field: usize, text: &str);
        /// What needs saying under a field: that the files disagree, that a
        /// value will be folded. Empty when nothing does.
        fn field_note(self: &TagEditor, field: usize) -> String;

        fn supports_free_rows(self: &TagEditor) -> bool;
        fn free_count(self: &TagEditor) -> usize;
        fn free_key(self: &TagEditor, row: usize) -> String;
        /// The row's values, joined with ", ".
        fn free_values(self: &TagEditor, row: usize) -> String;
        fn free_note(self: &TagEditor, row: usize) -> String;
        fn set_free_key(self: Pin<&mut TagEditor>, row: usize, key: &str);
        fn set_free_values(self: Pin<&mut TagEditor>, row: usize, values: &str);
        fn add_free_row(self: Pin<&mut TagEditor>);
        fn remove_free_row(self: Pin<&mut TagEditor>, row: usize);

        fn supports_art(self: &TagEditor) -> bool;
        fn art_status(self: &TagEditor) -> String;
        fn art_can_remove(self: &TagEditor) -> bool;
        fn art_can_keep(self: &TagEditor) -> bool;
        fn remove_art(self: Pin<&mut TagEditor>);
        fn keep_art(self: Pin<&mut TagEditor>);
        fn replace_art(self: Pin<&mut TagEditor>, bytes: &[u8]);

        fn supports_chapters(self: &TagEditor) -> bool;
        fn chapter_count(self: &TagEditor) -> usize;
        fn chapter_time(self: &TagEditor, row: usize) -> String;
        fn chapter_title(self: &TagEditor, row: usize) -> String;
        /// The row the editor was opened from, or -1.
        fn highlighted_chapter(self: &TagEditor) -> i32;
        /// Takes `text` if it reads as a time; either way answers with the
        /// time the row now has, spelled the editor's way.
        fn set_chapter_time(self: Pin<&mut TagEditor>, row: usize, text: &str) -> String;
        fn set_chapter_title(self: Pin<&mut TagEditor>, row: usize, title: &str);
        fn add_chapter(self: Pin<&mut TagEditor>);
        fn remove_chapter(self: Pin<&mut TagEditor>, row: usize);

        fn changed(self: &TagEditor) -> bool;
        /// Writes the tags to the files, through the session.
        fn save(self: Pin<&mut TagEditor>);

        type Player;
        fn make_player(sink: Box<Sink>, rehearsal: bool) -> UniquePtr<Player>;

        /// Attaches the desktop (media keys, the now-playing card, the tray) and
        /// puts the last session back. Once, on the interface thread.
        fn start(self: Pin<&mut Player>);
        /// Which native window is the player's main one now, for the taskbar
        /// button; 0 for none. An HWND on Windows, and unused elsewhere.
        fn set_window(self: Pin<&mut Player>, native_window: usize);
        fn tick(self: Pin<&mut Player>);
        fn pump(self: Pin<&mut Player>);
        fn save(self: Pin<&mut Player>);

        fn command_states(self: Pin<&mut Player>, selection: &[u64]) -> Vec<CommandState>;
        fn invoke(self: Pin<&mut Player>, id: i32, selection: &[u64]) -> bool;

        fn play_track(self: Pin<&mut Player>, id: u64);
        fn seek(self: Pin<&mut Player>, seconds: f64);
        fn set_volume(self: Pin<&mut Player>, gain: f64);
        fn volume(self: &Player) -> f64;
        fn playing(self: &Player) -> bool;
        fn paused(self: &Player) -> bool;
        fn position(self: &Player) -> f64;
        fn duration(self: &Player) -> f64;
        fn current_track(self: &Player) -> u64;
        fn now_playing(self: &Player) -> NowPlaying;
        fn waveform(self: &Player) -> Waveform;

        /// The track the Info and Lyrics panes describe: the playing one, or
        /// the first selected, as `panelFollowMode` has it. 0 for none.
        fn panel_track(self: &Player, selection: &[u64]) -> u64;
        fn info_fields(self: &Player, track: u64) -> Vec<InfoField>;
        /// The cover's encoded bytes, empty for none.
        fn artwork(self: &Player, track: u64) -> Vec<u8>;
        fn artwork_title(self: &Player, track: u64) -> String;
        /// Asks for `track`'s lyrics. What is known at once is ready when this
        /// returns; an answer from the network arrives as `lyrics_changed`.
        fn show_lyrics(self: Pin<&mut Player>, track: u64);
        fn lyrics(self: &Player) -> Lyrics;

        /// Advances the visualisers named in `which` (1 spectrum, 2 scope,
        /// 4 meter, 8 envelope, 16 the Signal Inspector's own meter) by `elapsed` seconds of audio. `playing` is
        /// whether there is audio to read; the meter falls back by itself
        /// when there is not.
        fn visuals_tick(self: Pin<&mut Player>, which: u32, elapsed: f64, playing: bool, width: i32);
        /// Forgets what the named visualisers were showing.
        fn visuals_reset(self: Pin<&mut Player>, which: u32);
        fn spectrum_frame(self: &Player) -> SpectrumFrame;
        fn scope_frame(self: Pin<&mut Player>, columns: usize) -> ScopeFrame;
        /// `inspector` picks the Signal Inspector's meter over the strip's:
        /// two views of one meter would each advance it.
        fn meter_frame(self: &Player, inspector: bool) -> MeterFrame;
        fn meter_clear_clip(self: Pin<&mut Player>, inspector: bool);
        /// The envelope's history: `low, high` pairs in -1..1, oldest first.
        fn envelope_frame(self: &Player) -> Vec<f32>;
        fn signal_chain(self: &Player) -> SignalChain;

        /// Renders the SC-55's front panel as it stood at the position now
        /// being heard, onto `background` (the emulator's photograph of the
        /// hardware), into `out` as BGRA rows of `sc55_width()` pixels.
        /// 2 a frame was rendered; 1 a panel is being produced but has no
        /// state for this moment yet; 0 nothing is playing on a machine
        /// with a panel; -1 this build has no emulator.
        fn sc55_render(self: Pin<&mut Player>, background: &[u8], out: &mut Vec<u8>) -> i32;

        /// The picker for the setting `key`, labels translated; empty when
        /// it is not a picker.
        fn setting_choices(key: &str) -> Vec<Choice>;
        /// The interface languages, "Follow the system" first under an
        /// empty code.
        fn languages() -> Vec<Choice>;
        fn advanced_settings() -> Vec<SettingDesc>;
        fn http_available() -> bool;

        fn sc55_width() -> u32;
        fn sc55_height() -> u32;

        fn eq_bands() -> Vec<EqBand>;
        fn eq_presets() -> Vec<String>;
        fn eq_set_band(self: Pin<&mut Player>, key: &str, db: f64);
        fn eq_select_preset(self: Pin<&mut Player>, index: i32);
        fn eq_flatten(self: Pin<&mut Player>);
        /// Writes `pitch` or `tempo`, and the other with it while they are locked.
        fn speed_set(self: Pin<&mut Player>, key: &str, ratio: f64);
        fn speed_slider_max() -> i32;
        fn speed_from_slider(position: i32) -> f64;
        fn slider_from_speed(ratio: f64) -> i32;

        fn row_count(self: &Player) -> usize;
        fn cell_text(self: &Player, row: usize, column: i32) -> String;
        fn track_at(self: &Player, row: usize) -> u64;
        fn row_for_track(self: &Player, id: u64) -> i64;
        fn row_flags(self: &Player, row: usize) -> u8;
        fn set_filter(self: Pin<&mut Player>, text: &str);
        fn filter(self: &Player) -> String;
        fn set_sort(self: Pin<&mut Player>, column: i32, ascending: bool);
        fn sort_column(self: &Player) -> i32;
        fn sort_ascending(self: &Player) -> bool;

        fn add_urls(self: Pin<&mut Player>, urls: &[String], at_row: i64);
        fn add_paths(self: Pin<&mut Player>, paths: &[String], at_row: i64);
        fn move_tracks(self: Pin<&mut Player>, ids: &[u64], anchor: u64);
        fn trash_tracks(self: Pin<&mut Player>, ids: &[u64]);
        fn local_file_count(self: &Player, ids: &[u64]) -> usize;

        fn playlist_tabs(self: &Player) -> Vec<PlaylistTab>;
        fn show_playlist(self: Pin<&mut Player>, id: i64);
        fn delete_playlist(self: Pin<&mut Player>, id: i64);
        fn rename_playlist(self: Pin<&mut Player>, id: i64, name: &str);
        fn move_playlist(self: Pin<&mut Player>, id: i64, position: usize);
        fn add_to_playlist(self: Pin<&mut Player>, ids: &[u64], target: i64);
        fn playlist_track_count(self: &Player, id: i64) -> usize;
        fn save_playlist(self: Pin<&mut Player>, path: &str, selection: &[u64]) -> bool;

        fn scanning(self: &Player) -> bool;
        fn cancel_scans(self: Pin<&mut Player>);
        fn last_status(self: &Player) -> String;
        fn status_summary(self: &Player) -> String;

        fn setting(self: &Player, key: &str) -> String;
        fn set_setting(self: Pin<&mut Player>, key: &str, value: &str);
        fn set_state(self: Pin<&mut Player>, key: &str, value: &str);

        /// Whether the desktop has a tray and the player is in it. False until
        /// `start`, and always in a rehearsal.
        fn has_tray(self: &Player) -> bool;
        fn set_tray_icon(self: Pin<&mut Player>, pictures: Vec<TrayPicture>);
        /// Whether closing the window should leave the player running.
        fn closes_to_tray(self: &Player) -> bool;
        /// Says, once ever, that the player is still running in the tray.
        fn announce_hidden(self: Pin<&mut Player>);
        fn remove_tray(self: Pin<&mut Player>);

        /// The desktop's accent colour as 0xRRGGBB, or -1 where it has none
        /// to give.
        fn accent_rgb(self: &Player) -> i32;
        /// Whether the desktop asks for less animation. A few calls on the
        /// session bus on Linux: not for every frame.
        fn prefers_reduced_motion(self: &Player) -> bool;

        fn about(self: &Player) -> About;
        /// The addresses Open URL has been given, oldest first.
        fn url_history(self: &Player) -> Vec<String>;
        /// Adds `text` to the playlist as an address and remembers it. Empty
        /// when it was taken; otherwise what is wrong with it, to show.
        fn open_typed_url(self: Pin<&mut Player>, text: &str) -> String;

        /// A tag editor over `tracks`; null when none of them can be edited.
        fn tag_editor(self: Pin<&mut Player>, tracks: &[u64]) -> UniquePtr<TagEditor>;
        /// Replaces the rows of `files` in every playlist with rows for the
        /// chapters the files have now.
        fn rebuild_chapter_rows(self: Pin<&mut Player>, files: &[String]);
        /// Whose chapters changed, for the question about their rows.
        fn chapters_heading(self: &Player, files: &[String]) -> String;

        /// Writes the settings out now, for the ones a restart must find.
        fn sync_settings(self: Pin<&mut Player>);

        // --- preferences ---------------------------------------------------------

        /// The output devices, "System default" first under an empty value,
        /// and a chosen one that is not connected last.
        fn output_devices(self: &Player) -> Vec<Choice>;
        fn set_output_device(self: Pin<&mut Player>, id: &str);
        fn listenbrainz_state(self: &Player) -> AccountState;
        fn listenbrainz_connect(self: Pin<&mut Player>, token: &str);
        fn listenbrainz_forget(self: Pin<&mut Player>);
        fn remote_state(self: &Player) -> RemoteState;
        fn remote_regenerate(self: Pin<&mut Player>);

        fn audio_extensions(self: &Player) -> Vec<String>;

        /// `co.losno.XPCog`: what the desktop file is named for.
        fn desktop_id() -> String;
        /// Claims being the one running player, before a `Player` is made.
        /// True when another process already is one and has been handed
        /// `arguments` -- absolute paths and URLs -- and this one should exit.
        fn hand_over(arguments: &[String]) -> bool;
        fn version_string() -> String;
        fn version_banner() -> String;
        fn tr(msgid: &str) -> String;
        fn trn(singular: &str, plural: &str, n: usize) -> String;
        fn command_ids() -> CommandIds;
        fn menu_layout() -> Vec<MenuEntry>;
        fn playlist_menu_layout() -> Vec<MenuEntry>;
        fn command_label(id: i32) -> String;
        fn column_heading(column: i32) -> String;
        fn format_clock(seconds: f64) -> String;
        fn tick_interval_ms() -> u32;
    }
}

// A Task is a boxed C++ callable that the session hands over precisely so that
// it can be run on another thread; that is the whole of what it is for.
unsafe impl Send for ffi::Task {}
