#include "Session.hpp"

#include "LastFmAccount.hpp"
#include "ListenBrainzAccount.hpp"
#include "RemoteToken.hpp"
#include "TrackText.hpp"
#include "Translations.hpp"

#include "xpcog/core/FilePath.hpp"
#include "xpcog/core/audio/EqualizerPresets.hpp"
#include "xpcog/core/library/PlaylistFile.hpp"
#include "xpcog/core/library/Scanner.hpp"
#include "xpcog/core/scrobble/LastFmClient.hpp"
#include "xpcog/core/scrobble/ListenBrainzClient.hpp"
#include "xpcog/platform/FileManager.hpp"
#include "xpcog/platform/SettingsStore.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <exception>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace xpcog::app {
namespace {

/// The wall clock, in the units the library stores dates in.
[[nodiscard]] std::int64_t unixNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/// What the status line says while a scan is running.
///
/// The two passes have two different things worth saying. While the scan is
/// still finding files there is no total to count against, and the names go past
/// far faster than the eye follows, so the folder they are in is what says how
/// far through a library the walk has got. Once it is reading tags the file
/// itself is the slow thing -- a decoder stuck on one track is the case this is
/// most worth having -- and the count is real.
[[nodiscard]] std::string scanActivityText(const ScanTask::Activity& activity) {
    const std::string name = activity.url.fileName();

    if (activity.phase == Scanner::Phase::Finding) {
        std::string where = name;
        if (const auto path = activity.url.localPath(); path && path->has_parent_path()) {
            where = pathToUtf8(path->parent_path().filename());
        }
        if (where.empty()) {
            return tr("Looking for files\xE2\x80\xA6");
        }
        return trf("Looking for files in %s\xE2\x80\xA6", where);
    }

    if (activity.total > 0) {
        return trf("Reading %s \xE2\x80\x94 %d of %d", name, activity.done, activity.total);
    }
    return trf("Reading %s", name);
}

/// Whether two chapter lists are the same chapters: start, title and the
/// opaque identity, in start order. Ends are derived on write, so a reader's
/// and a writer's rounding of them is not a difference worth a rewrite.
[[nodiscard]] bool chaptersEqual(const ChapterList& a, const ChapterList& b) {
    if (a.size() != b.size()) {
        return false;
    }
    const auto byStart = [](const Chapter& x, const Chapter& y) { return x.startMs < y.startMs; };
    ChapterList    sa = a;
    ChapterList    sb = b;
    std::stable_sort(sa.begin(), sa.end(), byStart);
    std::stable_sort(sb.begin(), sb.end(), byStart);
    for (std::size_t i = 0; i < sa.size(); ++i) {
        if (sa[i].startMs != sb[i].startMs || sa[i].title != sb[i].title ||
            sa[i].id != sb[i].id) {
            return false;
        }
    }
    return true;
}

}  // namespace

// --- construction ---------------------------------------------------------

Session::Session(const PluginRegistry& registry, Settings& settings, Dispatcher dispatch,
                 Options options)
    : registry_(registry),
      settings_(settings),
      dispatch_(std::move(dispatch)),
      view_(playlists_.shown()),
      commands_(playlists_, undo_, nullptr) {
    playlists_.setRepeat(static_cast<RepeatMode>(settings_.RepeatMode()));
    playlists_.setShuffle(static_cast<ShuffleMode>(settings_.ShuffleMode()));
    playlists_.setStopAfterCurrent(settings_.AlwaysStopAfterCurrent());
    playlistsWatch_ = playlists_.observe(
        [this](const PlaylistSet::Change& change) { onPlaylistsChanged(change); });

    // pathFromUtf8, not the std::filesystem::path constructor: that one reads a
    // std::string through the active code page on Windows, so a listener whose
    // profile is under a name CP-1252 cannot spell would get a queue beside a
    // directory that does not exist. See core/include/xpcog/core/FilePath.hpp.
    const std::filesystem::path libraryFile =
        options.dataDirectory.empty()
            ? pathFromUtf8(platform::libraryDatabasePath())
            : pathFromUtf8(options.dataDirectory) / "library.db";
    dataDirectory_ = libraryFile.parent_path();
    const std::filesystem::path cacheDirectory = options.cacheDirectory.empty()
                                                     ? pathFromUtf8(platform::cacheDirectory())
                                                     : pathFromUtf8(options.cacheDirectory);

    library_ = std::make_unique<Library>();
    if (!library_->open(pathToUtf8(libraryFile))) {
        // A library that will not open is not fatal: the player still plays, it
        // just will not remember the playlist. Saying so once beats failing to
        // launch.
        setStatus(trf("Library unavailable: %s", library_->lastError()));
        library_.reset();
    }
    commands_.setLibrary(library_.get());

    playback_ = std::make_unique<PlaybackController>(registry_, playlists_, settings_,
                                                     dispatch_, std::move(options.makeOutput));

    wireScrobbling();
    wireLyrics();

    waveforms_ = std::make_unique<WaveformProvider>(
        registry_, WaveformCache{cacheDirectory / "waveforms"}, dispatch_);

    const auto observe = [this](auto& signal, auto handler) {
        subscriptions_.push_back(signal.connect(std::move(handler)));
    };

    observe(playback_->positionChanged,
            [this](double seconds, double duration) { onPositionChanged(seconds, duration); });
    observe(playback_->currentTrackChanged,
            [this](TrackId id) { onCurrentTrackChanged(id, ListenChange::Announced); });
    observe(playback_->playbackStateChanged,
            [this](bool playing, bool paused) { onPlaybackStateChanged(playing, paused); });
    observe(playback_->startPending, [this](TrackId id) {
        const PlaylistEntry* entry = playlists_.find(id);
        setStatus(entry != nullptr ? trf("Connecting to %s...", entry->title())
                                   : tr("Connecting..."));
    });
    // Already translated: PlaybackController is app-layer and publishes the
    // sentence it wants shown, not a code.
    observe(playback_->playbackFailed,
            [this](TrackId, const std::string& reason) { setStatus(reason); });
    observe(playback_->statusNote, [this](const std::string& note) { setStatus(note); });
    observe(playback_->trackMetadataChanged, [this](TrackId id) {
        // A stream renamed itself. The row redraws from the view's own
        // notification; what has to happen here is the desktop's card, the
        // scrobble and the title, all of which read the entry rather than the
        // change.
        if (id == currentTrack_) {
            onCurrentTrackChanged(id, ListenChange::NewSong);
        }
    });

    observe(waveforms_->updated(),
            [this](const Url& url, const std::shared_ptr<const WaveformSummary>& summary) {
                onWaveformUpdated(url, summary);
            });

    observe(undo_.changed, [this] { setStatus(statusSummary()); });
}

Session::~Session() {
    // The scan borrows the registry and the PluginCache, and the cache is a
    // member here, so the task has to go first -- otherwise its thread outlives
    // what it is reading from. ~ScanTask cancels and joins, so nothing is still
    // posting to the interface after this returns.
    scan_.reset();
    // The same for the waveform worker, which borrows the registry too.
    waveforms_.reset();
}

void Session::attachDesktop(void* nativeWindow) {
    media_   = platform::MediaIntegration::create(dispatch_, nativeWindow);
    taskbar_ = platform::TaskbarIntegration::create(nativeWindow);

    const auto observe = [this](auto& signal, auto handler) {
        subscriptions_.push_back(signal.connect(std::move(handler)));
    };

    // The media keys and the OS's now-playing widget drive the same commands
    // the buttons do, rather than reaching into the engine separately.
    observe(media_->playPauseRequested, [this] { playback_->playPause(); });
    observe(media_->playRequested, [this] {
        if (!playback_->playing() || playback_->paused()) {
            playback_->playPause();
        }
    });
    observe(media_->pauseRequested, [this] {
        if (playback_->playing() && !playback_->paused()) {
            playback_->playPause();
        }
    });
    observe(media_->stopRequested, [this] { playback_->stop(); });
    observe(media_->nextRequested, [this] { playback_->next(); });
    observe(media_->previousRequested, [this] { playback_->previous(); });
    observe(media_->seekRequested, [this](double seconds) { playback_->seek(seconds); });

    // MPRIS only, on Linux. The other two platforms never publish these, so
    // there is nothing to guard: a signal that is never sent costs a connection.
    observe(media_->raiseRequested, [this] { raiseRequested.publish(); });
    observe(media_->quitRequested, [this] { quitRequested.publish(); });
    observe(media_->volumeRequested, [this](float gain) {
        // Widened explicitly. MPRIS carries a float and setVolume() takes a
        // double, so the conversion happens either way; saying so is what keeps
        // -Wdouble-promotion quiet.
        const auto wide = static_cast<double>(gain);
        playback_->setVolume(wide);
        // And the frontend's slider, so the panel and the window cannot end up
        // showing different volumes.
        volumeChanged.publish(wide);
    });
    observe(media_->openUrlRequested, [this](const Url& url) { addUrls({url}); });
}

void Session::start() {
    // Before the load, which shows a playlist of its own and writes it down.
    const PlaylistSet::Id shown = settings_.ShownPlaylist();
    if (library_ && library_->loadPlaylists(playlists_)) {
        if (shown > 0 && playlists_.indexOf(shown)) {
            playlists_.show(shown);
        }
        setStatus(statusSummary());
        restorePlayback();
    }
    // Restoring the saved playlist is not an edit the user made, so it must not
    // be the first thing Undo offers to take back.
    undo_.clear();

    // Last, and after the playlist is loaded: a client that connects the instant
    // the port opens should find the player it is about to be told about, not an
    // empty one.
    applyRemoteSettings();
}

void Session::tick() { playback_->tick(); }

void Session::save() {
    // Where the current track had got to. A raw key rather than a settings.def
    // entry because it is this application's own state, like the window
    // geometry the frontend writes beside it -- Cog keeps the equivalent as a
    // Core Data attribute on the entry (`currentPosition`), which is not a
    // preference either.
    //
    // Which entry it belongs to needs no recording: the library already marks
    // the current one, and loadPlaylist restores it.
    settings_.setRawValue("xpcog.playback.position", std::to_string(playback_->position()));

    if (library_ && !library_->savePlaylists(playlists_)) {
        // Worth saying, but not worth refusing to close over.
        setStatus(trf("Could not save the playlist: %s", library_->lastError()));
    }
    settings_.sync();
    saved_ = true;
}

void Session::setStatus(std::string text) {
    lastStatus_ = std::move(text);
    status.publish(lastStatus_);
}

void Session::onPlaylistsChanged(const PlaylistSet::Change& change) {
    using Kind = PlaylistSet::Change::Kind;

    if (change.kind == Kind::Removed) {
        parkedUndo_.erase(change.id);
    }

    if (change.kind == Kind::Shown) {
        view_.setPlaylist(playlists_.shown());
        if (change.id != undoOwner_) {
            UndoStack::Contents incoming;
            if (const auto parked = parkedUndo_.find(change.id); parked != parkedUndo_.end()) {
                incoming = std::move(parked->second);
                parkedUndo_.erase(parked);
            }
            undo_.exchange(incoming);
            parkedUndo_[undoOwner_] = std::move(incoming);
            undoOwner_              = change.id;
        }
        settings_.setShownPlaylist(static_cast<int>(change.id));
        setStatus(statusSummary());
    }

    playlistsChanged.publish();
}

PlaylistSet::Id Session::newPlaylist(const std::vector<TrackId>& tracks) {
    // The lowest number no playlist is using, as a person would pick.
    std::size_t number = playlists_.size() + 1;
    const auto  taken  = [this](const std::string& name) {
        for (std::size_t i = 0; i < playlists_.size(); ++i) {
            if (playlists_.at(i).name == name) {
                return true;
            }
        }
        return false;
    };
    std::string name = trf("Playlist %zu", number);
    while (taken(name)) {
        name = trf("Playlist %zu", ++number);
    }

    const PlaylistSet::Id id = playlists_.add(std::move(name));
    addToPlaylist(tracks, id);
    playlists_.show(id);
    return id;
}

void Session::deletePlaylist(PlaylistSet::Id id) {
    if (playlists_.size() <= 1 || !playlists_.indexOf(id)) {
        return;
    }
    if (id == playlists_.playingId()) {
        playback_->stop();
    }
    static_cast<void>(playlists_.remove(id));
}

void Session::addToPlaylist(const std::vector<TrackId>& tracks, PlaylistSet::Id target) {
    Playlist* destination = playlists_.playlist(target);
    if (destination == nullptr) {
        return;
    }
    std::vector<PlaylistEntry> copies;
    copies.reserve(tracks.size());
    for (const TrackId id : tracks) {
        if (const PlaylistEntry* entry = playlists_.find(id); entry != nullptr) {
            PlaylistEntry copy   = *entry;
            copy.queuePosition   = -1;
            copy.shuffleIndex    = -1;
            copy.stopAfter       = false;
            copy.currentPosition = 0.0;
            copies.push_back(std::move(copy));
        }
    }
    if (!copies.empty()) {
        destination->insert(destination->size(), std::move(copies));
        parkedUndo_.erase(target);
    }
}

void Session::showPlaylistOffset(int offset) {
    const auto here = playlists_.indexOf(playlists_.shownId());
    if (!here) {
        return;
    }
    const auto count = static_cast<int>(playlists_.size());
    const int  next  = ((static_cast<int>(*here) + offset) % count + count) % count;
    playlists_.show(playlists_.at(static_cast<std::size_t>(next)).id);
}

void Session::showPlayingPlaylist() { playlists_.show(playlists_.playingId()); }

std::string Session::playlistTitle(PlaylistSet::Id id) const {
    if (const auto index = playlists_.indexOf(id)) {
        const std::string& name = playlists_.at(*index).name;
        if (!name.empty()) {
            return name;
        }
    }
    return tr("Playlist");
}

std::string Session::statusSummary() const {
    double total = 0.0;
    for (const PlaylistEntry& entry : playlists_.shown().entries()) {
        total += entry.duration();
    }
    const std::size_t count = playlists_.shown().size();
    return fmt(trn("%zu track \xE2\x80\x94 %s", "%zu tracks \xE2\x80\x94 %s", count), count,
               formatClock(total));
}

LyricsLookup* Session::lyricsLookup() noexcept {
    return settings_.EnableLrclib() ? lyricsLookup_.get() : nullptr;
}

// --- the scan queue ---------------------------------------------------------

void Session::addUrls(const std::vector<Url>& urls, int atRow) {
    if (urls.empty()) {
        return;
    }
    pendingScans_.push_back(ScanRequest{urls, atRow, /*reload=*/false, {}, playlists_.shownId()});
    pumpScanQueue();
}

void Session::openUrls(const std::vector<Url>& urls) {
    if (urls.empty()) {
        return;
    }
    ScanRequest request{urls, -1, /*reload=*/false, {}, playlists_.shownId()};
    request.play = true;
    pendingScans_.push_back(std::move(request));
    pumpScanQueue();
}

void Session::reloadTracks(const std::vector<TrackId>& ids) {
    std::vector<Url> urls;
    for (const TrackId id : ids) {
        if (const PlaylistEntry* entry = playlists_.find(id); entry != nullptr) {
            urls.push_back(entry->url);
        }
    }
    if (urls.empty()) {
        return;
    }
    // Through the same queue an added folder goes through, and that is not
    // incidental: the scans share one PluginCache, which is not synchronised, so
    // a reload starting while a folder scan runs is the race the queue exists to
    // prevent.
    pendingScans_.push_back(
        ScanRequest{std::move(urls), -1, /*reload=*/true, {}, playlists_.shownId()});
    pumpScanQueue();
}

void Session::cancelScans() {
    // Everything not yet started goes too: cancelling one folder of a dropped
    // batch and then watching the next one start is not what the button looks
    // like it does.
    pendingScans_.clear();
    if (scan_) {
        scan_->cancel();
    }
}

void Session::pumpScanQueue() {
    if (scan_ || pendingScans_.empty()) {
        return;
    }

    ScanRequest request = std::move(pendingScans_.front());
    pendingScans_.erase(pendingScans_.begin());

    // Remembered for the duration of this scan, so the progress and finish
    // handlers below can report to whoever started it over the API. Empty for a
    // scan the window started, and every use of it is guarded on that.
    scanJobId_ = request.jobId;

    // Before the inputs move into the task: the finish handler needs the
    // file whose rows the results replace.
    std::optional<Url> rebuildFile;
    if (request.rebuild && !request.inputs.empty()) {
        rebuildFile = request.inputs.front().withoutFragment();
    }

    // Read per scan rather than once, so unticking the box in Preferences
    // applies to the next folder added instead of the next launch.
    //
    // Cog skips .cue files while walking a folder when this is off
    // (PlaylistLoader.m:264-282), which is what stops a folder holding album.cue
    // beside album.flac from adding every track twice -- once through the cue
    // sheet and once as the whole file.
    Scanner::Options scanOptions;
    scanOptions.readCueSheets        = settings_.ReadCueSheetsInFolders();
    scanOptions.readPlaylists        = settings_.ReadPlaylistsInFolders();
    scanOptions.skipAppleDoubleFiles = settings_.SkipAppleDoubleFiles();

    scan_ = std::make_unique<ScanTask>(registry_, &cache_, std::move(request.inputs),
                                       dispatch_, scanOptions);

    subscriptions_.push_back(scan_->progress.connect([this](int done, int total) {
        if (!scanJobId_.empty()) {
            remoteJobs_.setRunning(scanJobId_, done, total);
        }
        // The same number on the taskbar button, which is what Cog puts on its
        // Dock tile -- its progress bar tracks PlaylistLoader, not the seek
        // position. Left alone while the total is still zero: a bar sitting at
        // zero reads as stalled, where no bar reads as "not started", which is
        // the truth.
        if (total > 0 && taskbar_) {
            taskbar_->setProgress(static_cast<double>(done) / total);
        }
        scanProgress.publish(done, total);
    }));

    subscriptions_.push_back(scan_->activity.connect([this](const ScanTask::Activity& activity) {
        setStatus(scanActivityText(activity));
    }));

    const int  atRow  = request.atRow;
    const PlaylistSet::Id target = request.playlist;
    const bool reload = request.reload;
    const bool play   = request.play;
    subscriptions_.push_back(scan_->finished.connect(
        [this, atRow, reload, rebuildFile, target, play](const std::vector<PlaylistEntry>& entries,
                                                   bool cancelled) {
            // The task owns the thread it is still returning from, so it cannot
            // be destroyed from inside its own callback. Handing it to the event
            // loop to drop is what deleteLater() was doing.
            auto* finished = scan_.release();
            dispatch_([finished] { delete finished; });

            if (taskbar_) {
                taskbar_->clearProgress();
            }
            scanFinished.publish();

            if (!scanJobId_.empty()) {
                // Reported before the entries are inserted, because
                // addScannedEntries can start another scan through the queue and
                // that overwrites scanJobId_.
                if (cancelled) {
                    remoteJobs_.fail(scanJobId_, "cancelled");
                } else {
                    remoteJobs_.finish(scanJobId_, entries.size());
                }
                scanJobId_.clear();
            }

            if (reload) {
                applyReloadedEntries(entries);
            } else if (rebuildFile) {
                rebuildRows(entries, *rebuildFile, cancelled, target);
            } else {
                addScannedEntries(entries, atRow, cancelled, target, play);
            }
            pumpScanQueue();
        }));

    scanStarted.publish();
    scan_->start();
}

void Session::addScannedEntries(std::vector<PlaylistEntry> entries, int atRow, bool cancelled,
                                PlaylistSet::Id target, bool play) {
    if (entries.empty()) {
        setStatus(cancelled ? tr("Nothing was added.") : tr("Nothing playable was found."));
        return;
    }

    // Opened: what the playlist already holds is played from where it is
    // rather than added again, and the first of what was opened plays.
    if (play) {
        const Url first = entries.front().url;
        Playlist* destination = playlists_.playlist(target);
        if (destination == nullptr) {
            destination = &playlists_.shown();
        }
        const auto held = [destination](const Url& url) {
            const auto& have = destination->entries();
            return std::find_if(have.begin(), have.end(),
                                [&url](const PlaylistEntry& entry) { return entry.url == url; });
        };
        std::erase_if(entries, [&](const PlaylistEntry& entry) {
            return held(entry.url) != destination->entries().end();
        });
        if (!entries.empty()) {
            addScannedEntries(std::move(entries), atRow, cancelled, target);
        }
        if (const auto found = held(first); found != destination->entries().end()) {
            playback_->playTrack(found->id);
        }
        return;
    }

    // Embedded covers go to the artwork table, which is content-addressed, and
    // leave a hash behind on the entry. Here because this is the first point at
    // which a scanned entry and the library are both in reach.
    //
    // The table exists precisely so an album's twelve tracks hold one copy of
    // their cover between them rather than twelve. A library with
    // high-resolution art persisted per track reached gigabytes, which was most
    // of what made saving and loading the playlist slow.
    if (library_) {
        const std::int64_t now = unixNow();
        for (PlaylistEntry& entry : entries) {
            static_cast<void>(library_->adoptArtwork(entry));

            // And the track's play count row, which is created here rather than
            // by the first play. "First seen" is the date the track entered the
            // library -- if nothing writes it until sixty seconds into a listen
            // then it names the wrong event, and a track added and never played
            // has no date at all.
            //
            // The count comes back the other way. A track re-added to the
            // playlist carries whatever has been counted against it, so its
            // history survives being removed and added again; the max is for
            // the Cog import, whose entries arrive already holding a tally that
            // the row may not have seen.
            if (const auto record = library_->noteFirstSeen(entry, now)) {
                entry.playCount = std::max(entry.playCount, record->count);
            }
        }
    }

    // The row a drop targeted may no longer exist: the scan took time and the
    // user could have edited the playlist meanwhile. insert() clamps, so this
    // lands at the end rather than nowhere.
    // Deleted while the scan ran, in which case what is on screen takes them.
    Playlist* destination = playlists_.playlist(target);
    if (destination == nullptr) {
        destination = &playlists_.shown();
        target      = playlists_.shownId();
    }
    const std::size_t where =
        (atRow >= 0) ? static_cast<std::size_t>(atRow) : destination->size();

    if (target == playlists_.shownId()) {
        commands_.insert(std::move(entries), where);
    } else {
        // Undo lives with what is on screen, and this is not. What that
        // playlist had parked described rows that no longer line up.
        destination->insert(where, std::move(entries));
        parkedUndo_.erase(target);
    }

    setStatus(statusSummary());
}

void Session::applyReloadedEntries(std::vector<PlaylistEntry> entries) {
    if (entries.empty()) {
        setStatus(tr("Nothing could be read."));
        return;
    }

    // Every copy: the same file in two playlists is the same tags.
    std::unordered_map<std::string, std::vector<TrackId>> byUrl;
    for (std::size_t list = 0; list < playlists_.size(); ++list) {
        for (const PlaylistEntry& entry : playlists_.at(list).playlist->entries()) {
            byUrl[entry.url.toString()].push_back(entry.id);
        }
    }

    std::size_t updated = 0;
    for (PlaylistEntry& fresh : entries) {
        const auto found = byUrl.find(fresh.url.toString());
        if (found == byUrl.end()) {
            // A cue sheet that has grown a track since it was added, or a file
            // whose container now expands differently. Adding it here would be a
            // reload that quietly lengthens the playlist, so it is dropped.
            continue;
        }

        if (library_) {
            static_cast<void>(library_->adoptArtwork(fresh));
        }

        for (const TrackId id : found->second) {
            playlists_.update(id, [&fresh](PlaylistEntry& entry) {
                // Everything a file can answer for is replaced; everything the
                // playlist knows and the file does not is kept. Getting this
                // backwards is not visible -- a reload that reset the play count and
                // dropped the track out of the queue would look like it had worked.
                const std::int64_t playCount     = entry.playCount;
                const double       position      = entry.currentPosition;
                const bool         stopAfter     = entry.stopAfter;
                const std::int64_t shuffleIndex  = entry.shuffleIndex;
                const std::int32_t queuePosition = entry.queuePosition;
                const Url          url           = entry.url;

                entry = fresh;

                entry.url             = url;
                entry.playCount       = playCount;
                entry.currentPosition = position;
                entry.stopAfter       = stopAfter;
                entry.shuffleIndex    = shuffleIndex;
                entry.queuePosition   = queuePosition;
            });

            if (library_) {
                if (const PlaylistEntry* entry = playlists_.find(id); entry != nullptr) {
                    static_cast<void>(library_->saveEntry(*entry));
                }
            }
        }
        ++updated;
    }

    tracksUpdated.publish();
    setStatus(fmt(trn("Re-read %zu track.", "Re-read %zu tracks.", updated), updated));
}

std::string Session::startRemoteScan(std::vector<std::string>   urls,
                                     std::optional<std::size_t> at) {
    std::vector<Url> inputs;
    inputs.reserve(urls.size());
    for (const std::string& text : urls) {
        // A URL or a plain path, which is what the CLI accepts too -- a client
        // that has a filename should not have to know how to spell it as a URL.
        if (std::optional<Url> url = Url::parse(text); url && !url->scheme().empty()) {
            inputs.push_back(*std::move(url));
        } else {
            inputs.push_back(Url::fromLocalPath(std::filesystem::path{text}));
        }
    }
    if (inputs.empty()) {
        return {};
    }

    const std::string jobId = remoteJobs_.start();

    ScanRequest request;
    request.inputs = std::move(inputs);
    request.atRow  = at ? static_cast<int>(*at) : -1;
    request.jobId  = jobId;
    request.playlist = playlists_.shownId();
    pendingScans_.push_back(std::move(request));
    pumpScanQueue();

    return jobId;
}

// --- the selection's commands -----------------------------------------------

bool Session::savePlaylist(const std::filesystem::path& path, const std::vector<TrackId>* selection) {
    // What is written, decided before anything else. Either way the order is
    // the view's rather than the playlist's -- the sort the listener applied,
    // and only the rows the filter leaves. Sorting is display-only and never
    // reaches Playlist, so the playlist's entries are still in the order the
    // tracks were added; a listener who sorts by album and saves wants the
    // file in album order.
    std::vector<PlaylistEntry> entries;
    if (selection != nullptr) {
        entries.reserve(selection->size());
        for (const TrackId id : *selection) {
            if (const PlaylistEntry* entry = playlists_.find(id); entry != nullptr) {
                entries.push_back(*entry);
            }
        }
    } else {
        entries = view_.visibleEntries();
    }

    const std::string extension = pathToUtf8Generic(path.extension());
    PlaylistFormat    format    = PlaylistFormat::M3u;
    if (extension == ".pls") {
        format = PlaylistFormat::Pls;
    } else if (extension == ".xspf") {
        format = PlaylistFormat::Xspf;
    }

    // The queue is translated from ids to positions, and that is a real
    // conversion: Playlist::queue() holds TrackIds, which are opaque and
    // permanent; writePlaylist wants indices into the entries it is handed,
    // because that is what Cog's XML stores and what readPlaylist gives back.
    // Positions in the list being written, not rows of the playlist: a queued
    // track the filter hid, or that the selection left out, is not in that
    // list, so it is dropped rather than left naming some other row.
    std::unordered_map<TrackId, std::size_t> written;
    written.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        written.emplace(entries[i].id, i);
    }
    std::vector<std::size_t> queuePositions;
    for (const TrackId id : playlists_.shown().queue()) {
        if (const auto found = written.find(id); found != written.end()) {
            queuePositions.push_back(found->second);
        }
    }

    // PlaylistFile writes text and the caller does the file I/O, which is what
    // keeps it testable without a filesystem. The destination goes in because
    // relative paths are written against it -- which is what makes a playlist
    // survive moving a music folder wholesale.
    const std::string text = writePlaylist(format, entries, queuePositions, Url::fromLocalPath(path));

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size()))) {
        return false;
    }

    // A selection save says how many it wrote, because that is the number the
    // listener is checking. A whole-playlist save says so only when the filter
    // left tracks out: writing what is shown is the point of the ordering
    // above, but it is also the one way this command can quietly write fewer
    // tracks than the listener thinks it has.
    const std::size_t total = playlists_.shown().size();
    if (selection != nullptr) {
        setStatus(fmt(trn("Playlist saved: %zu selected track.", "Playlist saved: %zu selected tracks.",
                          entries.size()),
                      entries.size()));
    } else if (entries.size() < total) {
        setStatus(trf("Playlist saved: %zu of %zu tracks, the rest hidden by the filter.",
                      entries.size(), total));
    } else {
        setStatus(tr("Playlist saved."));
    }
    return true;
}

void Session::trashTracks(const std::vector<TrackId>& ids) {
    std::vector<TrackId> trashed;
    trashed.reserve(ids.size());
    std::size_t failed = 0;
    for (const TrackId id : ids) {
        const PlaylistEntry* entry = playlists_.find(id);
        if (entry == nullptr) {
            continue;
        }
        const std::optional<std::filesystem::path> path = entry->url.localPath();
        if (!path) {
            continue;
        }
        if (platform::moveToTrash(*path)) {
            trashed.push_back(id);
        } else {
            // A read-only volume, a network share with no trash, or a file
            // already gone. The row stays, because the file did.
            ++failed;
        }
    }

    commands_.removeTrashed(std::move(trashed));

    if (failed > 0) {
        setStatus(fmt(trn("%zu file could not be moved to the trash.",
                          "%zu files could not be moved to the trash.", failed),
                      failed));
    } else {
        setStatus(statusSummary());
    }
}

std::optional<Url> Session::tagFileUrl(const Url& url) {
    if (!url.localPath()) {
        return std::nullopt;
    }
    if (url.fragment().empty()) {
        return url;
    }
    // A cue sheet's tracks -- a .cue's fragment, or an embedded sheet's
    // .flac#NN -- have no file of their own: their tags live in the sheet.
    // In this tree those are the only fragments on those extensions, so the
    // extension says it without opening anything (Cog probes the base file
    // for a cuesheet tag; the answer here is the same). Every other fragment
    // names a chapter of its file -- FFmpegContainer's "#N" -- and the file
    // is what an editor writes.
    const std::string extension = url.extension();
    if (extension == "cue" || extension == "flac") {
        return std::nullopt;
    }
    return url.withoutFragment();
}

std::vector<TagEditorSource> Session::tagEditorSources(const std::vector<TrackId>& ids) const {
    // The same gate editTags applies, run ahead of the dialog: a row whose
    // file the registry will not write has no editor to show. Deduplicated by
    // the file's URL string for the same reason editTags groups by it -- one
    // file, one set of rows, however many of its chapters are selected.
    std::vector<TagEditorSource>    sources;
    std::unordered_set<std::string> seen;
    for (const TrackId id : ids) {
        const PlaylistEntry* entry = playlists_.find(id);
        if (entry == nullptr) {
            continue;
        }
        const std::optional<Url> file = tagFileUrl(entry->url);
        if (!file || !seen.insert(file->toString()).second) {
            continue;
        }
        const MetadataCapabilities caps = registry_.metadataCapabilities(*file);
        if (!caps.writable) {
            continue;
        }
        int chapterIndex = -1;
        if (!entry->url.fragment().empty()) {
            const std::string_view fragment = entry->url.fragment();
            int                    index    = 0;
            const auto parsed =
                std::from_chars(fragment.data(), fragment.data() + fragment.size(), index);
            if (parsed.ec == std::errc{} &&
                parsed.ptr == fragment.data() + fragment.size() && index >= 0) {
                chapterIndex = index;
            }
        }
        // A raw read, deliberately: the entry's own metadata may carry art
        // Scanner injected from a folder cover, and the model tells embedded
        // art from folder art precisely by asking what the file itself says.
        sources.push_back(TagEditorSource{
            .entry        = *entry,
            .fileTags     = registry_.readMetadata(*file),
            .caps         = caps,
            .fileChapters = caps.chapters ? registry_.readChapters(*file) : ChapterList{},
            .chapterIndex = chapterIndex,
        });
    }
    return sources;
}

void Session::editTags(const std::vector<TrackId>& ids, const MetadataMap& tags,
                       TagEditMode mode, const ChapterList* chapters) {
    // A batch of rows sharing one file -- the same track in two playlists, or
    // several of its chapters -- is one save. Left ungrouped, the second row's
    // dirty check would compare against the pre-edit entry, re-write a file
    // the first row already wrote, and the status would count it twice.
    struct SaveGroup {
        std::vector<TrackId> ids;
    };
    std::unordered_map<std::string, SaveGroup> saves;
    std::vector<std::string>                   order;

    std::size_t skipped = 0;
    for (const TrackId id : ids) {
        const PlaylistEntry* entry = playlists_.find(id);
        if (entry == nullptr) {
            ++skipped;
            continue;
        }
        const std::optional<Url> file = tagFileUrl(entry->url);
        if (!file) {
            // A stream, or a cue sheet's track: localPath() on `album.cue#3`
            // is the .cue text file, and writing it would replace a track
            // listing with ID3 frames. The registry refuses one too; refusing
            // here first is what keeps the failed-write count meaning only
            // files that were really tried.
            ++skipped;
            continue;
        }
        const MetadataCapabilities caps = registry_.metadataCapabilities(*file);
        if (!caps.writable || (chapters != nullptr && !caps.chapters)) {
            ++skipped;
            continue;
        }
        // Chapters are compared against the file, not the entry: they are
        // the file's structure, and no playlist row carries them.
        const bool chaptersDiffer =
            chapters != nullptr && !chaptersEqual(registry_.readChapters(*file), *chapters);
        const MetadataMap current = entry->fullTagMap();
        if (mode == TagEditMode::replace) {
            if (current.sameContentAs(tags) && !chaptersDiffer) {
                // Already the tags asked for. Skipping it is not just the speed:
                // a rewrite through a lossy container folds what only just fit,
                // and an unchanged row would pay for that every time the dialog
                // is opened and closed.
                continue;
            }
        } else {
            // A merge's payload is an edit, not the whole truth: the file is
            // unchanged when applying it changes nothing.
            MetadataMap merged = current;
            merged.mergeFrom(tags);
            // The writer reads an empty value list as "delete this key", and
            // fullTagMap never carries one; dropping them here is what stops
            // clearing an already-absent field from counting as a change.
            for (const MetadataMap::Entry& held : tags) {
                if (const auto* list = std::get_if<std::vector<std::string>>(&held.value);
                    list != nullptr && list->empty()) {
                    merged.remove(held.key);
                }
            }
            if (merged.sameContentAs(current) && !chaptersDiffer) {
                continue;
            }
        }

        const std::string key = file->toString();
        if (saves.find(key) == saves.end()) {
            order.push_back(key);
        }
        saves[key].ids.push_back(id);
    }

    std::vector<TrackId> saved;
    std::vector<Url>     chapterFiles;
    std::size_t          failed = 0;
    std::string          lastError;
    for (const std::string& key : order) {
        SaveGroup&                 group = saves[key];
        const PlaylistEntry* const entry = playlists_.find(group.ids.front());
        if (entry == nullptr) {
            continue;
        }
        const std::optional<Url> file = tagFileUrl(entry->url);
        if (!file) {
            continue;
        }

        MetadataWriteOptions options;
        // The [tags] settings key carries the ID3v2 version; replace is the
        // single-file dialog's whole-map truth, merge the batch's edit.
        options.stripExisting = (mode == TagEditMode::replace);
        options.id3v2Version  = settings_.Id3v2Version();

        // What the entry should hold in memory afterwards. A replace write
        // takes the map as given; a merge write lands it on the entry's own
        // map, which is what the file will answer on the read-back too. A
        // chapter row's own title comes back with the reload, which reads
        // its fragment URL.
        MetadataMap applied = tags;
        if (mode == TagEditMode::merge) {
            applied = entry->fullTagMap();
            applied.mergeFrom(tags);
        }

        const bool wrote = chapters != nullptr
                               ? registry_.writeMetadata(*file, tags, *chapters, options)
                               : registry_.writeMetadata(*file, tags, options);
        if (wrote) {
            for (const TrackId id : group.ids) {
                playlists_.update(id, [&applied](PlaylistEntry& e) { e.applyMetadata(applied); });
                if (library_) {
                    if (const PlaylistEntry* updated = playlists_.find(id); updated != nullptr) {
                        static_cast<void>(library_->saveEntry(*updated));
                    }
                }
                saved.push_back(id);
            }
            if (chapters != nullptr) {
                chapterFiles.push_back(*file);
            }
        } else {
            ++failed;
            lastError = options.error;
        }
    }

    if (!saved.empty()) {
        // The write is the file's truth now, and a read-back is cheaper than
        // the session duplicating each container's folding rules to keep in
        // memory what the file kept. The PluginCache keys on mtime+size, so
        // the reload sees the new bytes; copies in other playlists are
        // reached by URL, and tracksUpdated fires on the way back.
        reloadTracks(saved);
    }

    // A chapter save can change what the file expands to -- one row becomes
    // several, or the reverse -- and a reload matches rows by exact URL, so
    // it cannot fix the row set. Compare each saved file's expansion against
    // the rows every playlist holds for it, and report the ones that differ.
    // One open per chapter-changed file, on the calling thread, which is
    // where the writes already happened.
    std::vector<Url> rowsChanged;
    for (const Url& file : chapterFiles) {
        std::unordered_set<std::string> listed;
        for (const Url& row : registry_.expandContainer(file)) {
            listed.insert(row.toString());
        }
        std::unordered_set<std::string> held;
        for (std::size_t i = 0; i < playlists_.size(); ++i) {
            for (const PlaylistEntry& entry : playlists_.at(i).playlist->entries()) {
                if (entry.url.withoutFragment() == file) {
                    held.insert(entry.url.toString());
                }
            }
        }
        if (listed != held) {
            rowsChanged.push_back(file);
        }
    }
    if (!rowsChanged.empty()) {
        chaptersChanged.publish(rowsChanged);
    }

    if (failed > 0) {
        const std::string reason = lastError.empty() ? tr("the file could not be written")
                                                     : lastError;
        setStatus(fmt(trn("%zu file could not have its tags saved: %s",
                          "%zu files could not have their tags saved: %s", failed),
                      failed, reason));
    } else if (!saved.empty()) {
        setStatus(fmt(trn("Saved tags for %zu file.", "Saved tags for %zu files.", order.size()),
                      order.size()));
    } else if (skipped > 0) {
        setStatus(tr("No writable files in the selection."));
    } else {
        setStatus(statusSummary());
    }
}

void Session::rebuildChapterRows(const std::vector<Url>& files) {
    for (const Url& file : files) {
        const Url base = file.withoutFragment();
        for (std::size_t i = 0; i < playlists_.size(); ++i) {
            const PlaylistSet::Item& item = playlists_.at(i);
            const bool               holds =
                std::any_of(item.playlist->entries().begin(), item.playlist->entries().end(),
                            [&base](const PlaylistEntry& entry) {
                                return entry.url.withoutFragment() == base;
                            });
            if (holds) {
                pendingScans_.push_back(ScanRequest{.inputs   = {base},
                                                    .atRow    = -1,
                                                    .reload   = false,
                                                    .jobId    = {},
                                                    .playlist = item.id,
                                                    .rebuild  = true});
            }
        }
    }
    pumpScanQueue();
}

void Session::rebuildRows(std::vector<PlaylistEntry> entries, const Url& file, bool cancelled,
                          PlaylistSet::Id target) {
    Playlist* playlist = playlists_.playlist(target);
    if (playlist == nullptr) {
        // Deleted while the scan ran; what is on screen takes the results.
        playlist = &playlists_.shown();
        target   = playlists_.shownId();
    }

    // The positions are computed here, when the results land: another
    // rebuild queued ahead of this one may have moved the rows since the
    // request was made.
    std::vector<TrackId> old;
    std::size_t          first = playlist->size();
    for (std::size_t i = 0; i < playlist->size(); ++i) {
        if (playlist->at(i).url.withoutFragment() == file) {
            old.push_back(playlist->at(i).id);
            first = std::min(first, i);
        }
    }
    if (old.empty()) {
        return;  // the rows went while the scan ran
    }

    // Removal carries the playlist's own current-track semantics, as a
    // listener removing the rows would; the insert below lands the file's
    // new expansion where the first of them was. The two are one locked step:
    // this rebuild runs while the file plays, and a feeder ask between the
    // remove and the insert would find an empty playlist and stop playback.
    playlists_.atomically([&] {
        if (target == playlists_.shownId()) {
            commands_.remove(old);
        } else {
            playlist->remove(old);
            parkedUndo_.erase(target);
        }
        addScannedEntries(std::move(entries), static_cast<int>(first), cancelled, target);
    });
}

void Session::revealInFileManager(const std::vector<TrackId>& ids) {
    // The first one, as Cog does (PlaylistController.m:1849). Revealing a
    // multiple selection means a file manager window per folder, which is not
    // what anybody means by "show me where this is".
    for (const TrackId id : ids) {
        const PlaylistEntry* entry = playlists_.find(id);
        if (entry == nullptr) {
            continue;
        }
        if (const std::optional<std::filesystem::path> path = entry->url.localPath()) {
            if (!platform::revealInFileManager(*path)) {
                setStatus(tr("Could not show the file."));
            }
            return;
        }
    }
}

void Session::resetPlayCount(const std::vector<TrackId>& ids) {
    const std::size_t count = commands_.resetPlayCount(ids);
    tracksUpdated.publish();
    setStatus(fmt(trn("Play count reset for %zu track.", "Play count reset for %zu tracks.",
                      count),
                  count));
}

void Session::removeRating(const std::vector<TrackId>& ids) {
    if (!library_) {
        return;
    }
    const std::size_t count = commands_.removeRating(ids);
    // Said in the status line because there is nowhere else it could show:
    // XPCog has no rating column and no star control, so a rating is something
    // a Cog library brought with it and this is the command that clears it.
    // Silence here would be indistinguishable from the command doing nothing.
    setStatus(fmt(trn("Rating removed from %zu track.", "Rating removed from %zu tracks.",
                      count),
                  count));
}

// --- settings -----------------------------------------------------------------

void Session::setVolume(double gain) {
    playback_->setVolume(gain);
    // MPRIS publishes the volume as a property a desktop environment both reads
    // and writes, so the value has to be pushed or the panel's slider sits
    // wherever it last put it while the audio does something else.
    if (media_) {
        media_->setVolume(static_cast<float>(gain));
    }
}

void Session::settingChanged(std::string_view key) {
    const Effect effect = effectOf(key).effect;
    switch (effect) {
        case Effect::ReloadDsp:
        case Effect::EqualizerCurve:
        case Effect::RefreshSpeed:
            // The engine holds the DSP chain; the frontend's sliders and the
            // speed popup redraw from effectApplied.
            playback_->reloadDsp();
            break;

        case Effect::GenreEqualizer:
            // Turning genre tracking on applies the playing track's genre at
            // once. Cog's -toggleTracking: does the same, and the reason is that
            // the alternative -- waiting for the next track -- makes the
            // checkbox look like it did nothing. Turning it *off* deliberately
            // leaves the curve where it is: the last preset it chose is as good
            // a starting point as any, and silently flipping back to some
            // remembered curve would be a second surprise.
            if (settings_.GraphicEqTrackGenre()) {
                // Past the memo deliberately: the playing track has almost
                // certainly been matched already, and the whole point of the
                // toggle is to act on it now.
                lastGenreTrack_ = kInvalidTrackId;
                lastGenre_.clear();
                applyGenreEqualizer(playlists_.find(currentTrack_));
            }
            break;

        case Effect::ReopenOutput:
            // The device is read when the engine opens it, which is when a
            // track starts. Moving what is already playing is what
            // reopenOutput() is for.
            playback_->reopenOutput();
            break;

        case Effect::PlaylistMode:
            // The playlist's own three, which it holds as state rather than
            // reading when it needs them. The constructor seeds all three and,
            // until this branch existed, nothing ever seeded them again -- so
            // "Stop after every track" in Preferences did nothing at all until
            // the next launch, and silently.
            playlists_.setRepeat(static_cast<RepeatMode>(settings_.RepeatMode()));
            playlists_.setShuffle(static_cast<ShuffleMode>(settings_.ShuffleMode()));
            playlists_.setStopAfterCurrent(settings_.AlwaysStopAfterCurrent());
            break;

        case Effect::Volume: {
            // Volume is seeded into the engine by PlaybackController's
            // constructor and into the slider by the frontend, and both keep it
            // from then on -- so the row in Advanced moved a number nothing
            // read again. The slider has to be moved too, or the interface
            // disagrees with what is coming out of the speakers.
            const double gain = settings_.Volume();
            setVolume(gain);
            volumeChanged.publish(gain);
            break;
        }

        case Effect::Scrobbler:
            if (scrobbler_) {
                scrobbler_->setEnabled(settings_.EnableScrobbling());
            }
            if (listenBrainzScrobbler_) {
                listenBrainz_->setApiRoot(settings_.ListenBrainzUrl());
                listenBrainzScrobbler_->setEnabled(settings_.EnableListenBrainz());
            }
            break;

        case Effect::OnlineLyrics:
            // The root first, so a redraw that asks asks the server now named.
            // The switch and the redraw are the frontend's, from lyricsLookup().
            if (lyricsLookup_) {
                lyricsLookup_->setApiRoot(settings_.LrclibUrl());
            }
            break;

        case Effect::RestartRemote:
            applyRemoteSettings();
            break;

        case Effect::WaveformSeekBar:
            // On: the audible track's shape, asked for now rather than at the
            // next track. Off: whatever is being analysed is not wanted.
            if (settings_.WaveformSeekBar()) {
                requestWaveform(currentTrack_);
            } else {
                waveforms_->cancel();
                waveformUpdated.publish(nullptr);
            }
            break;

        case Effect::MiniFloating:
        case Effect::RefreshSpectrum:
        case Effect::RefreshScope:
        case Effect::RefreshPanels:
        case Effect::None:
        case Effect::Internal:
            // Nothing below the window changes. The frontend's arm follows.
            break;
    }

    effectApplied.publish(effect, std::string(key));
}

// --- scrobbling ---------------------------------------------------------------

void Session::wireLastFm(const std::filesystem::path& queue) {
    lastFm_    = std::make_unique<LastFmAccount>();
    scrobbler_ = std::make_unique<Scrobbler>(lastFm_->client(), queue);
    scrobbler_->setSession(lastFm_->load());
    scrobbler_->setEnabled(settings_.EnableScrobbling());

    // Last.fm rejected the stored key. Forget it here as well as in the
    // scrobbler, or the next launch would load the same dead key and fail again
    // -- and say so, because the listener has to re-authorise and nothing else
    // in the interface would ever mention it.
    scrobbler_->onSessionInvalidated([this] {
        dispatch_([this] {
            lastFm_->forget();
            setStatus(tr("Last.fm access was withdrawn. Reconnect in Preferences."));
        });
    });
}

void Session::wireScrobbling() {
    // Beside the library rather than beside the settings: it is a queue of
    // pending work, not a preference, and it can be deleted without losing
    // anything the listener chose.
    const std::filesystem::path queue = dataDirectory_ / "scrobble-queue.json";

    // Last.fm is disabled at build time (XPCOG_WITH_LASTFM, off for now). With
    // no account and no scrobbler, every use below and in the frontends is
    // already guarded, and the preferences dialogs leave the page out. A queue
    // left on disk by an earlier build stays where it is, for when it returns.
    if constexpr (XPCOG_WITH_LASTFM != 0) {
        wireLastFm(queue);
    }

    // ListenBrainz beside it, with a queue of its own: the two services take
    // and refuse plays independently, and one queue would have to remember
    // which of them each entry was still owed to.
    listenBrainz_          = std::make_unique<ListenBrainzAccount>(settings_.ListenBrainzUrl());
    listenBrainzScrobbler_ = std::make_unique<Scrobbler>(
        listenBrainz_->client(), queue.parent_path() / "listenbrainz-queue.json");
    listenBrainzScrobbler_->setSession(listenBrainz_->load());
    listenBrainzScrobbler_->setEnabled(settings_.EnableListenBrainz());
    listenBrainzScrobbler_->onSessionInvalidated([this] {
        dispatch_([this] {
            listenBrainz_->forget();
            setStatus(tr("ListenBrainz rejected the token. Reconnect in Preferences."));
        });
    });

    // Sixty seconds, which is Cog's interval for this (OutputNode.m:135-138).
    // Counted for every listener, whether or not they scrobble: this is
    // XPCog's own library.
    monitor_.onPlayCountReached([this] {
        if (!library_ || currentTrack_ == kInvalidTrackId) {
            return;
        }
        const PlaylistEntry* entry = playlists_.find(currentTrack_);
        if (entry == nullptr) {
            return;
        }
        if (!library_->recordPlay(*entry, unixNow())) {
            return;
        }

        // Mirrored back onto the entry, which is the copy the Info pane reads
        // and the copy the playlist persists. Writing only the table left the
        // count on screen frozen at whatever it was when the playlist was last
        // loaded, and let the next whole-playlist save write that stale number
        // back over the row.
        const TrackId id    = currentTrack_;
        std::int64_t  count = entry->playCount + 1;
        if (const auto record = library_->playCount(entry->artist, entry->album, entry->title())) {
            count = record->count;
        }

        playlists_.update(id, [count](PlaylistEntry& target) { target.playCount = count; });
        if (const PlaylistEntry* updated = playlists_.find(id)) {
            static_cast<void>(library_->saveEntry(*updated));
        }
        tracksUpdated.publish();
    });

    // Half the track or four minutes, whichever came first. The captured
    // pendingScrobble_ is submitted rather than the current entry, for the
    // reason given where it is declared.
    monitor_.onScrobbleReached([this] {
        if (pendingScrobble_.artist.empty()) {
            return;
        }
        if (scrobbler_) {
            scrobbler_->submit(pendingScrobble_);
        }
        if (listenBrainzScrobbler_) {
            listenBrainzScrobbler_->submit(pendingScrobble_);
        }
    });
}

void Session::wireLyrics() {
    // A build with no HTTP transport has no way to ask, and the pane is then the
    // file's lyrics and nothing else -- which is what it was before there was a
    // lookup, and what the General pane's greyed row says.
    if (!httpClientAvailable()) {
        return;
    }
    lyricsHttp_ = makeHttpClient();
    if (!lyricsHttp_) {
        return;
    }
    // The library remembers the answers, when there is one. Without it -- the
    // database would not open -- the lookup still works, for the session.
    if (library_) {
        lyricsStore_ = std::make_unique<LibraryLyricsStore>(*library_);
    }
    lyricsLookup_ = std::make_unique<LyricsLookup>(*lyricsHttp_, dispatch_, lyricsStore_.get(),
                                                   settings_.LrclibUrl());
}

void Session::beginScrobbleTrack(TrackId id, bool looping) {
    const PlaylistEntry* entry = (id == kInvalidTrackId) ? nullptr : playlists_.find(id);
    if (entry == nullptr) {
        monitor_.clear();
        pendingScrobble_ = ScrobbleTrack{};
        return;
    }

    pendingScrobble_             = ScrobbleTrack{};
    pendingScrobble_.title       = entry->title();
    pendingScrobble_.artist      = entry->artist.str();
    pendingScrobble_.albumArtist = entry->albumArtist.str();
    pendingScrobble_.album       = entry->album.str();
    pendingScrobble_.trackNumber = entry->track;
    pendingScrobble_.duration    = entry->duration();
    // When it *started*, not when the threshold is reached: Last.fm builds the
    // listening history from this, so a scrobble queued through an outage and
    // sent an hour later still lands in the right place.
    pendingScrobble_.startedAt = unixNow();

    if (looping) {
        monitor_.repeatTrack(playback_->playedSeconds(), entry->duration());
    } else {
        monitor_.beginTrack(playback_->playedSeconds(), entry->duration());
    }

    if (scrobbler_) {
        scrobbler_->nowPlaying(pendingScrobble_);
    }
    if (listenBrainzScrobbler_) {
        listenBrainzScrobbler_->nowPlaying(pendingScrobble_);
    }
}

// --- playback -----------------------------------------------------------------

void Session::onCurrentTrackChanged(TrackId id, ListenChange change) {
    // Repeat-one asks the playlist what follows a track and is told the same
    // track, so the seam announces an entry that never stopped playing. That is
    // one listen, not one a minute: without this a track left looping overnight
    // would report several hundred plays of itself. Cog counts each lap
    // (OutputNode.m resets its accumulator per stream); this deliberately does
    // not -- see docs/PORTING.md.
    const bool looping =
        change == ListenChange::Announced && id != kInvalidTrackId && id == currentTrack_;

    currentTrack_ = id;
    view_.setCurrentTrack(id);

    // Before anything that can fail below it: this is the point the seam reached
    // the speaker, and it is the only moment at which "a new track started" is
    // true exactly once.
    beginScrobbleTrack(id, looping);

    // Cog moves the selection as each next entry is *chosen*, inside
    // -getNextEntry: (PlaylistController.m:1448-1522, six call sites). Done
    // here instead, as the track actually becomes current, which lands on the
    // same rows in the same order and needs one call site rather than six.
    if (settings_.SelectionFollowsPlayback() && id != kInvalidTrackId) {
        revealRequested.publish(id);
    }

    // The summary back in the status line. "Connecting to X..." goes there when
    // the start is requested, and this is the moment it stopped being true.
    setStatus(statusSummary());

    const PlaylistEntry* entry = playlists_.find(id);
    publishNowPlaying(id);
    notifyTrack(entry);
    applyGenreEqualizer(entry);
    if (!looping) {
        requestWaveform(id);
    }

    trackChanged.publish(id, entry, looping);
}

void Session::onPlaybackStateChanged(bool playing, bool paused) {
    // Recorded as it changes rather than at exit, which is Cog's vocabulary and
    // the safer moment: a player that crashed while stopped must not come back
    // playing, and a status written only on a tidy exit says nothing about the
    // session that did not have one.
    settings_.setLastPlaybackStatus(!playing ? 0 : (paused ? 2 : 1));

    if (taskbar_) {
        taskbar_->setPlaybackState(playing, paused);
    }

    if (!playing) {
        if (media_) {
            media_->clear();
        }
        mediaPosition_ = -1.0;
    } else {
        if (media_) {
            media_->setPlaybackState(playing, paused, playback_->position());
        }
        mediaPosition_ = playback_->position();
    }

    playbackStateChanged.publish(playing, paused);
}

void Session::onPositionChanged(double seconds, double duration) {
    // The engine's own clock, not `seconds`. This tick is what advances the
    // played-time accumulator, and the two numbers are deliberately different:
    // `seconds` is the playhead, which a seek moves, while playedSeconds() is
    // audio actually delivered to the device, which a seek does not. Feeding
    // the playhead in here would let seeking to the end of a track scrobble it.
    monitor_.advance(playback_->playedSeconds());

    // The OS extrapolates from the rate it was given, so pushing every tick
    // would be four rewrites a second for a display that is already counting
    // correctly on its own. A second's drift is the threshold worth correcting.
    if (std::abs(seconds - mediaPosition_) >= 1.0) {
        mediaPosition_ = seconds;
        if (media_) {
            media_->setPlaybackState(playback_->playing(), playback_->paused(), seconds);
        }
    }

    positionChanged.publish(seconds, duration);
}

void Session::publishNowPlaying(TrackId id) {
    mediaPosition_ = -1.0;
    if (!media_) {
        return;
    }

    const PlaylistEntry* entry = playlists_.find(id);
    if (entry == nullptr) {
        media_->clear();
        return;
    }

    platform::NowPlayingInfo info;
    info.title    = entry->title();
    info.artist   = entry->artist;
    info.album    = entry->album;
    info.duration = entry->duration();
    info.position = playback_->position();

    // Artwork is content-addressed in the library rather than carried on the
    // entry, so this is the one place that can resolve it. Handed over as the
    // encoded bytes the file carried, not as a decoded image.
    if (library_ && !entry->artHash.empty()) {
        info.artwork = library_->artwork(entry->artHash);
    }

    media_->setNowPlaying(info);
}

void Session::notifyTrack(const PlaylistEntry* entry) {
    if (entry == nullptr) {
        // Stopped, or the track failed. Forgetting what was announced is what
        // lets the same track announce itself again when it is played again.
        lastNotified_ = kInvalidTrackId;
        return;
    }
    if (entry->error || !settings_.NotificationsEnable()) {
        return;
    }

    // Once per track, not once per call, and the difference is not defensive.
    // onCurrentTrackChanged is a redraw-everything handler and is *meant* to
    // run more than once for one track: PlaybackController publishes when the
    // decoder opens the track and again when the gapless seam reaches the
    // speaker, and trackMetadataChanged calls it a third time whenever a stream
    // renames itself. Redrawing a title bar twice costs nothing. Announcing a
    // track twice is two notifications.
    if (entry->id == lastNotified_) {
        return;
    }
    lastNotified_ = entry->id;

    // Cog's text, from PlaybackEventController.m:172-186. "Now Playing" is the
    // title; the body is the track title, then artist and album on the line
    // below, joined only where both exist so that a file with neither does not
    // announce itself with a dangling dash.
    std::string subtitle;
    if (!entry->artist.empty() && !entry->album.empty()) {
        subtitle = entry->artist.str() + " - " + entry->album.str();
    } else if (!entry->artist.empty()) {
        subtitle = entry->artist;
    } else {
        subtitle = entry->album;
    }

    std::string body = entry->title();
    if (!subtitle.empty()) {
        body += "\n" + subtitle;
    }

    // The cover, as the bytes the file carried; the frontend decodes it for
    // whatever its notification wants. Shared rather than copied: the same
    // cover is wanted by the info panel and the now-playing display.
    std::shared_ptr<const std::vector<std::byte>> cover;
    if (settings_.NotificationsShowAlbumArt() && library_ && !entry->artHash.empty()) {
        cover = library_->sharedArtwork(entry->artHash);
        if (cover && cover->empty()) {
            cover.reset();
        }
    }

    announceTrack.publish(tr("Now Playing"), body, cover);
}

void Session::applyGenreEqualizer(const PlaylistEntry* entry) {
    if (!settings_.GraphicEqTrackGenre()) {
        return;
    }

    if (entry == nullptr) {
        // Stopped, or the track failed. Forgetting what was matched is what
        // lets the same track be matched again when it is played again.
        lastGenreTrack_ = kInvalidTrackId;
        lastGenre_.clear();
        return;
    }

    // Once per track and genre, not once per call -- see the members for why
    // this handler runs more than once for one track, and what an unguarded
    // second run would cost: 32 settings rewritten, undoing a slider the
    // listener moved between the decoder opening the track and the seam
    // reaching the speaker.
    if (entry->id == lastGenreTrack_ && entry->genre == lastGenre_) {
        return;
    }
    lastGenreTrack_ = entry->id;
    lastGenre_      = entry->genre;

    const EqualizerPresetLibrary& library = shippedEqualizerPresets();
    const int                     index   = library.matchGenre(entry->genre);
    const EqualizerPreset*        preset  = library.at(index);
    if (preset == nullptr) {
        // No library shipped, so there is no preset to choose. Leaving the
        // curve alone is the only sensible answer: the setting asked for a
        // genre's preset, not for the equaliser to be reset.
        return;
    }

    settings_.setGraphicEqPreset(index);
    applyEqualizerPreset(settings_, *preset);
    playback_->reloadDsp();
    // The frontend's sliders redraw from this, the same way they do when the
    // remote control picks a preset.
    effectApplied.publish(Effect::EqualizerCurve, "GraphicEQpreset");
}

void Session::restorePlayback() {
    // Cog's shape (AppController.m:266-292): if the last session was not
    // stopped, find the entry the library marked current and *select* it --
    // always -- and start it only if the listener asked for that. Selecting
    // either way is the part worth copying: coming back to a playlist with the
    // last thing you were listening to highlighted is useful even to someone
    // who does not want it playing the moment the window opens.
    const int last = settings_.LastPlaybackStatus();
    if (last == 0) {
        return;
    }

    const auto current = playlists_.playing().current();
    if (!current) {
        return;
    }

    revealRequested.publish(*current);

    if (!settings_.ResumePlaybackOnStartup()) {
        return;
    }

    double position = 0.0;
    try {
        const std::string stored = settings_.rawValue("xpcog.playback.position");
        position                 = stored.empty() ? 0.0 : std::stod(stored);
    } catch (const std::exception&) {
        // A value that will not parse is a position we do not have, not a
        // reason to refuse to play. The top of the track is the honest fallback.
        position = 0.0;
    }

    // Queued rather than started here: start() runs from the frontend's
    // constructor, and starting playback before the window exists means the
    // first track change redraws widgets that are still being built.
    const TrackId id = *current;
    dispatch_([this, id, position, last] { playback_->resumeTrack(id, position, last == 2); });
}

// --- the waveform ---------------------------------------------------------------

void Session::requestWaveform(TrackId id) {
    // Cleared first, whatever follows: the bars must not keep showing the last
    // track's shape over this one.
    waveformUpdated.publish(nullptr);

    const PlaylistEntry* entry = playlists_.find(id);
    if (!settings_.WaveformSeekBar() || entry == nullptr) {
        waveforms_->cancel();
        return;
    }
    waveforms_->request(entry->url);
}

void Session::onWaveformUpdated(const Url&                                    url,
                                const std::shared_ptr<const WaveformSummary>& summary) {
    const std::optional<Url> current = currentTrackUrl();
    if (!current || current->toString() != url.toString()) {
        return;
    }

    waveformUpdated.publish(summary);

    // The bar being looked at is done; now the guess at the next one, so it is
    // whole when it starts. The guess is the playlist's and can be wrong -- the
    // queue may change, a shuffle may draw differently -- and a wrong one costs
    // a spare analysis that ends up in the cache anyway.
    if (summary && summary->complete()) {
        if (const std::optional<TrackId> next = playlists_.peekNextForPlayback()) {
            if (const PlaylistEntry* entry = playlists_.find(*next);
                entry != nullptr && entry->url.toString() != url.toString()) {
                waveforms_->prefetch(entry->url);
            }
        }
    }
}

std::optional<Url> Session::currentTrackUrl() const {
    const PlaylistEntry* entry = playlists_.find(currentTrack_);
    return entry != nullptr ? std::optional{entry->url} : std::nullopt;
}

// --- the remote control ---------------------------------------------------------

void Session::applyRemoteSettings() {
    // Stopped first whatever happens next. A port or address change is a
    // restart, and stop() releases every request waiting on this thread before
    // it joins, so this does not block for the gate's full timeout.
    if (remoteServer_) {
        remoteServer_->stop();
        remoteServer_.reset();
    }

    if (!settings_.RemoteEnable()) {
        return;
    }
    if (!remote::remoteServerAvailable()) {
        // A build without XPCOG_WITH_REST. The pane greys itself and says so;
        // this is the path where the setting was carried over from a build
        // that had one.
        return;
    }

    const std::string token = RemoteToken::ensure();
    if (token.empty()) {
        std::string problem;
        static_cast<void>(RemoteToken::storeAvailable(&problem));
        setStatus(problem.empty() ? tr("The remote control could not create an access token.")
                                  : problem);
        return;
    }

    if (!remoteControl_) {
        remoteControl_ = std::make_unique<AppPlayerControl>(
            *playback_, playlists_, view_, commands_, settings_, remoteJobs_, library_.get(),
            [this](std::vector<std::string> urls, std::optional<std::size_t> at) {
                return startRemoteScan(std::move(urls), at);
            });

        // The fourth publisher of settingChanged, beside the preferences dialog
        // and the two panels, wired to the same handler. Without it a remote
        // write would be stored and inert until the next launch.
        subscriptions_.push_back(remoteControl_->settingChanged.connect(
            [this](const std::string& key) { settingChanged(key); }));
    }

    remote::ServerConfig config;
    config.address                   = settings_.RemoteAddress();
    config.port                      = settings_.RemotePort();
    config.token                     = token;
    config.allowWrite                = settings_.RemoteAllowWrite();
    config.allowLoopbackWithoutToken = settings_.RemoteLoopbackNoToken();

    remoteServer_ =
        std::make_unique<remote::RemoteServer>(*remoteControl_, dispatch_, std::move(config));

    std::string error;
    if (!remoteServer_->start(&error)) {
        // The ordinary failure is a port already taken, and it has to be
        // visible: a switch that silently did nothing is worse than one that
        // says why.
        setStatus(trf("Remote control unavailable: %s", error));
        remoteServer_.reset();
        return;
    }

    setStatus(trf("Remote control listening on http://%s:%d", settings_.RemoteAddress(),
                  remoteServer_->boundPort()));
}

}  // namespace xpcog::app
