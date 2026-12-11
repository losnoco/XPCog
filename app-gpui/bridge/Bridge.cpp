#include "Bridge.hpp"

#include "xpcog-bridge/ffi.h"

#include "Commands.hpp"
#include "Credits.hpp"
#include "LastFmAccount.hpp"
#include "ListenBrainzAccount.hpp"
#include "LyricsText.hpp"
#include "PlaybackController.hpp"
#include "RemoteToken.hpp"
#include "Session.hpp"
#include "TagEditorModel.hpp"
#include "SettingChoices.hpp"
#include "SignalChain.hpp"
#include "SpeedCurve.hpp"
#include "TrackText.hpp"
#include "TrayMenu.hpp"
#include "UrlHistory.hpp"
#include "VisualizerChannels.hpp"
#include "Translations.hpp"

#include "xpcog/core/FilePath.hpp"
#include "xpcog/core/PluginRegistry.hpp"
#include "xpcog/core/Settings.hpp"
#include "xpcog/core/UndoStack.hpp"
#include "xpcog/core/Version.hpp"
#include "xpcog/core/audio/AudioTap.hpp"
#include "xpcog/core/audio/EnvelopeHistory.hpp"
#include "xpcog/core/audio/Equalizer.hpp"
#include "xpcog/core/audio/EqualizerPresets.hpp"
#include "xpcog/core/audio/LevelMeter.hpp"
#include "xpcog/core/audio/OfflineOutput.hpp"
#include "xpcog/core/audio/Oscilloscope.hpp"
#include "xpcog/core/audio/SpectrumAnalyzer.hpp"
#include "xpcog/core/audio/IAudioOutput.hpp"
#include "xpcog/core/library/Library.hpp"
#include "xpcog/core/net/HttpClient.hpp"
#include "xpcog/core/remote/RemoteServer.hpp"
#include "xpcog/core/scrobble/Scrobbler.hpp"
#include "xpcog/platform/AccentColour.hpp"
#include "xpcog/platform/ReducedMotion.hpp"
#include "xpcog/platform/AnchorWindow.hpp"
#include "xpcog/platform/DesktopIdentity.hpp"
#include "xpcog/platform/EventPump.hpp"
#include "xpcog/platform/Notifier.hpp"
#include "xpcog/platform/SettingsStore.hpp"
#include "xpcog/platform/SingleInstance.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef XPCOG_HAVE_SC55_PANEL
#include "xpcog/core/audio/PanelFeed.hpp"
#include <api.h>
#include <cstring>
#endif

namespace xpcog::bridge {

using app::CommandId;

namespace {

std::string text(rust::Str value) { return std::string(value.data(), value.size()); }

rust::String out(const std::string& value) {
    // lossy, not the throwing constructor: a tag is whatever bytes the file
    // held, and a title that is not UTF-8 must not take the player down on its
    // way to the screen.
    return rust::String::lossy(value);
}

rust::String out(std::string_view value) { return rust::String::lossy(value.data(), value.size()); }

std::vector<TrackId> tracks(rust::Slice<const std::uint64_t> ids) {
    return std::vector<TrackId>(ids.begin(), ids.end());
}

NowPlaying describe(TrackId id, const PlaylistEntry* entry) {
    NowPlaying now;
    now.track = entry != nullptr ? id : kInvalidTrackId;
    if (entry != nullptr) {
        now.title   = out(entry->title());
        now.artist  = out(entry->artist.str());
        now.album   = out(entry->album.str());
        now.display = out(entry->display());
    }
    return now;
}

rust::Vec<MenuEntry> flatten(const std::vector<app::MenuItem>& items) {
    rust::Vec<MenuEntry> entries;
    entries.reserve(items.size());
    // The table names a menu on its first item only; every row here carries it,
    // so the other side can group without keeping the same running state.
    const char* menu = "";
    for (const app::MenuItem& item : items) {
        if (item.menu != nullptr) {
            menu = item.menu;
        }
        MenuEntry entry;
        entry.menu             = out(std::string(menu));
        entry.menu_label       = menu[0] != '\0' ? out(app::stripMnemonics(app::tr(menu)))
                                                 : rust::String();
        entry.id               = static_cast<std::int32_t>(item.id);
        entry.label            = out(app::commandLabel(item.id));
        entry.accelerator      = out(std::string(item.accelerator));
        entry.kind             = static_cast<std::uint8_t>(item.kind);
        entry.separator_before = item.separatorBefore;
        entries.push_back(std::move(entry));
    }
    return entries;
}

}  // namespace

void Task::run() {
    if (work_) {
        // Moved out first, so a task that is somehow run twice does nothing the
        // second time rather than something twice.
        std::function<void()> work = std::move(work_);
        work_                      = nullptr;
        work();
    }
}

// Declared in dependency order and destroyed in reverse, which is the rule
// Session's own header states for its members and the reason for it here: the
// session goes first, while the registry, the settings and the sink it posts to
// are all still alive.
struct Player::Impl {
    explicit Impl(rust::Box<Sink> s) : sink(std::move(s)) {}

    rust::Box<Sink>                 sink;
    bool                            rehearsal = false;
    std::unique_ptr<ISettingsStore> store;
    std::unique_ptr<Settings>       settings;
    std::unique_ptr<PluginRegistry> registry;
    std::unique_ptr<app::Session>   session;

    // The player's presence outside its window: a tray icon where the
    // desktop has a tray, and notifications. Neither is made in a rehearsal,
    // which must leave the real desktop alone.
    std::unique_ptr<platform::TrayIcon> tray;
    std::unique_ptr<platform::Notifier> notifier;
    app::TrayState                      trayState;
    bool                                hasTray = false;

    void makePresence();
    void refreshTray();
    void notify(const std::string& title, const std::string& body,
                const std::shared_ptr<const std::vector<std::byte>>& cover);

    /// Whether a file's tags can be written, by URL. Asking opens the file, so
    /// the answer is kept until something that could change it happens.
    std::unordered_map<std::string, MetadataCapabilities> tagCaps;

    /// What Session::waveformUpdated last carried. Kept because the event that
    /// announces it is read later, from the queue, and has to find it.
    std::shared_ptr<const WaveformSummary> waveform;

    /// The visualisers' analysis: everything between the tap the engine writes
    /// and the numbers a frame is painted from. It is here, not in Rust,
    /// because every piece of it is core's and already tested there; what
    /// crosses the bridge is the finished frame.
    struct Visuals {
        static constexpr std::uint32_t kSpectrum = 1;
        static constexpr std::uint32_t kScope    = 2;
        static constexpr std::uint32_t kMeter    = 4;
        static constexpr std::uint32_t kEnvelope = 8;
        static constexpr std::uint32_t kInspectorMeter = 16;
        /// One bar every this many pixels, in the mode that draws frequencies.
        static constexpr int kFrequencyBarPitch = 5;
        /// Kept clear of the tap's write head, which moves while this reads.
        static constexpr std::size_t kTapMargin = 1024;

        double sampleRate = 0.0;

        TapCursor                         spectrumCursor;
        std::array<SpectrumAnalyzer, 2>   analyzers;
        std::array<std::vector<float>, 2> windows;
        app::SpectrumChannels             spectrumChannels = app::SpectrumChannels::Mono;

        TapCursor          scopeCursor;
        std::vector<float> mono;
        std::vector<float> left;
        std::vector<float> right;
        std::size_t        traceStart  = 0;
        std::size_t        traceFrames = 0;
        bool               haveTrace   = false;
        std::vector<std::pair<float, float>> columns;

        LevelMeter meter;
        /// The Signal Inspector's. Its own, because a meter is advanced by
        /// whoever shows it and two showing one would advance it twice.
        LevelMeter inspectorMeter;

        TapCursor          envelopeCursor;
        EnvelopeHistory    envelope;
        std::vector<float> scratch;

        Visuals() {
            for (std::vector<float>& window : windows) {
                window.assign(SpectrumAnalyzer::kWindowFrames, 0.0F);
            }
        }

        void setSampleRate(double rate) {
            if (rate == sampleRate) {
                return;
            }
            sampleRate = rate;
            for (SpectrumAnalyzer& analyzer : analyzers) {
                analyzer.prepare(rate);
            }
            spectrumCursor.setSampleRate(rate);
            scopeCursor.setSampleRate(rate > 0.0 ? rate : 0.0);
            envelopeCursor.setSampleRate(rate);
            envelope.setSampleRate(rate);
        }
    };
    Visuals visuals;

    /// What the last ListenBrainz connection attempt said when it failed;
    /// shown in place of the standing text until the state next moves.
    std::string listenBrainzMessage;

#ifdef XPCOG_HAVE_SC55_PANEL
    /// The photograph the emulator composites onto, and the buffer it
    /// composites into. Both are the emulator's shapes, not ours.
    std::vector<std::uint32_t> panelBackground;
    std::vector<std::uint32_t> panelBuffer;
#endif

    /// The Lyrics pane's words. The presenter answers at once with what it has
    /// and later with what the network said; either way this is what it said.
    app::LyricsPresenter lyricsPresenter;
    app::LyricsText      lyricsText;
    bool                 lyricsTimed = true;

    std::vector<Subscription> subscriptions;

    /// Turns the equaliser on when a band is moved while it is off: a slider
    /// that does nothing reads as broken.
    void enableEqualizerIfSilent() {
        if (!settings->GraphicEqEnable()) {
            settings->setGraphicEqEnable(true);
            session->settingChanged("GraphicEQenable");
        }
    }

    /// Every key the equaliser's curve is made of, the preamp first.
    [[nodiscard]] static std::vector<std::string> equalizerKeys() {
        std::vector<std::string> keys{"eqPreamp"};
        for (const char* key : Equalizer::bandSettingsKeys()) {
            keys.emplace_back(key);
        }
        return keys;
    }

    void publishCurve() {
        for (const std::string& key : equalizerKeys()) {
            session->settingChanged(key);
        }
    }

    [[nodiscard]] bool canEditTags(const std::vector<TrackId>& ids);
    void               wire();
};

bool Player::Impl::canEditTags(const std::vector<TrackId>& ids) {
    if (ids.empty()) {
        return false;
    }
    for (const TrackId id : ids) {
        const PlaylistEntry* entry = session->playlists().find(id);
        if (entry == nullptr) {
            return false;
        }
        const std::optional<Url> file = app::Session::tagFileUrl(entry->url);
        if (!file) {
            return false;
        }
        const std::string url = file->toString();
        auto              cap = tagCaps.find(url);
        if (cap == tagCaps.end()) {
            cap = tagCaps.emplace(url, registry->metadataCapabilities(*file)).first;
        }
        if (!cap->second.writable) {
            return false;
        }
    }
    return true;
}

void Player::Impl::wire() {
    const auto observe = [this](auto& signal, auto handler) {
        subscriptions.push_back(signal.connect(std::move(handler)));
    };
    Sink* to = &*sink;

    observe(session->status, [to](const std::string& line) { to->status(line); });
    observe(session->playlistsChanged, [to] { to->playlists_changed(); });
    observe(session->view().rebuilt, [to] { to->playlist_rebuilt(); });
    observe(session->view().rowChanged, [to](std::size_t row) { to->playlist_row_changed(row); });
    observe(session->undo().changed, [this, to] {
        tagCaps.clear();
        to->undo_changed();
    });
    observe(session->scanStarted, [to] { to->scan_started(); });
    observe(session->scanProgress, [to](int done, int total) { to->scan_progress(done, total); });
    observe(session->scanFinished, [this, to] {
        tagCaps.clear();
        to->scan_finished();
    });
    observe(session->trackChanged,
            [this, to](TrackId id, const PlaylistEntry* entry, bool looping) {
                trayState.title  = entry != nullptr ? entry->title() : std::string{};
                trayState.artist = entry != nullptr ? entry->artist.str() : std::string{};
                refreshTray();
                to->track_changed(describe(id, entry), looping);
            });
    observe(session->playbackStateChanged, [this, to](bool playing, bool paused) {
        trayState.playing = playing;
        trayState.paused  = paused;
        refreshTray();
        to->playback_state_changed(playing, paused);
    });
    observe(session->positionChanged,
            [to](double seconds, double duration) { to->position_changed(seconds, duration); });
    observe(session->effectApplied, [to](app::Effect effect, const std::string& key) {
        to->effect_applied(static_cast<std::int32_t>(effect), key);
    });
    observe(session->revealRequested, [to](TrackId id) { to->reveal_requested(id); });
    observe(session->raiseRequested, [to] { to->raise_requested(); });
    observe(session->quitRequested, [to] { to->quit_requested(); });
    observe(session->volumeChanged, [to](double gain) { to->volume_changed(gain); });
    observe(session->announceTrack,
            [this](const std::string& title, const std::string& body,
                   const std::shared_ptr<const std::vector<std::byte>>& cover) {
                notify(title, body, cover);
            });
    observe(session->waveformUpdated,
            [this, to](const std::shared_ptr<const WaveformSummary>& summary) {
                waveform = summary;
                to->waveform_updated();
            });
    observe(session->tracksUpdated, [to] { to->tracks_updated(); });
    observe(session->chaptersChanged, [to](const std::vector<Url>& files) {
        rust::Vec<rust::String> urls;
        urls.reserve(files.size());
        for (const Url& file : files) {
            urls.push_back(out(file.toString()));
        }
        to->chapters_changed(std::move(urls));
    });
}

namespace {

/// The claim on being the one running player. Made before there is a Player
/// -- that is the point of it -- and kept for the life of the process.
std::unique_ptr<platform::SingleInstance>& instance() {
    static std::unique_ptr<platform::SingleInstance> held;
    return held;
}

}  // namespace

bool hand_over(rust::Slice<const rust::String> arguments) {
    std::vector<std::string> launch;
    launch.reserve(arguments.size());
    for (const rust::String& argument : arguments) {
        launch.emplace_back(std::string(argument));
    }
    instance() = platform::SingleInstance::claim(XPCOG_DESKTOP_ID, launch);
    return !instance()->isPrimary();
}

void Player::Impl::makePresence() {
    Sink*                  to   = &*sink;
    const platform::Dispatcher post = [to](std::function<void()> work) {
        to->post(std::make_unique<Task>(std::move(work)));
    };
    tray = platform::TrayIcon::create(post);
    if (tray->isAvailable()) {
        subscriptions.push_back(tray->activated.connect([to] { to->show_requested(); }));
        subscriptions.push_back(tray->menuItemActivated.connect([to](int id) {
            if (id == app::kTrayShowWindowId) {
                to->show_requested();
            } else {
                to->tray_command(id);
            }
        }));
        hasTray = true;
    }
    notifier = platform::Notifier::create(post);
    refreshTray();
}

void Player::Impl::refreshTray() {
    if (!hasTray) {
        return;
    }
    tray->setToolTip("XPCog", app::trayTooltipBody(trayState));
    tray->setMenu(app::trayMenuModel(trayState, /*withWindowItems=*/true));
}

void Player::Impl::notify(const std::string& title, const std::string& body,
                          const std::shared_ptr<const std::vector<std::byte>>& cover) {
    if (!notifier || !notifier->isAvailable()) {
        return;
    }
    platform::Notification notification;
    notification.title = title;
    notification.body  = body;
    if (cover && !cover->empty()) {
        // By path: the cover is whatever the file carried, and the desktop
        // decodes more kinds of picture than this player has reason to.
        const std::filesystem::path file =
            pathFromUtf8(platform::cacheDirectory()) / "notification-cover";
        std::error_code error;
        std::filesystem::create_directories(file.parent_path(), error);
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(cover->data()),
                  static_cast<std::streamsize>(cover->size()));
        if (out.flush()) {
            notification.imagePath = pathToUtf8(file);
        }
    }
    notifier->show(notification);
}

Player::Player(rust::Box<Sink> sink, bool rehearsal)
    : impl_(std::make_unique<Impl>(std::move(sink))) {
    platform::applyDesktopIdentity();

    impl_->rehearsal = rehearsal;
    impl_->store = rehearsal ? makeMemorySettingsStore() : platform::makeNativeSettingsStore();
    impl_->settings = std::make_unique<Settings>(*impl_->store);
    impl_->settings->applyMigrations();

    // Before anything that might produce a sentence, the session included.
    app::installNeutralTranslations(impl_->settings->Language());

    impl_->registry = std::make_unique<PluginRegistry>();
    impl_->registry->setSettings(impl_->settings.get());
    registerAllCodecs(*impl_->registry);

    app::Session::Options options;
    if (rehearsal) {
        const std::filesystem::path data =
            std::filesystem::temp_directory_path() / "xpcog-gpui-selftest" /
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        std::filesystem::create_directories(data);
        options.dataDirectory  = data.string();
        options.cacheDirectory = (data / "cache").string();
        // Eight times real time: a test that waits for a track to end waits
        // an eighth as long.
        options.makeOutput = [](RingBuffer& ring) { return makeOfflineOutput(ring, 8.0); };
    }

    Sink* to        = &*impl_->sink;
    impl_->session = std::make_unique<app::Session>(
        *impl_->registry, *impl_->settings,
        [to](std::function<void()> work) { to->post(std::make_unique<Task>(std::move(work))); },
        std::move(options));

    impl_->wire();
}

Player::~Player() {
    if (instance()) {
        instance()->setHandler(nullptr);
    }
    // The subscriptions first: each captures the sink, and the session's
    // destructor is entitled to publish on its way out.
    impl_->subscriptions.clear();
    impl_->session.reset();
}

std::unique_ptr<Player> make_player(rust::Box<Sink> sink, bool rehearsal) {
    return std::make_unique<Player>(std::move(sink), rehearsal);
}

// --- lifecycle -------------------------------------------------------------------

void Player::set_window(std::size_t nativeWindow) {
    if (!impl_->rehearsal) {
        impl_->session->setTaskbarWindow(reinterpret_cast<void*>(nativeWindow));
    }
}

void Player::start() {
    if (!impl_->rehearsal) {
        // Bound to a window that lasts the run, not to the main window: that
        // one is closed for the mini player and for the tray, and the media
        // keys have to go on working while it is.
        impl_->session->attachDesktop(platform::anchorWindow());
        impl_->makePresence();
        if (instance()) {
            // A later launch: take what it brought, and come forward whether
            // it brought anything or not -- running the player again while it
            // is out of sight is asking for the window. Posted, because on
            // Windows this arrives on the pipe's thread.
            Sink*         to      = &*impl_->sink;
            app::Session* session = impl_->session.get();
            instance()->setHandler([to, session](std::vector<std::string> launch) {
                to->post(std::make_unique<Task>([to, session, launch = std::move(launch)] {
                    std::vector<Url> urls;
                    for (const std::string& argument : launch) {
                        if (argument.find("://") != std::string::npos) {
                            if (std::optional<Url> url = Url::parse(argument)) {
                                urls.push_back(std::move(*url));
                            }
                        } else {
                            urls.push_back(Url::fromLocalPath(pathFromUtf8(argument)));
                        }
                    }
                    if (!urls.empty()) {
                        session->addUrls(urls);
                    }
                    to->show_requested();
                }));
            });
        }
    }
    impl_->session->start();
}

void Player::tick() { impl_->session->tick(); }

void Player::pump() { platform::pumpEvents(); }

void Player::save() { impl_->session->save(); }

// --- commands --------------------------------------------------------------------

rust::Vec<CommandState> Player::command_states(rust::Slice<const std::uint64_t> selection) {
    app::Session&   session  = *impl_->session;
    const Settings& settings = *impl_->settings;

    std::unordered_map<int, CommandState> states;
    for (const CommandId id : app::allCommands()) {
        states[id] = CommandState{static_cast<std::int32_t>(id), true, false};
    }
    const auto enable = [&states](CommandId id, bool enabled) { states[id].enabled = enabled; };
    const auto check  = [&states](CommandId id, bool checked) {
        states[id] = CommandState{static_cast<std::int32_t>(id), states[id].enabled, checked};
    };

    check(static_cast<CommandId>(static_cast<int>(CommandId::OrderRepeatNone) +
                                 std::clamp(settings.RepeatMode(), 0, 3)),
          true);
    check(static_cast<CommandId>(static_cast<int>(CommandId::OrderShuffleOff) +
                                 std::clamp(settings.ShuffleMode(), 0, 2)),
          true);
    check(settings.PanelFollowMode() == 0 ? CommandId::ViewFollowSelection
                                          : CommandId::ViewFollowPlayback,
          true);
    check(CommandId::ViewWaveform, settings.WaveformSeekBar());
    check(CommandId::ViewTimedLyrics, settings.LyricsSynced());

    enable(CommandId::EditUndo, session.undo().canUndo());
    enable(CommandId::EditRedo, session.undo().canRedo());

    const bool anything = !session.playlist().empty();
    enable(CommandId::PlaybackPlayPause, anything);
    enable(CommandId::PlaybackNext, anything);
    enable(CommandId::PlaybackPrevious, anything);
    enable(CommandId::PlaybackStop, session.playback().playing());
    enable(CommandId::EditScrollToCurrent, session.currentTrack() != kInvalidTrackId);
    enable(CommandId::EditRandomize, anything);
    enable(CommandId::EditSelectAll, anything);

    const bool several = session.playlists().size() > 1;
    enable(CommandId::FileDeletePlaylist, several);
    enable(CommandId::ViewNextPlaylist, several);
    enable(CommandId::ViewPreviousPlaylist, several);

    const std::vector<TrackId> selected = tracks(selection);
    const bool                 any      = !selected.empty();
    bool                       files    = false;
    for (const TrackId id : selected) {
        const PlaylistEntry* entry = session.playlists().find(id);
        files = files || (entry != nullptr && entry->url.localPath().has_value());
    }
    for (const CommandId id :
         {CommandId::EditRemove, CommandId::PlaybackEnqueue, CommandId::PlaylistToggleQueued,
          CommandId::PlaylistStopAfter, CommandId::PlaylistSaveSelection,
          CommandId::PlaylistSearchArtist, CommandId::PlaylistSearchAlbum,
          CommandId::PlaylistReloadInfo, CommandId::PlaylistResetPlayCount,
          CommandId::FileNewPlaylistFromSelection}) {
        enable(id, any);
    }
    enable(CommandId::PlaylistReveal, files);
    enable(CommandId::PlaylistTrash, files);
    enable(CommandId::PlaylistEditTags, impl_->canEditTags(selected));
    enable(CommandId::PlaylistRemoveRating, any && session.library() != nullptr);

    rust::Vec<CommandState> result;
    result.reserve(states.size());
    for (const CommandId id : app::allCommands()) {
        result.push_back(states[id]);
    }
    return result;
}

bool Player::invoke(std::int32_t command, rust::Slice<const std::uint64_t> selection) {
    app::Session& session  = *impl_->session;
    Settings&     settings = *impl_->settings;
    const auto    id       = static_cast<CommandId>(command);

    switch (id) {
        case CommandId::PlaybackPlayPause:
            session.playback().playPause();
            return true;
        case CommandId::PlaybackStop:
            session.playback().stop();
            return true;
        case CommandId::PlaybackNext:
            session.playback().next();
            return true;
        case CommandId::PlaybackPrevious:
            session.playback().previous();
            return true;
        case CommandId::FileNewPlaylist:
            session.newPlaylist();
            return true;
        case CommandId::FileNewPlaylistFromSelection:
            session.newPlaylist(tracks(selection));
            return true;
        case CommandId::ViewNextPlaylist:
            session.showPlaylistOffset(1);
            return true;
        case CommandId::ViewPreviousPlaylist:
            session.showPlaylistOffset(-1);
            return true;
        case CommandId::EditUndo:
            session.undo().undo();
            return true;
        case CommandId::EditRedo:
            session.undo().redo();
            return true;
        case CommandId::EditScrollToCurrent:
            // The session's half; putting the row on screen is the table's,
            // and it is told the same way a resumed session tells it.
            session.showPlayingPlaylist();
            impl_->sink->reveal_requested(session.currentTrack());
            return true;
        case CommandId::EditRemove:
            session.commands().remove(tracks(selection));
            return true;
        case CommandId::EditRandomize:
            session.commands().randomize();
            return true;
        case CommandId::PlaybackEnqueue:
            session.commands().setQueued(tracks(selection), true);
            return true;
        case CommandId::PlaylistToggleQueued:
            session.commands().toggleQueued(tracks(selection));
            return true;
        case CommandId::PlaylistStopAfter:
            session.commands().toggleStopAfter(tracks(selection));
            return true;
        case CommandId::PlaylistSearchArtist:
        case CommandId::PlaylistSearchAlbum: {
            const PlaylistEntry* entry =
                selection.empty() ? nullptr : session.playlists().find(selection.front());
            if (entry != nullptr) {
                const std::string& needle =
                    id == CommandId::PlaylistSearchAlbum ? entry->album.str() : entry->artist.str();
                session.view().setFilter(needle);
                impl_->sink->filter_changed(needle);
            }
            return true;
        }
        case CommandId::PlaylistReloadInfo:
            session.reloadTracks(tracks(selection));
            return true;
        case CommandId::PlaylistResetPlayCount:
            session.resetPlayCount(tracks(selection));
            return true;
        case CommandId::PlaylistRemoveRating:
            session.removeRating(tracks(selection));
            return true;
        case CommandId::PlaylistReveal:
            session.revealInFileManager(tracks(selection));
            return true;
        case CommandId::OrderRepeatNone:
        case CommandId::OrderRepeatOne:
        case CommandId::OrderRepeatAlbum:
        case CommandId::OrderRepeatAll:
            settings.setRepeatMode(command - static_cast<int>(CommandId::OrderRepeatNone));
            session.settingChanged("repeat");
            return true;
        case CommandId::OrderShuffleOff:
        case CommandId::OrderShuffleAlbums:
        case CommandId::OrderShuffleAll:
            settings.setShuffleMode(command - static_cast<int>(CommandId::OrderShuffleOff));
            session.settingChanged("shuffle");
            return true;
        case CommandId::ViewFollowSelection:
        case CommandId::ViewFollowPlayback:
            settings.setPanelFollowMode(id == CommandId::ViewFollowSelection ? 0 : 1);
            session.settingChanged("panelFollowMode");
            return true;
        case CommandId::ViewTimedLyrics:
            settings.setLyricsSynced(!settings.LyricsSynced());
            session.settingChanged("lyricsSynced");
            return true;
        case CommandId::ViewWaveform:
            settings.setWaveformSeekBar(!settings.WaveformSeekBar());
            session.settingChanged("waveformSeekBar");
            return true;
        default:
            // Everything that opens a dialog, shows a pane, or needs to ask
            // first. The interface's.
            return false;
    }
}

// --- playback --------------------------------------------------------------------

void Player::play_track(std::uint64_t id) { impl_->session->playback().playTrack(id); }

void Player::seek(double seconds) { impl_->session->playback().seek(seconds); }

void Player::set_volume(double gain) {
    impl_->settings->setVolume(gain);
    impl_->session->setVolume(gain);
}

double Player::volume() const { return impl_->settings->Volume(); }

bool Player::playing() const { return impl_->session->playback().playing(); }

bool Player::paused() const { return impl_->session->playback().paused(); }

double Player::position() const { return impl_->session->playback().position(); }

double Player::duration() const { return impl_->session->playback().duration(); }

std::uint64_t Player::current_track() const { return impl_->session->currentTrack(); }

NowPlaying Player::now_playing() const {
    const TrackId id = impl_->session->currentTrack();
    return describe(id, impl_->session->playlists().find(id));
}

Waveform Player::waveform() const {
    Waveform shape;
    if (const auto& summary = impl_->waveform) {
        shape.bucket_count = summary->bucketCount;
        shape.analysed     = summary->analysed;
        shape.duration     = summary->duration;
        shape.peak.reserve(summary->peak.size());
        for (const std::uint8_t value : summary->peak) {
            shape.peak.push_back(value);
        }
        shape.rms.reserve(summary->rms.size());
        for (const std::uint8_t value : summary->rms) {
            shape.rms.push_back(value);
        }
    }
    return shape;
}

// --- the panes -------------------------------------------------------------------

std::uint64_t Player::panel_track(rust::Slice<const std::uint64_t> selection) const {
    if (impl_->settings->PanelFollowMode() == 1 || selection.empty()) {
        return impl_->session->currentTrack();
    }
    return selection.front();
}

rust::Vec<InfoField> Player::info_fields(std::uint64_t track) const {
    rust::Vec<InfoField> rows;
    const PlaylistEntry* entry = impl_->session->playlists().find(track);
    if (entry == nullptr) {
        return rows;
    }
    const auto& labels = app::info::fieldLabels();
    const auto  values = app::info::describe(*entry, impl_->session->library());
    for (std::size_t field = 0; field < values.size(); ++field) {
        if (!values[field].empty()) {
            rows.push_back(InfoField{out(app::tr(labels[field])), out(values[field])});
        }
    }
    return rows;
}

rust::Vec<std::uint8_t> Player::artwork(std::uint64_t track) const {
    rust::Vec<std::uint8_t> bytes;
    const PlaylistEntry*    entry   = impl_->session->playlists().find(track);
    const Library*          library = impl_->session->library();
    if (entry == nullptr || library == nullptr || entry->artHash.empty()) {
        return bytes;
    }
    if (const auto art = library->sharedArtwork(entry->artHash); art && !art->empty()) {
        bytes.reserve(art->size());
        for (const std::byte byte : *art) {
            bytes.push_back(static_cast<std::uint8_t>(byte));
        }
    }
    return bytes;
}

rust::String Player::artwork_title(std::uint64_t track) const {
    const PlaylistEntry* entry = impl_->session->playlists().find(track);
    if (entry == nullptr) {
        return {};
    }
    const SharedString& by   = entry->albumArtist.empty() ? entry->artist : entry->albumArtist;
    const std::string   what = entry->album.empty() ? entry->title() : entry->album.str();
    return out(by.empty() ? what : by.str() + " \xE2\x80\x94 " + what);
}

void Player::show_lyrics(std::uint64_t track) {
    Impl& impl = *impl_;
    impl.lyricsPresenter.setLookup(impl.session->lyricsLookup());
    // The presenter remembers what it last showed and says nothing new for
    // the same track; followed or not is a different answer for the same one.
    if (const bool timed = impl.settings->LyricsSynced(); timed != impl.lyricsTimed) {
        impl.lyricsTimed = timed;
        impl.lyricsPresenter.setTimed(timed);
        impl.lyricsPresenter.invalidate();
    }
    const PlaylistEntry* entry = impl.session->playlists().find(track);
    // The presenter drops an answer for a track that is no longer the one
    // shown, and dies with the Impl it lives in, so `impl` outlives the call.
    const std::optional<app::LyricsText> known =
        impl.lyricsPresenter.show(entry, [&impl](const app::LyricsText& answered) {
            impl.lyricsText = answered;
            impl.sink->lyrics_changed();
        });
    if (known) {
        impl.lyricsText = *known;
    }
}

Lyrics Player::lyrics() const {
    const app::LyricsText& text = impl_->lyricsText;
    Lyrics lyrics;
    lyrics.heading  = out(text.heading);
    lyrics.body     = out(text.body);
    lyrics.source   = out(text.source);
    lyrics.timeable = text.timeable;
    if (text.synced) {
        lyrics.times.reserve(text.synced->lines.size());
        for (const LrcLine& line : text.synced->lines) {
            lyrics.times.push_back(line.time);
        }
    }
    return lyrics;
}

rust::Vec<EqBand> eq_bands() {
    rust::Vec<EqBand> bands;
    bands.push_back(EqBand{out(app::tr("Pre")), out(std::string_view("eqPreamp"))});
    const auto frequencies = Equalizer::bandFrequencies();
    const auto keys        = Equalizer::bandSettingsKeys();
    for (std::size_t band = 0; band < keys.size(); ++band) {
        char         caption[16] = {};
        const double hertz       = frequencies[band];
        if (hertz < 1000.0) {
            std::snprintf(caption, sizeof(caption), "%g", hertz);
        } else {
            std::snprintf(caption, sizeof(caption), "%gk", hertz / 1000.0);
        }
        bands.push_back(EqBand{out(std::string_view(caption)), out(std::string_view(keys[band]))});
    }
    return bands;
}

rust::Vec<rust::String> eq_presets() {
    rust::Vec<rust::String> names;
    for (const EqualizerPreset& preset : shippedEqualizerPresets().presets()) {
        names.push_back(out(preset.name));
    }
    return names;
}

void Player::eq_set_band(rust::Str key, double db) {
    const std::string name = text(key);
    impl_->settings->setRawValue(name, std::to_string(db));
    impl_->enableEqualizerIfSilent();
    // A hand on a slider is no longer the preset it started from.
    const int custom = static_cast<int>(shippedEqualizerPresets().size());
    if (impl_->settings->GraphicEqPreset() != custom) {
        impl_->settings->setGraphicEqPreset(custom);
    }
    impl_->session->settingChanged(name);
}

void Player::eq_select_preset(std::int32_t index) {
    impl_->settings->setGraphicEqPreset(index);
    const EqualizerPreset* preset = shippedEqualizerPresets().at(index);
    if (preset == nullptr) {
        return;  // Custom: the curve stays as it is
    }
    applyEqualizerPreset(*impl_->settings, *preset);
    if (preset->name != "Flat") {
        impl_->enableEqualizerIfSilent();
    }
    impl_->publishCurve();
}

void Player::eq_flatten() {
    if (const int flat = shippedEqualizerPresets().indexOf("Flat"); flat >= 0) {
        eq_select_preset(flat);
        return;
    }
    for (const std::string& key : Impl::equalizerKeys()) {
        impl_->settings->setRawValue(key, "0");
    }
    impl_->publishCurve();
}

void Player::speed_set(rust::Str key, double ratio) {
    const std::string name    = text(key);
    const double      snapped = app::snapSpeed(ratio);
    impl_->settings->setRawValue(name, std::to_string(snapped));
    impl_->session->settingChanged(name);
    // Varispeed is one control by nature; the lock is for the engines that
    // can move the two apart.
    const bool varispeed = impl_->settings->RubberbandEngine() == "varispeed";
    if (impl_->settings->SpeedLock() && !varispeed) {
        const std::string other = name == "pitch" ? "tempo" : "pitch";
        impl_->settings->setRawValue(other, std::to_string(snapped));
        impl_->session->settingChanged(other);
    }
}

std::int32_t speed_slider_max() { return app::kSpeedSliderMax; }
double       speed_from_slider(std::int32_t position) { return app::speedFromSlider(position); }
std::int32_t slider_from_speed(double ratio) { return app::sliderFromSpeed(ratio); }

// --- presence --------------------------------------------------------------------

std::int32_t Player::accent_rgb() const {
    // Not in a rehearsal, whose colours must not depend on whose desktop it
    // is run on.
    if (impl_->rehearsal) {
        return -1;
    }
    const std::optional<platform::AccentRgb> accent = platform::accentColour();
    if (!accent) {
        return -1;
    }
    return (static_cast<std::int32_t>(accent->red) << 16) |
           (static_cast<std::int32_t>(accent->green) << 8) | static_cast<std::int32_t>(accent->blue);
}

bool Player::prefers_reduced_motion() const {
    // Not in a rehearsal, for the reason its colours are not the desktop's.
    return !impl_->rehearsal && platform::prefersReducedMotion();
}

bool Player::has_tray() const { return impl_->hasTray; }

void Player::set_tray_icon(rust::Vec<TrayPicture> pictures) {
    if (!impl_->hasTray) {
        return;
    }
    std::vector<platform::TrayImage> images;
    for (const TrayPicture& picture : pictures) {
        const std::size_t bytes = static_cast<std::size_t>(picture.width) *
                                  static_cast<std::size_t>(picture.height) * 4;
        if (picture.width <= 0 || picture.height <= 0 || picture.argb.size() != bytes) {
            continue;
        }
        platform::TrayImage image;
        image.width  = picture.width;
        image.height = picture.height;
        image.argb.resize(bytes);
        std::memcpy(image.argb.data(), picture.argb.data(), bytes);
        images.push_back(std::move(image));
    }
    impl_->tray->setIcon(images);
}

bool Player::closes_to_tray() const { return impl_->hasTray && impl_->settings->CloseToTray(); }

void Player::announce_hidden() {
    Settings& settings = *impl_->settings;
    if (settings.TrayHideAnnounced()) {
        return;
    }
    settings.setTrayHideAnnounced(true);
    impl_->notify(app::tr("XPCog is still running"),
                  app::tr("Playback continues. Use the tray icon to bring the window back or to "
                          "quit."),
                  nullptr);
}

void Player::remove_tray() {
    if (impl_->tray) {
        impl_->tray->remove();
    }
    impl_->hasTray = false;
}

// --- dialogs ---------------------------------------------------------------------

About Player::about() const {
    About about;
    about.version   = out(kVersionString);
    about.comments  = out(app::tr("An audio player for Windows and Linux."));
    about.website   = out(kProjectUrl);
    about.issues    = out(std::string(kProjectUrl) + "/issues");
    about.copyright = out(app::tr("Copyright \xC2\xA9 2026 the XPCog authors."));
    for (const char* name : {"Vincent Spader", "Christopher Snowhill",
                             "The Cog authors https://cog.losno.co"}) {
        about.ported_from.push_back(out(std::string_view(name)));
    }

    const PluginRegistry& registry = *impl_->registry;
    std::string formats = app::fmt(
        app::trn("%zu decoder is compiled in. A file goes to the first row below that claims "
                 "its extension:",
                 "%zu decoders are compiled in. A file goes to the first row below that claims "
                 "its extension:",
                 registry.decoderCount()),
        registry.decoderCount());
    formats += "\n\n";
    for (const DecoderDescriptor& decoder : registry.decoders()) {
        formats += decoder.name;
        formats += ": ";
        std::string extensions;
        for (const std::string_view extension : decoder.extensions) {
            if (!extensions.empty()) {
                extensions += ' ';
            }
            extensions += extension;
        }
        formats += extensions.empty() ? app::tr("chosen by scheme or MIME type") : extensions;
        formats += '\n';
    }
    about.formats = out(formats);

    const auto add = [&about](const std::string& group, std::span<const app::Component> rows) {
        for (const app::Component& row : rows) {
            about.credits.push_back(Credit{out(group), out(std::string_view(row.name)),
                                           out(std::string_view(row.licence)),
                                           out(app::tr(row.purpose))});
        }
    };
    add(app::tr("The player"), app::playerComponents());
    add(app::tr("The interface"), app::gpuiComponents());
    add(app::tr("Formats"), app::codecComponents());
    add(app::tr("Data"), app::dataComponents());
    return about;
}

rust::Vec<rust::String> Player::url_history() const {
    rust::Vec<rust::String> history;
    for (const std::string& url : app::urlHistoryFrom(impl_->settings->UrlHistory())) {
        history.push_back(out(url));
    }
    return history;
}

rust::String Player::open_typed_url(rust::Str typed) {
    const std::string address = app::trimUrl(std::string_view(typed.data(), typed.size()));
    if (address.empty()) {
        return out(app::tr("Type an address first."));
    }
    // Validated against the same parser that will be asked to open it. A more
    // permissive check would accept a bare path as a relative URL, so a
    // mistyped address would be taken here and fail silently later.
    const std::optional<Url> url = Url::parse(address);
    if (!url) {
        return out(app::trf("\xE2\x80\x9C%s\xE2\x80\x9D is not an address XPCog can open. It "
                            "needs a scheme, such as https:// or file://.",
                            address));
    }
    Settings& settings = *impl_->settings;
    settings.setUrlHistory(app::joinUrlHistory(
        app::urlHistoryWith(app::urlHistoryFrom(settings.UrlHistory()), address)));
    impl_->session->addUrls({*url});
    return out(std::string_view{});
}

// --- tags ------------------------------------------------------------------------

struct TagEditor::Impl {
    app::Session&        session;
    std::vector<TrackId> ids;
    app::TagEditorModel  model;

    [[nodiscard]] static app::TagEditorModel::Field field(std::size_t index) {
        return app::TagEditorModel::kFields[std::min(index, app::TagEditorModel::kFields.size() - 1)];
    }
};

TagEditor::TagEditor(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
TagEditor::~TagEditor() = default;

namespace {

std::string joinValues(const std::vector<std::string>& values) {
    std::string joined;
    for (const std::string& value : values) {
        if (!joined.empty()) {
            joined += ", ";
        }
        joined += value;
    }
    return joined;
}

std::vector<std::string> splitValues(std::string_view rest) {
    std::vector<std::string> values;
    while (true) {
        const std::size_t comma = rest.find(", ");
        if (std::string part{rest.substr(0, comma)}; !part.empty()) {
            values.push_back(std::move(part));
        }
        if (comma == std::string_view::npos) {
            break;
        }
        rest.remove_prefix(comma + 2);
    }
    return values;
}

}  // namespace

bool TagEditor::batch() const { return impl_->model.batch(); }

rust::String TagEditor::heading() const {
    const auto& sources = impl_->model.sources();
    if (impl_->model.batch()) {
        return out(app::fmt(
            app::trn("Editing %zu file. Fields you change here are written to every one of "
                     "them; the rest stays as it is.",
                     "Editing %zu files. Fields you change here are written to every one of "
                     "them; the rest stays as it is.",
                     sources.size()),
            sources.size()));
    }
    return out(sources.front().entry.filename());
}

std::size_t TagEditor::field_count() const { return app::TagEditorModel::kFields.size(); }

rust::String TagEditor::field_label(std::size_t field) const {
    return out(app::TagEditorModel::label(Impl::field(field)));
}

rust::String TagEditor::field_value(std::size_t field) const {
    return out(impl_->model.joined(Impl::field(field)));
}

void TagEditor::set_field(std::size_t field, rust::Str text_) {
    impl_->model.setJoined(Impl::field(field), text(text_));
}

rust::String TagEditor::field_note(std::size_t field) const {
    const app::TagEditorModel::Field which = Impl::field(field);
    std::string                      note;
    if (impl_->model.differs(which)) {
        note = app::tr("The selected files disagree here; what you type replaces it in all of them.");
    }
    if (const std::string fold = impl_->model.fieldNote(which); !fold.empty()) {
        note = note.empty() ? fold : note + " " + fold;
    }
    return out(note);
}

bool        TagEditor::supports_free_rows() const { return impl_->model.supportsFreeRows(); }
std::size_t TagEditor::free_count() const { return impl_->model.freeRows().size(); }

rust::String TagEditor::free_key(std::size_t row) const {
    const auto& rows = impl_->model.freeRows();
    return out(row < rows.size() ? rows[row].key : std::string{});
}

rust::String TagEditor::free_values(std::size_t row) const {
    const auto& rows = impl_->model.freeRows();
    return out(row < rows.size() ? joinValues(rows[row].values) : std::string{});
}

rust::String TagEditor::free_note(std::size_t row) const {
    const auto& rows = impl_->model.freeRows();
    return out(row < rows.size() ? impl_->model.freeRowNote(rows[row]) : std::string{});
}

void TagEditor::set_free_key(std::size_t row, rust::Str key) {
    if (row < impl_->model.freeRows().size()) {
        impl_->model.setFreeKey(row, text(key));
    }
}

void TagEditor::set_free_values(std::size_t row, rust::Str values) {
    if (row < impl_->model.freeRows().size()) {
        impl_->model.setFreeValues(row, splitValues(std::string_view(values.data(), values.size())));
    }
}

void TagEditor::add_free_row() { impl_->model.addFreeRow(); }

void TagEditor::remove_free_row(std::size_t row) {
    if (row < impl_->model.freeRows().size()) {
        impl_->model.removeFreeRow(row);
    }
}

bool TagEditor::supports_art() const { return impl_->model.supportsArt(); }

rust::String TagEditor::art_status() const {
    using ArtAction = app::TagEditorModel::ArtAction;
    const app::TagEditorModel& model = impl_->model;
    switch (model.artAction()) {
        case ArtAction::Remove:
            return out(app::tr("The cover will be removed when you save."));
        case ArtAction::Replace:
            return out(app::tr("The chosen image will replace the file's cover."));
        case ArtAction::Keep:
            break;
    }
    if (!model.embeddedArt().empty()) {
        return out(app::tr("The file carries its own cover image."));
    }
    return out(model.artFromFolder()
                   ? app::tr("This album's picture comes from a file in its folder; it is not "
                             "stored in this file.")
                   : app::tr("The file carries no cover image."));
}

bool TagEditor::art_can_remove() const {
    return impl_->model.artAction() == app::TagEditorModel::ArtAction::Keep &&
           !impl_->model.embeddedArt().empty();
}

bool TagEditor::art_can_keep() const {
    return impl_->model.artAction() != app::TagEditorModel::ArtAction::Keep;
}

void TagEditor::remove_art() { impl_->model.removeArt(); }
void TagEditor::keep_art() { impl_->model.keepArt(); }

void TagEditor::replace_art(rust::Slice<const std::uint8_t> bytes) {
    std::vector<std::byte> copy(bytes.size());
    std::memcpy(copy.data(), bytes.data(), bytes.size());
    impl_->model.replaceArt(std::move(copy));
}

bool        TagEditor::supports_chapters() const { return impl_->model.supportsChapters(); }
std::size_t TagEditor::chapter_count() const { return impl_->model.chapters().size(); }

rust::String TagEditor::chapter_time(std::size_t row) const {
    const auto& chapters = impl_->model.chapters();
    return out(row < chapters.size() ? app::TagEditorModel::timeText(chapters[row].startMs)
                                     : std::string{});
}

rust::String TagEditor::chapter_title(std::size_t row) const {
    const auto& chapters = impl_->model.chapters();
    return out(row < chapters.size() ? chapters[row].title : std::string{});
}

std::int32_t TagEditor::highlighted_chapter() const { return impl_->model.highlightedChapter(); }

rust::String TagEditor::set_chapter_time(std::size_t row, rust::Str text_) {
    if (row >= impl_->model.chapters().size()) {
        return out(std::string_view{});
    }
    if (const auto parsed = app::TagEditorModel::millisecondsFrom(
            std::string_view(text_.data(), text_.size()))) {
        impl_->model.setChapterStart(row, *parsed);
    }
    return chapter_time(row);
}

void TagEditor::set_chapter_title(std::size_t row, rust::Str title) {
    if (row < impl_->model.chapters().size()) {
        impl_->model.setChapterTitle(row, text(title));
    }
}

void TagEditor::add_chapter() { impl_->model.addChapter(); }

void TagEditor::remove_chapter(std::size_t row) {
    if (row < impl_->model.chapters().size()) {
        impl_->model.removeChapter(row);
    }
}

bool TagEditor::changed() const { return impl_->model.changed(); }

void TagEditor::save() {
    Impl& impl = *impl_;
    if (impl.model.batch()) {
        impl.session.editTags(impl.ids, impl.model.buildChanges(), app::Session::TagEditMode::merge);
        return;
    }
    const std::optional<ChapterList> chapters = impl.model.buildChapters();
    impl.session.editTags(impl.ids, impl.model.build(), app::Session::TagEditMode::replace,
                          chapters ? &*chapters : nullptr);
}

std::unique_ptr<TagEditor> Player::tag_editor(rust::Slice<const std::uint64_t> ids) {
    std::vector<TrackId>              wanted  = tracks(ids);
    std::vector<app::TagEditorSource> sources = impl_->session->tagEditorSources(wanted);
    if (sources.empty()) {
        return nullptr;
    }
    return std::make_unique<TagEditor>(std::unique_ptr<TagEditor::Impl>(new TagEditor::Impl{
        *impl_->session, std::move(wanted), app::TagEditorModel(std::move(sources))}));
}

namespace {

std::vector<Url> urls(rust::Slice<const rust::String> files) {
    std::vector<Url> parsed;
    parsed.reserve(files.size());
    for (const rust::String& file : files) {
        if (std::optional<Url> url = Url::parse(std::string(file))) {
            parsed.push_back(std::move(*url));
        }
    }
    return parsed;
}

}  // namespace

void Player::rebuild_chapter_rows(rust::Slice<const rust::String> files) {
    impl_->session->rebuildChapterRows(urls(files));
}

rust::String Player::chapters_heading(rust::Slice<const rust::String> files) const {
    if (const std::vector<Url> parsed = urls(files); parsed.size() == 1) {
        return out(app::fmt(app::tr("The chapters of \xE2\x80\x9C%s\xE2\x80\x9D changed."),
                            parsed.front().fileName()));
    }
    return out(app::fmt(
        app::trn("The chapters of %zu file changed.", "The chapters of %zu files changed.",
                 files.size()),
        files.size()));
}

// --- preferences -----------------------------------------------------------------

void Player::sync_settings() { impl_->settings->sync(); }

rust::Vec<Choice> setting_choices(rust::Str key) {
    rust::Vec<Choice> choices;
    for (const app::Choice& choice : app::choicesFor(std::string_view(key.data(), key.size()))) {
        choices.push_back(Choice{out(std::string_view(choice.value)), out(app::tr(choice.label))});
    }
    return choices;
}

rust::Vec<Choice> languages() {
    rust::Vec<Choice> choices;
    for (const app::LanguageOption& option : app::availableLanguages()) {
        choices.push_back(Choice{
            out(option.code), out(option.code.empty() ? app::tr("Follow the system") : option.name)});
    }
    return choices;
}

rust::Vec<SettingDesc> advanced_settings() {
    rust::Vec<SettingDesc> rows;
    for (const Settings::Desc& descriptor : Settings::all()) {
        if (app::hasCuratedRow(descriptor.key)) {
            continue;
        }
        rows.push_back(SettingDesc{out(descriptor.key), out(descriptor.ident), out(descriptor.type),
                                   app::isInternalKey(descriptor.key)});
    }
    return rows;
}

bool http_available() { return httpClientAvailable(); }

rust::Vec<Choice> Player::output_devices() const {
    rust::Vec<Choice> devices;
    devices.push_back(Choice{out(std::string_view{}), out(app::tr("System default"))});
    const std::string chosen = impl_->settings->rawValue("outputDeviceId");
    bool              found  = chosen.empty();
    for (const DeviceInfo& device : enumerateOutputDevices()) {
        found = found || device.id == chosen;
        devices.push_back(Choice{
            out(device.id),
            out(device.isDefault ? app::trf("%s (current default)", device.name) : device.name)});
    }
    if (!found) {
        // Chosen once and not here now: still the choice, and it says so.
        const std::string name = impl_->settings->rawValue("outputDeviceName");
        devices.push_back(Choice{
            out(chosen), out(app::trf("%s (not connected)", name.empty() ? chosen : name))});
    }
    return devices;
}

void Player::set_output_device(rust::Str id) {
    const std::string wanted = text(id);
    std::string       name;
    for (const DeviceInfo& device : enumerateOutputDevices()) {
        if (device.id == wanted) {
            name = device.name;
        }
    }
    if (!wanted.empty() && name.empty()) {
        // The one that is not connected: its name is the one already kept.
        name = impl_->settings->rawValue("outputDeviceName");
    }
    impl_->settings->setRawValue("outputDeviceId", wanted);
    impl_->settings->setRawValue("outputDeviceName", wanted.empty() ? std::string{} : name);
    impl_->session->settingChanged("outputDeviceId");
}

AccountState Player::listenbrainz_state() const {
    AccountState              state;
    app::ListenBrainzAccount* account   = impl_->session->listenBrainz();
    Scrobbler*                scrobbler = impl_->session->listenBrainzScrobbler();
    if (account == nullptr || scrobbler == nullptr) {
        return state;
    }
    state.present = true;
    const bool  built = account->usable();
    std::string problem;
    const bool  store   = app::LastFmAccount::storeAvailable(&problem);
    const auto  session = scrobbler->session();
    state.ready     = built && store;
    state.working   = account->connecting();
    state.connected = session.connected();

    std::string words;
    if (!built) {
        words = account->unavailableReason();
    } else if (!store) {
        words = problem.empty()
                    ? app::tr("The system password store is not available, so a ListenBrainz token "
                              "cannot be kept.")
                    : problem;
    } else if (state.working) {
        words = app::tr("Checking the token with ListenBrainz...");
    } else if (!impl_->listenBrainzMessage.empty()) {
        words = impl_->listenBrainzMessage;
    } else if (session.connected()) {
        words = app::trf("Connected as %s.", session.username);
    } else {
        words = app::tr("Not connected. Paste the user token from your ListenBrainz settings page "
                        "and press Connect.");
    }
    if (const std::size_t waiting = scrobbler->pending(); waiting > 0) {
        words += "\n";
        words += app::fmt(
            app::trn("%zu play waiting to be sent.", "%zu plays waiting to be sent.", waiting),
            waiting);
    }
    state.text = out(words);
    return state;
}

void Player::listenbrainz_connect(rust::Str token) {
    Impl&                     impl      = *impl_;
    app::ListenBrainzAccount* account   = impl.session->listenBrainz();
    Scrobbler*                scrobbler = impl.session->listenBrainzScrobbler();
    if (account == nullptr || scrobbler == nullptr) {
        return;
    }
    impl.listenBrainzMessage.clear();
    // Both handlers arrive through the sink's queue, on the interface's
    // thread, and the account they belong to dies with the session -- which
    // the Impl they capture outlives.
    app::ListenBrainzAccount::ConnectHandlers handlers;
    handlers.connected = [&impl, scrobbler](const Scrobbler::Session& session) {
        scrobbler->setSession(session);
        impl.settings->setEnableListenBrainz(true);
        impl.session->settingChanged("enableListenBrainz");
        impl.sink->accounts_changed();
    };
    handlers.failed = [&impl](const std::string& message) {
        impl.listenBrainzMessage = message;
        impl.sink->accounts_changed();
    };
    Sink* to = &*impl.sink;
    account->connect(
        text(token),
        [to](std::function<void()> work) { to->post(std::make_unique<Task>(std::move(work))); },
        std::move(handlers));
}

void Player::listenbrainz_forget() {
    app::ListenBrainzAccount* account   = impl_->session->listenBrainz();
    Scrobbler*                scrobbler = impl_->session->listenBrainzScrobbler();
    if (account == nullptr || scrobbler == nullptr) {
        return;
    }
    impl_->listenBrainzMessage.clear();
    account->forget();
    scrobbler->setSession({});
}

RemoteState Player::remote_state() const {
    RemoteState       state;
    const Settings&   settings = *impl_->settings;
    const bool        built    = remote::remoteServerAvailable();
    std::string       problem;
    // Not asked for in a rehearsal: the answer would be the real desktop's
    // password store, which a test has no business touching.
    const bool store = !impl_->rehearsal && app::RemoteToken::storeAvailable(&problem);
    state.ready      = built && store;

    std::string words;
    if (!built) {
        words = app::tr("This build has no remote-control server.");
    } else if (!store) {
        words = problem.empty() ? app::tr("The system password store is not available, so an access "
                                          "token cannot be kept safely.")
                                : problem;
    } else {
        state.token = out(app::RemoteToken::load());
        if (!settings.RemoteEnable()) {
            words = app::tr("Off. Nothing is listening.");
        } else {
            const std::string address = settings.rawValue("remoteAddress");
            const std::string where =
                "http://" + (address == "0.0.0.0" ? std::string("<this computer>") : address) + ":" +
                settings.rawValue("remotePort");
            words = app::trf("Listening on %s -- open %s/v1/docs in a browser to try it.", where, where);
            if (settings.rawValue("remoteLoopbackNoToken") == "true") {
                words += "\n\n";
                words += app::tr("Programs on this computer are connecting without the token.");
            }
            if (address == "0.0.0.0") {
                words += "\n\n";
                words += app::tr("Reachable from other machines. The connection is not encrypted and "
                                 "the access token is sent with every request, so use this on a "
                                 "network you trust.");
            }
        }
    }
    state.text = out(words);
    return state;
}

void Player::remote_regenerate() {
    if (impl_->rehearsal) {
        return;
    }
    static_cast<void>(app::RemoteToken::regenerate());
    impl_->session->settingChanged("remoteEnable");
}

// --- the visualisers -------------------------------------------------------------

void Player::visuals_tick(std::uint32_t which, double elapsed, bool playing, std::int32_t width) {
    Impl::Visuals&  v        = impl_->visuals;
    const Settings& settings = *impl_->settings;
    AudioTap&       tap      = impl_->session->playback().tap();
    // The rate is the device's, and it is not known until one has been
    // negotiated -- which happens when a track starts.
    v.setSampleRate(impl_->session->playback().sampleRate());

    if ((which & Impl::Visuals::kSpectrum) != 0U) {
        const app::SpectrumChannels channels =
            app::spectrumChannelsFromKey(settings.SpectrumChannels());
        if (channels != v.spectrumChannels) {
            v.spectrumChannels = channels;
            for (SpectrumAnalyzer& analyzer : v.analyzers) {
                analyzer.reset();
            }
        }
        const SpectrumAnalyzer::Mode mode = settings.SpectrumFreqMode()
                                                ? SpectrumAnalyzer::Mode::Frequencies
                                                : SpectrumAnalyzer::Mode::NoteBands;
        const double floorDb = settings.SpectrumFloorDb();
        for (SpectrumAnalyzer& analyzer : v.analyzers) {
            if (analyzer.floorDb() != floorDb) {
                analyzer.setFloorDb(floorDb);
            }
            if (analyzer.mode() != mode) {
                analyzer.setMode(mode);
            }
            if (mode == SpectrumAnalyzer::Mode::Frequencies) {
                analyzer.setFrequencyBandCount(static_cast<std::size_t>(
                    std::max(1, width / Impl::Visuals::kFrequencyBarPitch)));
            }
        }
        if (playing) {
            const bool    both  = app::stereo(channels);
            const TapLane first = (channels == app::SpectrumChannels::Mono)    ? TapLane::Mono
                                  : (channels == app::SpectrumChannels::Right) ? TapLane::Right
                                                                               : TapLane::Left;
            if (v.spectrumCursor.read(tap, elapsed, v.windows[0].data(), v.windows[0].size(),
                                      first) &&
                (!both || v.spectrumCursor.readAgain(tap, v.windows[1].data(),
                                                     v.windows[1].size(), TapLane::Right))) {
                v.analyzers[0].analyze(v.windows[0].data(), v.windows[0].size());
                if (both) {
                    v.analyzers[1].analyze(v.windows[1].data(), v.windows[1].size());
                }
            }
        }
    }

    if ((which & Impl::Visuals::kScope) != 0U && playing && v.sampleRate > 0.0) {
        const int         windowMs = std::clamp(settings.ScopeWindowMs(), 5, 100);
        const auto        window   = static_cast<std::size_t>(std::lround(v.sampleRate * windowMs / 1000.0));
        const std::size_t granularity = tap.writeGranularity();
        const std::size_t room =
            tap.capacity() > granularity + Impl::Visuals::kTapMargin
                ? tap.capacity() - granularity - Impl::Visuals::kTapMargin
                : tap.capacity() / 2;
        // Twice the window, so that the trigger has somewhere to look for a
        // crossing and still leave a whole window after it.
        const std::size_t fetch = std::min(2 * window, room);
        if (fetch >= 2) {
            v.mono.resize(fetch);
            v.left.resize(fetch);
            v.right.resize(fetch);
            if (v.scopeCursor.read(tap, elapsed, v.mono.data(), fetch, TapLane::Mono) &&
                v.scopeCursor.readAgain(tap, v.left.data(), fetch, TapLane::Left) &&
                v.scopeCursor.readAgain(tap, v.right.data(), fetch, TapLane::Right)) {
                const std::size_t shown = std::min(window, fetch / 2);
                v.traceFrames           = shown;
                v.traceStart = settings.ScopeTrigger()
                                   ? triggerOffset(std::span<const float>{v.mono}, shown)
                                   : fetch - shown;
                v.haveTrace = shown > 0;
            }
        }
    }

    if ((which & Impl::Visuals::kMeter) != 0U) {
        v.meter.update(tap, elapsed, v.sampleRate > 0.0 ? v.sampleRate : 44100.0, playing);
    }
    if ((which & Impl::Visuals::kInspectorMeter) != 0U) {
        v.inspectorMeter.update(tap, elapsed, v.sampleRate > 0.0 ? v.sampleRate : 44100.0,
                                playing);
    }

    if ((which & Impl::Visuals::kEnvelope) != 0U && playing && v.sampleRate > 0.0) {
        const auto count = static_cast<std::size_t>(elapsed * v.sampleRate);
        if (count > 0) {
            v.scratch.resize(count);
            if (v.envelopeCursor.read(tap, elapsed, v.scratch.data(), count, TapLane::Mono)) {
                v.envelope.push(v.scratch.data(), count);
            } else {
                v.envelope.pushSilence(count);
            }
        }
    }
}

void Player::visuals_reset(std::uint32_t which) {
    Impl::Visuals& v = impl_->visuals;
    if ((which & Impl::Visuals::kSpectrum) != 0U) {
        for (SpectrumAnalyzer& analyzer : v.analyzers) {
            analyzer.reset();
        }
        v.spectrumCursor.reset();
    }
    if ((which & Impl::Visuals::kScope) != 0U) {
        v.haveTrace = false;
        v.scopeCursor.reset();
    }
    if ((which & Impl::Visuals::kEnvelope) != 0U) {
        v.envelopeCursor.reset();
    }
}

SpectrumFrame Player::spectrum_frame() const {
    const Impl::Visuals& v        = impl_->visuals;
    const Settings&      settings = *impl_->settings;
    SpectrumFrame        frame;
    frame.channels    = static_cast<std::int32_t>(v.spectrumChannels);
    frame.floor_db    = v.analyzers[0].floorDb();
    frame.show_peaks  = settings.SpectrumShowPeaks();
    frame.bar_colour  = out(settings.SpectrumBarColor());
    frame.peak_colour = out(settings.SpectrumDotColor());
    const auto copy = [](const std::vector<float>& from, rust::Vec<float>& to) {
        to.reserve(from.size());
        for (const float value : from) {
            to.push_back(value);
        }
    };
    copy(v.analyzers[0].bands(), frame.bands);
    copy(v.analyzers[0].peaks(), frame.peaks);
    if (app::stereo(v.spectrumChannels)) {
        copy(v.analyzers[1].bands(), frame.right_bands);
        copy(v.analyzers[1].peaks(), frame.right_peaks);
    }
    return frame;
}

ScopeFrame Player::scope_frame(std::size_t columns) {
    Impl::Visuals&  v        = impl_->visuals;
    const Settings& settings = *impl_->settings;
    ScopeFrame      frame;
    const app::ScopeChannels channels = app::scopeChannelsFromKey(settings.ScopeChannels());
    frame.channels   = static_cast<std::int32_t>(channels);
    frame.colour     = out(settings.ScopeColor());
    frame.background = out(settings.ScopeBackgroundColor());
    frame.stroke     = std::clamp(settings.ScopeStrokeWidth(), 0.5, 6.0);
    frame.fill       = settings.ScopeFill();
    frame.frame_rate = std::clamp(settings.ScopeFrameRate(), 15, 120);
    if (!v.haveTrace || columns == 0) {
        return frame;
    }
    frame.frames = v.traceFrames;
    const auto gain  = static_cast<float>(std::clamp(settings.ScopeGain(), 0.25, 8.0));
    const auto scale = settings.ScopeLogScale() ? ScopeScale::Logarithmic : ScopeScale::Linear;
    const auto fold  = [&](const std::vector<float>& lane, rust::Vec<float>& to) {
        v.columns.resize(columns);
        foldForDisplay(std::span<const float>{lane.data() + v.traceStart, v.traceFrames}, gain,
                       scale, v.columns);
        to.reserve(columns * 2);
        for (const auto& [low, high] : v.columns) {
            to.push_back(low);
            to.push_back(high);
        }
    };
    switch (channels) {
        case app::ScopeChannels::Mono:
            fold(v.mono, frame.trace);
            break;
        case app::ScopeChannels::Left:
            fold(v.left, frame.trace);
            break;
        case app::ScopeChannels::Right:
            fold(v.right, frame.trace);
            break;
        case app::ScopeChannels::Stacked:
        case app::ScopeChannels::Overlaid:
            fold(v.left, frame.trace);
            fold(v.right, frame.second);
            break;
    }
    return frame;
}

MeterFrame Player::meter_frame(bool inspector) const {
    const auto fraction = [](double decibels) {
        return static_cast<float>(
            std::clamp((decibels - LevelMeter::kFloor) / -LevelMeter::kFloor, 0.0, 1.0));
    };
    const auto channel = [&](const LevelMeter::Channel& from) {
        MeterChannel to;
        to.peak    = fraction(from.peak);
        to.rms     = fraction(from.rms);
        to.hold    = fraction(from.hold);
        to.holding = from.hold > LevelMeter::kFloor;
        to.clipped = from.clipped;
        to.peak_db = from.peak;
        return to;
    };
    MeterFrame frame;
    const LevelMeter& meter = inspector ? impl_->visuals.inspectorMeter : impl_->visuals.meter;
    frame.left  = channel(meter.left());
    frame.right = channel(meter.right());
    return frame;
}

void Player::meter_clear_clip(bool inspector) {
    (inspector ? impl_->visuals.inspectorMeter : impl_->visuals.meter).clearClip();
}

rust::Vec<float> Player::envelope_frame() const {
    const EnvelopeHistory& history = impl_->visuals.envelope;
    rust::Vec<float>       columns;
    columns.reserve(history.size() * 2);
    for (std::size_t i = 0; i < history.size(); ++i) {
        const EnvelopeHistory::Column& column = history.at(i);
        columns.push_back(std::clamp(column.low, -1.0F, 1.0F));
        columns.push_back(std::clamp(column.high, -1.0F, 1.0F));
    }
    return columns;
}

SignalChain Player::signal_chain() const {
    const SignalReport     report = impl_->session->playback().signalReport();
    const app::SignalChain chain  = app::describeSignal(report);
    SignalChain            view;
    view.active  = chain.active;
    view.paused  = report.paused;
    view.summary = out(chain.summary);
    for (const std::string& line : chain.live) {
        view.live.push_back(out(line));
    }
    for (const app::SignalStage& stage : chain.stages) {
        view.stages.push_back(SignalStage{out(stage.name), out(stage.detail),
                                          static_cast<std::int32_t>(stage.state)});
    }
    return view;
}

// --- the SC-55's front panel -----------------------------------------------------

#ifdef XPCOG_HAVE_SC55_PANEL

std::uint32_t sc55_width() { return lcd_background_width; }
std::uint32_t sc55_height() { return lcd_background_height; }

std::int32_t Player::sc55_render(rust::Slice<const std::uint8_t> background,
                                 rust::Vec<std::uint8_t>&        out) {
    Impl& impl = *impl_;
    if (impl.panelBackground.empty()) {
        if (background.size() != static_cast<std::size_t>(lcd_background_size) * sizeof(std::uint32_t)) {
            return -1;
        }
        impl.panelBackground.resize(lcd_background_size);
        std::memcpy(impl.panelBackground.data(), background.data(), background.size());
        impl.panelBuffer.assign(lcd_buffer_size, 0);
    }
    // A lookup, not a drain: what did the panel look like at the moment now
    // being heard. See PanelFeed::stateAt().
    const std::optional<PanelFrame> draw =
        PanelFeed::instance().stateAt(impl.session->playback().position());
    if (!draw) {
        // An empty panel has two completely different causes and they look
        // the same, so the answer says which.
        return PanelFeed::instance().producing() ? 1 : 0;
    }
    if (draw->state.size() != sc55_lcd_state_size()) {
        return 1;
    }
    sc55_lcd_render_screen(impl.panelBackground.data(), impl.panelBuffer.data(),
                           draw->state.data(), draw->state.size());

    // The emulator writes R, G, B into the low bytes of each word of a buffer
    // 1024 words wide whatever the panel's real size is. What is wanted is
    // the visible columns, as B, G, R and an alpha that the emulator's fourth
    // byte is not.
    const std::size_t width  = lcd_background_width;
    const std::size_t height = lcd_background_height;
    out.clear();
    out.reserve(width * height * 4);
    for (std::size_t row = 0; row < height; ++row) {
        const std::uint32_t* words = impl.panelBuffer.data() + (row * lcd_width_max);
        for (std::size_t column = 0; column < width; ++column) {
            const std::uint32_t word = words[column];
            out.push_back(static_cast<std::uint8_t>((word >> 16U) & 0xFFU));
            out.push_back(static_cast<std::uint8_t>((word >> 8U) & 0xFFU));
            out.push_back(static_cast<std::uint8_t>(word & 0xFFU));
            out.push_back(0xFF);
        }
    }
    return 2;
}

#else

std::uint32_t sc55_width() { return 0; }
std::uint32_t sc55_height() { return 0; }

std::int32_t Player::sc55_render(rust::Slice<const std::uint8_t>, rust::Vec<std::uint8_t>&) {
    return -1;
}

#endif

// --- the playlist on screen ------------------------------------------------------

std::size_t Player::row_count() const { return impl_->session->view().rowCount(); }

rust::String Player::cell_text(std::size_t row, std::int32_t column) const {
    const PlaylistView& view = impl_->session->view();
    if (row >= view.rowCount() || column < 0 ||
        column >= static_cast<std::int32_t>(PlaylistView::Column::Count)) {
        return {};
    }
    return out(view.text(row, static_cast<PlaylistView::Column>(column)));
}

std::uint64_t Player::track_at(std::size_t row) const {
    const PlaylistView& view = impl_->session->view();
    return row < view.rowCount() ? view.trackAt(row) : kInvalidTrackId;
}

std::int64_t Player::row_for_track(std::uint64_t id) const {
    const std::optional<std::size_t> row = impl_->session->view().rowForTrack(id);
    return row ? static_cast<std::int64_t>(*row) : -1;
}

std::uint8_t Player::row_flags(std::size_t row) const {
    const PlaylistView&  view  = impl_->session->view();
    const PlaylistEntry* entry = row < view.rowCount() ? view.entryAt(row) : nullptr;
    if (entry == nullptr) {
        return 0;
    }
    std::uint8_t flags = 0;
    if (entry->id == impl_->session->currentTrack()) {
        flags |= 1U;
    }
    if (entry->queued()) {
        flags |= 2U;
    }
    if (entry->stopAfter) {
        flags |= 4U;
    }
    if (entry->error) {
        flags |= 8U;
    }
    return flags;
}

void Player::set_filter(rust::Str needle) { impl_->session->view().setFilter(text(needle)); }

rust::String Player::filter() const { return out(impl_->session->view().filter()); }

void Player::set_sort(std::int32_t column, bool ascending) {
    const std::int32_t count = static_cast<std::int32_t>(PlaylistView::Column::Count);
    impl_->session->view().setSort(
        static_cast<PlaylistView::Column>(std::clamp(column, 0, count)), ascending);
}

std::int32_t Player::sort_column() const {
    return static_cast<std::int32_t>(impl_->session->view().sortColumn());
}

bool Player::sort_ascending() const { return impl_->session->view().sortAscending(); }

void Player::add_urls(rust::Slice<const rust::String> urls, std::int64_t atRow) {
    std::vector<Url> parsed;
    parsed.reserve(urls.size());
    for (const rust::String& url : urls) {
        if (std::optional<Url> one = Url::parse(std::string(url))) {
            parsed.push_back(std::move(*one));
        }
    }
    if (!parsed.empty()) {
        impl_->session->addUrls(parsed, static_cast<int>(atRow));
    }
}

void Player::add_paths(rust::Slice<const rust::String> paths, std::int64_t atRow) {
    std::vector<Url> urls;
    urls.reserve(paths.size());
    for (const rust::String& path : paths) {
        urls.push_back(Url::fromLocalPath(pathFromUtf8(std::string(path))));
    }
    if (!urls.empty()) {
        impl_->session->addUrls(urls, static_cast<int>(atRow));
    }
}

void Player::move_tracks(rust::Slice<const std::uint64_t> ids, std::uint64_t anchor) {
    impl_->session->commands().move(tracks(ids), anchor);
}

void Player::trash_tracks(rust::Slice<const std::uint64_t> ids) {
    impl_->session->trashTracks(tracks(ids));
}

std::size_t Player::local_file_count(rust::Slice<const std::uint64_t> ids) const {
    std::size_t count = 0;
    for (const std::uint64_t id : ids) {
        const PlaylistEntry* entry = impl_->session->playlists().find(id);
        if (entry != nullptr && entry->url.localPath().has_value()) {
            ++count;
        }
    }
    return count;
}

// --- the set of playlists --------------------------------------------------------

rust::Vec<PlaylistTab> Player::playlist_tabs() const {
    const PlaylistSet&     playlists = impl_->session->playlists();
    rust::Vec<PlaylistTab> tabs;
    tabs.reserve(playlists.size());
    for (std::size_t i = 0; i < playlists.size(); ++i) {
        const PlaylistSet::Id id = playlists.at(i).id;
        tabs.push_back(PlaylistTab{id, out(impl_->session->playlistTitle(id)),
                                   id == playlists.shownId(), id == playlists.playingId()});
    }
    return tabs;
}

void Player::show_playlist(std::int64_t id) { impl_->session->playlists().show(id); }

void Player::delete_playlist(std::int64_t id) { impl_->session->deletePlaylist(id); }

void Player::rename_playlist(std::int64_t id, rust::Str name) {
    if (!name.empty()) {
        static_cast<void>(impl_->session->playlists().rename(id, text(name)));
    }
}

void Player::move_playlist(std::int64_t id, std::size_t position) {
    static_cast<void>(impl_->session->playlists().move(id, position));
}

void Player::add_to_playlist(rust::Slice<const std::uint64_t> ids, std::int64_t target) {
    impl_->session->addToPlaylist(tracks(ids), target);
}

std::size_t Player::playlist_track_count(std::int64_t id) const {
    const Playlist* list = impl_->session->playlists().playlist(id);
    return list != nullptr ? list->size() : 0;
}

bool Player::save_playlist(rust::Str path, rust::Slice<const std::uint64_t> selection) {
    const std::vector<TrackId> ids = tracks(selection);
    return impl_->session->savePlaylist(pathFromUtf8(text(path)), ids.empty() ? nullptr : &ids);
}

// --- scans and the status line -----------------------------------------------------

bool Player::scanning() const { return impl_->session->scanning(); }

void Player::cancel_scans() { impl_->session->cancelScans(); }

rust::String Player::last_status() const { return out(impl_->session->lastStatus()); }

rust::String Player::status_summary() const { return out(impl_->session->statusSummary()); }

// --- settings --------------------------------------------------------------------

rust::String Player::setting(rust::Str key) const {
    return out(impl_->settings->rawValue(std::string_view(key.data(), key.size())));
}

void Player::set_setting(rust::Str key, rust::Str value) {
    const std::string name = text(key);
    impl_->settings->setRawValue(name, std::string_view(value.data(), value.size()));
    impl_->session->settingChanged(name);
}

void Player::set_state(rust::Str key, rust::Str value) {
    impl_->settings->setRawValue(std::string_view(key.data(), key.size()),
                                 std::string_view(value.data(), value.size()));
}

// --- files -----------------------------------------------------------------------

rust::Vec<rust::String> Player::audio_extensions() const {
    rust::Vec<rust::String> extensions;
    for (const std::string& extension : impl_->registry->allExtensions()) {
        extensions.push_back(out(extension));
    }
    return extensions;
}

// --- what needs no player ----------------------------------------------------------

rust::String desktop_id() { return out(std::string_view(XPCOG_DESKTOP_ID)); }
rust::String version_string() { return out(kVersionString); }

rust::String version_banner() { return out(versionBanner()); }

rust::String tr(rust::Str msgid) { return out(app::tr(text(msgid).c_str())); }

rust::String trn(rust::Str singular, rust::Str plural, std::size_t n) {
    return out(app::trn(text(singular).c_str(), text(plural).c_str(), n));
}

CommandIds command_ids() {
    CommandIds ids{};
    ids.file_open = CommandId::FileOpen;
    ids.file_open_folder = CommandId::FileOpenFolder;
    ids.file_open_url = CommandId::FileOpenUrl;
    ids.file_save_playlist = CommandId::FileSavePlaylist;
    ids.file_preferences = CommandId::FilePreferences;
    ids.file_quit = CommandId::FileQuit;
    ids.file_new_playlist = CommandId::FileNewPlaylist;
    ids.file_new_playlist_from_selection = CommandId::FileNewPlaylistFromSelection;
    ids.file_rename_playlist = CommandId::FileRenamePlaylist;
    ids.file_delete_playlist = CommandId::FileDeletePlaylist;
    ids.edit_undo = CommandId::EditUndo;
    ids.edit_redo = CommandId::EditRedo;
    ids.edit_select_all = CommandId::EditSelectAll;
    ids.edit_remove = CommandId::EditRemove;
    ids.edit_randomize = CommandId::EditRandomize;
    ids.edit_scroll_to_current = CommandId::EditScrollToCurrent;
    ids.playback_play_pause = CommandId::PlaybackPlayPause;
    ids.playback_stop = CommandId::PlaybackStop;
    ids.playback_next = CommandId::PlaybackNext;
    ids.playback_previous = CommandId::PlaybackPrevious;
    ids.playback_enqueue = CommandId::PlaybackEnqueue;
    ids.view_file_tree = CommandId::ViewFileTree;
    ids.view_file_tree_root = CommandId::ViewFileTreeRoot;
    ids.view_spectrum = CommandId::ViewSpectrum;
    ids.view_oscilloscope = CommandId::ViewOscilloscope;
    ids.view_waveform = CommandId::ViewWaveform;
    ids.view_equalizer = CommandId::ViewEqualizer;
    ids.view_speed = CommandId::ViewSpeed;
    ids.view_info = CommandId::ViewInfo;
    ids.view_lyrics = CommandId::ViewLyrics;
    ids.view_timed_lyrics = CommandId::ViewTimedLyrics;
    ids.view_sc55_panel = CommandId::ViewSc55Panel;
    ids.view_dock_panes = CommandId::ViewDockPanes;
    ids.view_mini_player = CommandId::ViewMiniPlayer;
    ids.view_vu_meter = CommandId::ViewVuMeter;
    ids.view_envelope = CommandId::ViewEnvelope;
    ids.view_signal_inspector = CommandId::ViewSignalInspector;
    ids.view_next_playlist = CommandId::ViewNextPlaylist;
    ids.view_previous_playlist = CommandId::ViewPreviousPlaylist;
    ids.playlist_save_selection = CommandId::PlaylistSaveSelection;
    ids.playlist_trash = CommandId::PlaylistTrash;
    ids.playlist_edit_tags = CommandId::PlaylistEditTags;
    ids.help_about = CommandId::HelpAbout;
    return ids;
}

rust::Vec<MenuEntry> menu_layout() { return flatten(app::menuLayout()); }

rust::Vec<MenuEntry> playlist_menu_layout() { return flatten(app::playlistMenuLayout()); }

rust::String command_label(std::int32_t id) {
    return out(app::commandLabel(static_cast<CommandId>(id)));
}

rust::String column_heading(std::int32_t column) {
    if (column < 0 || column >= static_cast<std::int32_t>(PlaylistView::Column::Count)) {
        return {};
    }
    // core has no catalogue, so the heading comes out in English and is looked
    // up here; see PlaylistView::heading().
    const std::string heading(PlaylistView::heading(static_cast<PlaylistView::Column>(column)));
    return heading.empty() ? rust::String() : out(app::tr(heading.c_str()));
}

rust::String format_clock(double seconds) { return out(app::formatClock(seconds)); }

std::uint32_t tick_interval_ms() {
    return static_cast<std::uint32_t>(app::PlaybackController::kTickIntervalMs);
}

}  // namespace xpcog::bridge
