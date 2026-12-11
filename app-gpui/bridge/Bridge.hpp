// The seam between the player's interface, which is Rust, and everything it is
// an interface *to*, which is not.
//
// The GTK and WinUI players each held an app::Session and called it directly:
// they were C++, and a window could subscribe to a Signal and read a
// PlaylistEntry out of the pointer it was handed. The GPUI player cannot. What
// crosses here has to be something cxx can carry -- numbers, strings, flat
// structs and opaque handles -- so this is the session with its types pressed
// flat, and with two things the windows used to do themselves moved in beside
// it because they never needed a widget:
//
//  - **The command switch.** MainWindow::onCommand was eighty cases, and all but
//    a dozen were one line into the session. Those live in Player::invoke now,
//    which answers whether it dealt with the command; the dozen that open a
//    dialog or show a pane are the interface's and it gets them back.
//  - **What is enabled.** refreshActionState read the playlist, the undo stack
//    and the selection; so does Player::commandStates.
//
// Nothing in this directory names a toolkit, and cmake/CheckNoToolkit.cmake
// holds it to that. It is the application layer's last C++ file, not the
// interface's first.
//
// **Threads.** Every method is called on the interface's thread. Every event is
// published on it too, by way of Sink -- which queues, so a handler on the Rust
// side runs after the session has finished what it was doing, never inside it.
// Sink::post is the one entry that any thread may use; it is what the session's
// Dispatcher becomes.

#pragma once

#include "rust/cxx.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace xpcog::bridge {

// Declared by the generated header; named here so this one can be included
// first, which is the order cxx's own output includes it in.
struct Sink;
struct MenuEntry;
struct CommandIds;
struct CommandState;
struct PlaylistTab;
struct NowPlaying;
struct Waveform;
struct InfoField;
struct Lyrics;
struct EqBand;
struct About;
struct TrayPicture;
struct Choice;
struct SettingDesc;
struct AccountState;
struct RemoteState;
struct SpectrumFrame;
struct ScopeFrame;
struct MeterFrame;
struct SignalChain;

/// A callable on its way to the interface's thread. The session's Dispatcher
/// hands these to Sink::post, and the Rust side runs each exactly once.
class Task {
public:
    explicit Task(std::function<void()> work) : work_(std::move(work)) {}

    void run();

private:
    std::function<void()> work_;
};

/// The tag editor's model and the tracks it was opened on. See src/ffi.rs for
/// what each member is for; the definition is in Bridge.cpp, where
/// TagEditorModel is known.
class TagEditor {
public:
    struct Impl;
    explicit TagEditor(std::unique_ptr<Impl> impl);
    ~TagEditor();
    TagEditor(const TagEditor&)            = delete;
    TagEditor& operator=(const TagEditor&) = delete;

    [[nodiscard]] bool         batch() const;
    [[nodiscard]] rust::String heading() const;
    [[nodiscard]] std::size_t  field_count() const;
    [[nodiscard]] rust::String field_label(std::size_t field) const;
    [[nodiscard]] rust::String field_value(std::size_t field) const;
    void                       set_field(std::size_t field, rust::Str text);
    [[nodiscard]] rust::String field_note(std::size_t field) const;

    [[nodiscard]] bool         supports_free_rows() const;
    [[nodiscard]] std::size_t  free_count() const;
    [[nodiscard]] rust::String free_key(std::size_t row) const;
    [[nodiscard]] rust::String free_values(std::size_t row) const;
    [[nodiscard]] rust::String free_note(std::size_t row) const;
    void                       set_free_key(std::size_t row, rust::Str key);
    void                       set_free_values(std::size_t row, rust::Str values);
    void                       add_free_row();
    void                       remove_free_row(std::size_t row);

    [[nodiscard]] bool         supports_art() const;
    [[nodiscard]] rust::String art_status() const;
    [[nodiscard]] bool         art_can_remove() const;
    [[nodiscard]] bool         art_can_keep() const;
    void                       remove_art();
    void                       keep_art();
    void                       replace_art(rust::Slice<const std::uint8_t> bytes);

    [[nodiscard]] bool         supports_chapters() const;
    [[nodiscard]] std::size_t  chapter_count() const;
    [[nodiscard]] rust::String chapter_time(std::size_t row) const;
    [[nodiscard]] rust::String chapter_title(std::size_t row) const;
    [[nodiscard]] std::int32_t highlighted_chapter() const;
    [[nodiscard]] rust::String set_chapter_time(std::size_t row, rust::Str text);
    void                       set_chapter_title(std::size_t row, rust::Str title);
    void                       add_chapter();
    void                       remove_chapter(std::size_t row);

    [[nodiscard]] bool changed() const;
    void               save();

private:
    std::unique_ptr<Impl> impl_;
};

class Player {
public:
    Player(rust::Box<Sink> sink, bool rehearsal);
    ~Player();

    Player(const Player&)            = delete;
    Player& operator=(const Player&) = delete;

    // --- lifecycle -----------------------------------------------------------

    /// Session::attachDesktop and Session::start, in that order. `nativeWindow`
    /// is the HWND on Windows and zero elsewhere.
    void start();
    void set_window(std::size_t nativeWindow);
    void tick();
    /// platform::pumpEvents; see that header for why a frontend calls it.
    void pump();
    void save();

    // --- commands ------------------------------------------------------------

    /// Enabled and checked, for every command, given what is selected. Checked
    /// is filled in for the commands whose state is a setting; the ones whose
    /// state is a pane being on screen are the interface's to overwrite.
    [[nodiscard]] rust::Vec<CommandState> command_states(rust::Slice<const std::uint64_t> selection);

    /// Carries out `id` if it needs nothing drawn, and says whether it did.
    bool invoke(std::int32_t id, rust::Slice<const std::uint64_t> selection);

    // --- playback ------------------------------------------------------------

    void               play_track(std::uint64_t id);
    void               seek(double seconds);
    void               set_volume(double gain);
    [[nodiscard]] double volume() const;
    [[nodiscard]] bool   playing() const;
    [[nodiscard]] bool   paused() const;
    [[nodiscard]] double position() const;
    [[nodiscard]] double duration() const;
    [[nodiscard]] std::uint64_t current_track() const;
    [[nodiscard]] NowPlaying    now_playing() const;
    /// The audible track's waveform as last published, or an empty one.
    [[nodiscard]] Waveform      waveform() const;

    // --- the panes ---------------------------------------------------------
    [[nodiscard]] std::uint64_t panel_track(rust::Slice<const std::uint64_t> selection) const;
    [[nodiscard]] rust::Vec<InfoField> info_fields(std::uint64_t track) const;
    [[nodiscard]] rust::Vec<std::uint8_t> artwork(std::uint64_t track) const;
    [[nodiscard]] rust::String artwork_title(std::uint64_t track) const;
    void show_lyrics(std::uint64_t track);
    [[nodiscard]] Lyrics lyrics() const;
    void eq_set_band(rust::Str key, double db);
    void eq_select_preset(std::int32_t index);
    void eq_flatten();
    void speed_set(rust::Str key, double ratio);

    // --- presence ----------------------------------------------------------
    [[nodiscard]] std::int32_t accent_rgb() const;
    [[nodiscard]] bool         prefers_reduced_motion() const;
    [[nodiscard]] bool has_tray() const;
    void               set_tray_icon(rust::Vec<TrayPicture> pictures);
    [[nodiscard]] bool closes_to_tray() const;
    void               announce_hidden();
    void               remove_tray();

    // --- dialogs -----------------------------------------------------------
    [[nodiscard]] About                   about() const;
    [[nodiscard]] rust::Vec<rust::String> url_history() const;
    [[nodiscard]] rust::String            open_typed_url(rust::Str text);

    // --- tags --------------------------------------------------------------
    [[nodiscard]] std::unique_ptr<TagEditor> tag_editor(rust::Slice<const std::uint64_t> tracks);
    void rebuild_chapter_rows(rust::Slice<const rust::String> files);
    [[nodiscard]] rust::String chapters_heading(rust::Slice<const rust::String> files) const;

    // --- preferences -------------------------------------------------------
    void sync_settings();
    [[nodiscard]] rust::Vec<Choice> output_devices() const;
    void                            set_output_device(rust::Str id);
    [[nodiscard]] AccountState      listenbrainz_state() const;
    void                            listenbrainz_connect(rust::Str token);
    void                            listenbrainz_forget();
    [[nodiscard]] RemoteState       remote_state() const;
    void                            remote_regenerate();

    // --- the visualisers ---------------------------------------------------
    void visuals_tick(std::uint32_t which, double elapsed, bool playing, std::int32_t width);
    void visuals_reset(std::uint32_t which);
    [[nodiscard]] SpectrumFrame spectrum_frame() const;
    [[nodiscard]] ScopeFrame    scope_frame(std::size_t columns);
    [[nodiscard]] MeterFrame    meter_frame(bool inspector) const;
    void                        meter_clear_clip(bool inspector);
    [[nodiscard]] rust::Vec<float> envelope_frame() const;
    [[nodiscard]] SignalChain   signal_chain() const;
    [[nodiscard]] std::int32_t  sc55_render(rust::Slice<const std::uint8_t> background,
                                            rust::Vec<std::uint8_t>&        out);

    // --- the playlist on screen ----------------------------------------------

    [[nodiscard]] std::size_t   row_count() const;
    [[nodiscard]] rust::String  cell_text(std::size_t row, std::int32_t column) const;
    [[nodiscard]] std::uint64_t track_at(std::size_t row) const;
    /// The row `id` is on, or -1 when the filter hides it or it is elsewhere.
    [[nodiscard]] std::int64_t  row_for_track(std::uint64_t id) const;
    /// Bit 0 playing, bit 1 queued, bit 2 stop-after, bit 3 failed to open.
    [[nodiscard]] std::uint8_t  row_flags(std::size_t row) const;
    void                        set_filter(rust::Str text);
    [[nodiscard]] rust::String  filter() const;
    /// `column` is PlaylistView::Column; Count clears the sort.
    void                        set_sort(std::int32_t column, bool ascending);
    [[nodiscard]] std::int32_t  sort_column() const;
    [[nodiscard]] bool          sort_ascending() const;

    void add_urls(rust::Slice<const rust::String> urls, std::int64_t atRow);
    /// Paths as the operating system gave them, not URLs: a dropped file.
    void add_paths(rust::Slice<const rust::String> paths, std::int64_t atRow);
    void move_tracks(rust::Slice<const std::uint64_t> ids, std::uint64_t anchor);
    void trash_tracks(rust::Slice<const std::uint64_t> ids);
    /// How many of `ids` are local files, which is how many a trash would move.
    [[nodiscard]] std::size_t   local_file_count(rust::Slice<const std::uint64_t> ids) const;

    // --- the set of playlists ------------------------------------------------

    [[nodiscard]] rust::Vec<PlaylistTab> playlist_tabs() const;
    void                       show_playlist(std::int64_t id);
    void                       delete_playlist(std::int64_t id);
    void                       rename_playlist(std::int64_t id, rust::Str name);
    void                       move_playlist(std::int64_t id, std::size_t position);
    void add_to_playlist(rust::Slice<const std::uint64_t> ids, std::int64_t target);
    [[nodiscard]] std::size_t  playlist_track_count(std::int64_t id) const;
    bool save_playlist(rust::Str path, rust::Slice<const std::uint64_t> selection);

    // --- scans and the status line -------------------------------------------

    [[nodiscard]] bool         scanning() const;
    void                       cancel_scans();
    [[nodiscard]] rust::String last_status() const;
    [[nodiscard]] rust::String status_summary() const;

    // --- settings ------------------------------------------------------------

    /// A setting as the store holds it: "true"/"false", a number, or text.
    [[nodiscard]] rust::String setting(rust::Str key) const;
    /// Writes it and tells the session, which applies whatever the key governs
    /// and publishes effect_applied for the interface's half.
    void set_setting(rust::Str key, rust::Str value);
    /// Interface state that is nobody's preference: geometry, column widths.
    /// Written without telling anyone.
    void set_state(rust::Str key, rust::Str value);

    // --- files ---------------------------------------------------------------

    /// Every extension a registered decoder or container claims, without dots.
    [[nodiscard]] rust::Vec<rust::String> audio_extensions() const;

    struct Impl;
    [[nodiscard]] Impl& impl() noexcept { return *impl_; }
    [[nodiscard]] const Impl& impl() const noexcept { return *impl_; }

private:
    std::unique_ptr<Impl> impl_;
};

/// `rehearsal` is the self-test's player: settings kept in memory, a library in
/// a temporary directory, an output that plays to nowhere, and no desktop
/// integration -- so a test run neither reads nor writes the listener's own
/// profile, makes no sound, and does not show up as a second player in the
/// desktop's media controls.
[[nodiscard]] std::unique_ptr<Player> make_player(rust::Box<Sink> sink, bool rehearsal);

// --- what needs no player ------------------------------------------------

[[nodiscard]] rust::Vec<Choice>      setting_choices(rust::Str key);
[[nodiscard]] rust::Vec<Choice>      languages();
[[nodiscard]] rust::Vec<SettingDesc> advanced_settings();
[[nodiscard]] bool                   http_available();
[[nodiscard]] std::uint32_t sc55_width();
[[nodiscard]] std::uint32_t sc55_height();
[[nodiscard]] rust::Vec<EqBand> eq_bands();
[[nodiscard]] rust::Vec<rust::String> eq_presets();
[[nodiscard]] std::int32_t speed_slider_max();
[[nodiscard]] double speed_from_slider(std::int32_t position);
[[nodiscard]] std::int32_t slider_from_speed(double ratio);

/// The reverse-DNS application ID the window is published under on Linux.
[[nodiscard]] rust::String desktop_id();
/// Claims being the one running player. True when another process already is
/// and has been given `arguments`: the caller exits.
[[nodiscard]] bool hand_over(rust::Slice<const rust::String> arguments);
[[nodiscard]] rust::String version_string();
[[nodiscard]] rust::String version_banner();

[[nodiscard]] rust::String tr(rust::Str msgid);
[[nodiscard]] rust::String trn(rust::Str singular, rust::Str plural, std::size_t n);

[[nodiscard]] CommandIds           command_ids();
[[nodiscard]] rust::Vec<MenuEntry> menu_layout();
[[nodiscard]] rust::Vec<MenuEntry> playlist_menu_layout();
[[nodiscard]] rust::String         command_label(std::int32_t id);
[[nodiscard]] rust::String         column_heading(std::int32_t column);
[[nodiscard]] rust::String         format_clock(double seconds);
/// PlaybackController::kTickIntervalMs: how often Player::tick wants calling.
[[nodiscard]] std::uint32_t        tick_interval_ms();

}  // namespace xpcog::bridge
