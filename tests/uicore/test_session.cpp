// The composition root, driven without a window.
//
// Session is what both frontends stand on, and these cases are what let it be
// changed for one frontend's sake without the other finding out at run time:
// the scan queue and what it says, a track played to the end through an
// offline output, the signals a window would redraw from, the effects a
// setting has below the window, and what a session leaves behind for the next.
//
// The dispatcher here is a queue this thread drains, which is what a toolkit's
// event loop is from the session's point of view. Nothing is asserted from a
// worker thread; everything the session publishes arrives through it.

#include "Session.hpp"

#include "xpcog/core/PluginRegistry.hpp"
#include "xpcog/core/Settings.hpp"
#include "xpcog/core/audio/OfflineOutput.hpp"
#include "xpcog/core/library/Library.hpp"

#include "../TestShell.hpp"
#include "../TestSignal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <random>
#include <thread>
#include <vector>

using namespace xpcog;
using xpcog::app::Session;
using xpcog::app::TagEditorModel;

namespace {

constexpr double kSampleRate = 44100.0;

/// A directory of this process's own, and gone when it exits. ctest runs
/// each case as a process of its own and several at once, so a directory
/// named for the suite alone is wiped by one case while another is writing
/// its fixture into it.
struct FixtureDir {
    FixtureDir()
        : path(std::filesystem::temp_directory_path() /
               ("xpcog-session-tests-" + std::to_string(std::random_device{}()))) {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~FixtureDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    std::filesystem::path path;
};

std::filesystem::path fixtureDir() {
    static const FixtureDir dir;
    return dir.path;
}

/// A short stereo sine as a 16-bit WAV, then FLAC through the encoder on PATH.
/// nullopt when there is no encoder, so the suite skips rather than fails.
std::optional<std::filesystem::path> makeFlac(const std::string& name, double seconds,
                                              double freq) {
    const auto wav  = fixtureDir() / (name + ".wav");
    const auto flac = fixtureDir() / (name + ".flac");

    const int                 frames = static_cast<int>(seconds * kSampleRate);
    std::vector<std::int16_t> samples;
    samples.reserve(static_cast<std::size_t>(frames) * 2);
    for (int i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kSampleRate;
        const auto   v = static_cast<std::int16_t>(16000.0 * std::sin(test::kTwoPi * freq * t));
        samples.push_back(v);
        samples.push_back(v);
    }
    const std::uint32_t dataBytes = static_cast<std::uint32_t>(samples.size() * 2);

    std::FILE* f = std::fopen(wav.string().c_str(), "wb");
    REQUIRE(f != nullptr);
    const auto u32 = [&](std::uint32_t v) { std::fwrite(&v, 4, 1, f); };
    const auto u16 = [&](std::uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f);
    u32(36 + dataBytes);
    std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16);
    u16(1);
    u16(2);
    u32(static_cast<std::uint32_t>(kSampleRate));
    u32(static_cast<std::uint32_t>(kSampleRate) * 4);
    u16(4);
    u16(16);
    std::fwrite("data", 1, 4, f);
    u32(dataBytes);
    std::fwrite(samples.data(), 1, dataBytes, f);
    std::fclose(f);

    const std::string command = "flac -s -f --totally-silent -T TITLE=" + name +
                                " -T \"ARTIST=Session Test\" -T ALBUM=Fixtures -o \"" +
                                flac.string() + "\" \"" + wav.string() + "\"" +
                                test::kSilenceStderr;
    if (std::system(command.c_str()) != 0 || !std::filesystem::exists(flac)) {
        return std::nullopt;
    }
    return flac;
}

PluginRegistry& registry() {
    static PluginRegistry instance;
    static const bool     once = [] {
        registerAllCodecs(instance);
        return true;
    }();
    (void)once;
    return instance;
}

/// A second of silent MP3, for the chapter cases: TagLib writes its
/// chapters, FFmpeg expands and plays them. nullopt without ffmpeg or lame.
std::optional<std::filesystem::path> makeMp3(const std::string& name) {
    if (!test::haveTool("ffmpeg")) {
        return std::nullopt;
    }
    const auto wav = fixtureDir() / (name + ".wav");
    const auto mp3 = fixtureDir() / (name + ".mp3");

    constexpr int kFrames = 44100;
    std::FILE*    f       = std::fopen(wav.string().c_str(), "wb");
    if (f == nullptr) {
        return std::nullopt;
    }
    const auto u32 = [&](std::uint32_t v) { std::fwrite(&v, 4, 1, f); };
    const auto u16 = [&](std::uint16_t v) { std::fwrite(&v, 2, 1, f); };
    const std::uint32_t dataBytes = kFrames * 4;
    std::fwrite("RIFF", 1, 4, f);
    u32(36 + dataBytes);
    std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16);
    u16(1);
    u16(2);
    u32(static_cast<std::uint32_t>(kSampleRate));
    u32(static_cast<std::uint32_t>(kSampleRate) * 4);
    u16(4);
    u16(16);
    std::fwrite("data", 1, 4, f);
    u32(dataBytes);
    const std::vector<std::int16_t> silence(static_cast<std::size_t>(kFrames) * 2, 0);
    std::fwrite(silence.data(), 1, dataBytes, f);
    std::fclose(f);

    const std::string command = "ffmpeg -loglevel error -y -i \"" + wav.string() +
                                "\" -codec:a libmp3lame -b:a 32k \"" + mp3.string() + "\"" +
                                test::kSilenceStderr;
    if (std::system(command.c_str()) != 0 || !std::filesystem::exists(mp3)) {
        return std::nullopt;
    }
    return mp3;
}

Chapter chapterAt(std::uint64_t startMs, std::string title) {
    Chapter chapter;
    chapter.startMs = startMs;
    chapter.title   = std::move(title);
    return chapter;
}

ChapterList threeChapters() {
    return ChapterList{chapterAt(0, "One"), chapterAt(300, "Two"), chapterAt(600, "Three")};
}

bool putChapters(const std::filesystem::path& file, const ChapterList& chapters) {
    MetadataWriteOptions options;
    options.stripExisting = false;
    return registry().writeMetadata(Url::fromLocalPath(file), {}, chapters, options);
}

/// The interface thread, as the session sees it: a queue drained here.
class Loop {
public:
    Dispatcher dispatcher() {
        return [this](std::function<void()> task) {
            const std::lock_guard<std::mutex> lock(mutex_);
            queue_.push_back(std::move(task));
        };
    }

    /// Runs what has been queued. Returns whether anything ran.
    bool drain() {
        bool any = false;
        for (;;) {
            std::function<void()> task;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (queue_.empty()) {
                    return any;
                }
                task = std::move(queue_.front());
                queue_.pop_front();
            }
            task();
            any = true;
        }
    }

    /// Drains and ticks until `done` answers true or the deadline passes.
    template <typename Predicate>
    bool waitFor(Session& session, Predicate done, std::chrono::milliseconds deadline) {
        const auto until = std::chrono::steady_clock::now() + deadline;
        for (;;) {
            drain();
            session.tick();
            if (done()) {
                return true;
            }
            if (std::chrono::steady_clock::now() > until) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

private:
    std::mutex                        mutex_;
    std::deque<std::function<void()>> queue_;
};

/// A session over a fresh data directory, an offline output paced at eight
/// times real time, and a memory settings store.
struct Harness {
    Harness()
        : store(makeMemorySettingsStore()),
          settings(*store),
          data(fixtureDir() / ("data-" + std::to_string(counter++))),
          session(registry(), settings, loop.dispatcher(), options()) {
        subscriptions.push_back(session.status.connect(
            [this](const std::string& text) { statusLines.push_back(text); }));
        subscriptions.push_back(session.scanStarted.connect([this] { ++scansStarted; }));
        subscriptions.push_back(session.scanFinished.connect([this] { ++scansFinished; }));
        subscriptions.push_back(session.trackChanged.connect(
            [this](TrackId id, const PlaylistEntry* entry, bool looping) {
                tracks.push_back({id, entry != nullptr ? entry->title() : "", looping});
            }));
        subscriptions.push_back(session.playbackStateChanged.connect(
            [this](bool playing, bool paused) { states.push_back({playing, paused}); }));
        subscriptions.push_back(session.positionChanged.connect(
            [this](double seconds, double) { lastPosition = seconds; }));
        subscriptions.push_back(session.announceTrack.connect(
            [this](const std::string&, const std::string& body,
                   const std::shared_ptr<const std::vector<std::byte>>&) {
                announcements.push_back(body);
            }));
        subscriptions.push_back(session.revealRequested.connect(
            [this](TrackId id) { revealed.push_back(id); }));
        subscriptions.push_back(session.effectApplied.connect(
            [this](app::Effect effect, const std::string&) { effects.push_back(effect); }));
        subscriptions.push_back(session.volumeChanged.connect(
            [this](double gain) { volumes.push_back(gain); }));
    }

    Session::Options options() const {
        Session::Options o;
        o.dataDirectory  = data.string();
        o.cacheDirectory = (data / "cache").string();
        o.makeOutput     = [](RingBuffer& ring) { return makeOfflineOutput(ring, 8.0); };
        std::filesystem::create_directories(data);
        return o;
    }

    /// Adds `paths` and waits for the scan to land in the playlist.
    void add(const std::vector<std::filesystem::path>& paths) {
        std::vector<Url> urls;
        for (const auto& path : paths) {
            urls.push_back(Url::fromLocalPath(path));
        }
        const int before = scansFinished;
        session.addUrls(urls);
        REQUIRE(loop.waitFor(
            session, [&] { return scansFinished > before && !session.scanning(); },
            std::chrono::seconds(20)));
    }

    struct TrackEvent {
        TrackId     id;
        std::string title;
        bool        looping;
    };
    struct StateEvent {
        bool playing;
        bool paused;
    };

    static inline int counter = 0;

    Loop                            loop;
    std::unique_ptr<ISettingsStore> store;
    Settings                        settings;
    std::filesystem::path           data;
    Session                         session;

    std::vector<std::string> statusLines;
    int                      scansStarted  = 0;
    int                      scansFinished = 0;
    std::vector<TrackEvent>  tracks;
    std::vector<StateEvent>  states;
    double                   lastPosition = -1.0;
    std::vector<std::string> announcements;
    std::vector<TrackId>     revealed;
    std::vector<app::Effect> effects;
    std::vector<double>      volumes;

    std::vector<Subscription> subscriptions;
};

}  // namespace

TEST_CASE("a folder is scanned into the playlist and the status says so", "[uicore][session]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto one = makeFlac("one", 1.0, 440.0);
    const auto two = makeFlac("two", 1.0, 660.0);
    REQUIRE(one);
    REQUIRE(two);

    Harness h;
    h.add({*one, *two});

    CHECK(h.session.playlist().size() == 2);
    CHECK(h.scansStarted == 1);
    CHECK(h.scansFinished == 1);
    REQUIRE(!h.statusLines.empty());
    // The summary, in the shape the status bar shows: two tracks and a clock.
    CHECK(h.statusLines.back() == h.session.statusSummary());
    CHECK(h.statusLines.back().find("2 tracks") == 0);

    // The library has a first-seen row for each, created by the scan and not
    // by the first play.
    REQUIRE(h.session.library() != nullptr);
    const PlaylistEntry& first = h.session.playlist().entries().front();
    CHECK(h.session.library()->playCount(first.artist, first.album, first.title()).has_value());
}

TEST_CASE("two scans queue rather than interleave", "[uicore][session]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto one = makeFlac("queued-one", 0.5, 440.0);
    const auto two = makeFlac("queued-two", 0.5, 660.0);
    REQUIRE(one);
    REQUIRE(two);

    Harness h;
    h.session.addUrls({Url::fromLocalPath(*one)});
    h.session.addUrls({Url::fromLocalPath(*two)});
    // Only one scan is running; the second waits.
    CHECK(h.scansStarted == 1);
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished == 2 && !h.session.scanning(); },
        std::chrono::seconds(20)));
    CHECK(h.scansStarted == 2);
    REQUIRE(h.session.playlist().size() == 2);
    // In the order they were asked for.
    CHECK(h.session.playlist().entries()[0].title() == "queued-one");
    CHECK(h.session.playlist().entries()[1].title() == "queued-two");
}

TEST_CASE("opening a file plays it, and adds it only once", "[uicore][session]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto held   = makeFlac("open-held", 4.0, 440.0);
    const auto opened = makeFlac("open-new", 4.0, 660.0);
    REQUIRE(held);
    REQUIRE(opened);

    Harness h;
    h.add({*held, *opened});
    REQUIRE(h.session.playlist().size() == 2);
    const TrackId heldId = h.session.playlist().entries().front().id;

    // Already in the playlist: played from where it is, not added again.
    h.session.openUrls({Url::fromLocalPath(*held)});
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished == 2 && !h.session.scanning(); },
        std::chrono::seconds(20)));
    CHECK(h.session.playlist().size() == 2);
    REQUIRE(h.loop.waitFor(h.session, [&] { return h.session.currentTrack() == heldId; },
                           std::chrono::seconds(10)));

    // Not there yet: added at the end and played.
    const auto fresh = makeFlac("open-fresh", 4.0, 550.0);
    REQUIRE(fresh);
    h.session.openUrls({Url::fromLocalPath(*fresh)});
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished == 3 && !h.session.scanning(); },
        std::chrono::seconds(20)));
    REQUIRE(h.session.playlist().size() == 3);
    const TrackId freshId = h.session.playlist().entries().back().id;
    CHECK(h.session.playlist().entries().back().title() == "open-fresh");
    REQUIRE(h.loop.waitFor(h.session, [&] { return h.session.currentTrack() == freshId; },
                           std::chrono::seconds(10)));
    h.session.playback().stop();
}

TEST_CASE("a track plays through and the window is told each step", "[uicore][session]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    // Long enough that, at eight times real time, several 250 ms ticks land
    // inside it.
    const auto one = makeFlac("plays", 8.0, 440.0);
    REQUIRE(one);

    Harness h;
    h.settings.setNotificationsEnable(true);
    // Cog's default is repeat-all, under which a playlist of one never ends.
    h.settings.setRepeatMode(static_cast<int>(RepeatMode::None));
    h.session.settingChanged("repeat");
    h.add({*one});
    const TrackId id = h.session.playlist().entries().front().id;

    h.session.playback().playTrack(id);
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return !h.tracks.empty() && h.tracks.front().id == id; },
        std::chrono::seconds(10)));
    CHECK(h.session.currentTrack() == id);
    CHECK(h.tracks.front().title == "plays");
    CHECK_FALSE(h.tracks.front().looping);

    // Announced once, whatever the seam does.
    REQUIRE(h.loop.waitFor(h.session, [&] { return !h.announcements.empty(); },
                           std::chrono::seconds(5)));
    CHECK(h.announcements.size() == 1);
    CHECK(h.announcements.front().find("plays") == 0);
    CHECK(h.announcements.front().find("Session Test - Fixtures") != std::string::npos);

    // The clock moves, on the session's tick.
    REQUIRE(h.loop.waitFor(h.session, [&] { return h.lastPosition > 0.2; },
                           std::chrono::seconds(10)));

    // And the end of the track is a stop: nothing current, nothing playing.
    REQUIRE(h.loop.waitFor(
        h.session,
        [&] { return h.session.currentTrack() == kInvalidTrackId && !h.session.playback().playing(); },
        std::chrono::seconds(20)));
    CHECK(h.tracks.back().id == kInvalidTrackId);
    CHECK(h.settings.LastPlaybackStatus() == 0);
}

TEST_CASE("a lone track under repeat-all comes round as one listen, looping",
          "[uicore][session]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto one = makeFlac("loops", 0.6, 440.0);
    REQUIRE(one);

    Harness h;
    h.settings.setNotificationsEnable(true);
    h.settings.setRepeatMode(static_cast<int>(RepeatMode::All));
    h.session.settingChanged("repeat");
    h.add({*one});
    const TrackId id = h.session.playlist().entries().front().id;

    h.session.playback().playTrack(id);
    // The seam brings the same entry round: the second announcement of it is
    // flagged as looping, which is what stops an overnight loop counting as a
    // play a minute -- and the notification does not repeat.
    REQUIRE(h.loop.waitFor(
        h.session,
        [&] {
            int seen = 0;
            for (const auto& event : h.tracks) {
                if (event.id == id) {
                    ++seen;
                }
            }
            return seen >= 2;
        },
        std::chrono::seconds(20)));
    bool sawLoop = false;
    for (const auto& event : h.tracks) {
        sawLoop = sawLoop || (event.id == id && event.looping);
    }
    CHECK(sawLoop);
    CHECK(h.announcements.size() == 1);
    h.session.playback().stop();
    h.loop.waitFor(h.session, [&] { return !h.session.playback().playing(); },
                   std::chrono::seconds(5));
}

TEST_CASE("selection follows playback through revealRequested", "[uicore][session]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto one = makeFlac("follow", 0.5, 440.0);
    REQUIRE(one);

    Harness h;
    h.settings.setSelectionFollowsPlayback(true);
    h.add({*one});
    const TrackId id = h.session.playlist().entries().front().id;

    h.session.playback().playTrack(id);
    REQUIRE(h.loop.waitFor(h.session, [&] { return !h.revealed.empty(); },
                           std::chrono::seconds(10)));
    CHECK(h.revealed.front() == id);
    h.session.playback().stop();
    h.loop.waitFor(h.session, [&] { return !h.session.playback().playing(); },
                   std::chrono::seconds(5));
}

TEST_CASE("setting effects reach the playlist and the frontend", "[uicore][session]") {
    Harness h;

    h.settings.setRepeatMode(static_cast<int>(RepeatMode::All));
    h.session.settingChanged("repeat");
    CHECK(h.session.playlist().repeat() == RepeatMode::All);
    REQUIRE(!h.effects.empty());
    CHECK(h.effects.back() == app::Effect::PlaylistMode);

    // The raw volume row: the engine and the slider both follow.
    h.settings.setVolume(0.25);
    h.session.settingChanged("volume");
    REQUIRE(!h.volumes.empty());
    CHECK(h.volumes.back() == 0.25);
    CHECK(h.effects.back() == app::Effect::Volume);

    // An unknown key is None, and is still published so nothing is lost.
    h.session.settingChanged("xpcog.gtk.window.geometry");
    CHECK(h.effects.back() == app::Effect::None);
}

TEST_CASE("the session leaves the playlist and the position for the next one",
          "[uicore][session]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto one = makeFlac("persist", 2.0, 440.0);
    REQUIRE(one);

    std::filesystem::path data;
    {
        Harness h;
        data = h.data;
        h.add({*one});
        const TrackId id = h.session.playlist().entries().front().id;
        h.session.playback().playTrack(id);
        REQUIRE(h.loop.waitFor(h.session, [&] { return h.lastPosition > 0.3; },
                               std::chrono::seconds(10)));
        h.session.save();
        // A position, and a playlist row, in the store and the library.
        const std::string position = h.settings.rawValue("xpcog.playback.position");
        CHECK(!position.empty());
        CHECK(std::stod(position) > 0.3);
        CHECK(h.settings.LastPlaybackStatus() == 1);
        h.session.playback().stop();
        h.loop.waitFor(h.session, [&] { return !h.session.playback().playing(); },
                       std::chrono::seconds(5));
    }

    // The library the first session wrote is a playlist the next one loads.
    {
        Library library;
        REQUIRE(library.open((data / "library.db").string()));
        Playlist saved;
        REQUIRE(library.loadPlaylist(saved));
        REQUIRE(saved.size() == 1);
        CHECK(saved.entries().front().title() == "persist");
    }

    // A second session over the same data directory finds it and, with the
    // last session not stopped, asks for its track to be revealed. A memory
    // store is per session, so the one key start() reads is carried over by
    // hand.
    Session::Options o;
    o.dataDirectory  = data.string();
    o.cacheDirectory = (data / "cache").string();
    o.makeOutput     = [](RingBuffer& ring) { return makeOfflineOutput(ring, 8.0); };
    Loop     loop;
    auto     store = makeMemorySettingsStore();
    Settings settings(*store);
    settings.setLastPlaybackStatus(1);
    Session              session(registry(), settings, loop.dispatcher(), o);
    std::vector<TrackId> revealed;
    const Subscription   reveal =
        session.revealRequested.connect([&](TrackId id) { revealed.push_back(id); });
    session.start();
    REQUIRE(session.playlist().size() == 1);
    REQUIRE(revealed.size() == 1);
    CHECK(revealed.front() == session.playlist().entries().front().id);
    // Resume is off by default, so nothing starts.
    loop.drain();
    CHECK_FALSE(session.playback().playing());
}

TEST_CASE("a new playlist is shown, numbered, and holds copies of what it was made from",
          "[uicore][session][playlist]") {
    Harness h;
    Playlist& first = h.session.playlist();
    PlaylistEntry entry;
    entry.url = Url::fromLocalPath("/music/one.flac");
    const TrackId original = first.add(entry);
    first.enqueue(original);

    const PlaylistSet::Id id = h.session.newPlaylist({original});

    CHECK(h.session.playlists().shownId() == id);
    CHECK(h.session.playlistTitle(id) == "Playlist 2");
    REQUIRE(h.session.playlist().size() == 1);
    const PlaylistEntry& copy = h.session.playlist().at(0);
    CHECK(copy.id != original);
    CHECK_FALSE(copy.queued());

    // The first has no name of its own, and the view has followed the tab.
    CHECK(h.session.playlistTitle(PlaylistSet::kFirstId) == "Playlist");
    CHECK(h.session.view().rowCount() == 1);
}

TEST_CASE("each playlist keeps its own undo", "[uicore][session][playlist]") {
    Harness h;
    PlaylistEntry entry;
    entry.url = Url::fromLocalPath("/music/one.flac");
    h.session.commands().insert({entry}, 0);
    REQUIRE(h.session.undo().canUndo());

    const PlaylistSet::Id second = h.session.newPlaylist();
    CHECK_FALSE(h.session.undo().canUndo());

    h.session.playlists().show(PlaylistSet::kFirstId);
    REQUIRE(h.session.undo().canUndo());
    h.session.undo().undo();
    CHECK(h.session.playlist().empty());

    // And deleting a playlist takes its history with it.
    h.session.playlists().show(second);
    h.session.commands().insert({entry}, 0);
    h.session.deletePlaylist(second);
    CHECK(h.session.playlists().size() == 1);
    CHECK_FALSE(h.session.undo().canUndo());
    CHECK(h.session.undo().canRedo());
}

TEST_CASE("the tab that was on screen comes back", "[uicore][session][playlist]") {
    Harness h;
    h.session.newPlaylist();
    h.session.newPlaylist();
    h.session.showPlaylistOffset(-1);
    CHECK(h.session.settings().ShownPlaylist() == h.session.playlists().at(1).id);
    h.session.showPlaylistOffset(2);
    CHECK(h.session.playlists().shownId() == h.session.playlists().at(0).id);
}

TEST_CASE("a scan lands in the playlist it was started from", "[uicore][session][playlist]") {
    if (!test::haveTool("flac")) {
        SKIP("flac not installed");
    }
    const auto one = makeFlac("tab-scan", 0.2, 440.0);
    REQUIRE(one);

    Harness h;
    h.session.addUrls({Url::fromLocalPath(*one)});
    h.session.newPlaylist();
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished == 1 && !h.session.scanning(); },
        std::chrono::seconds(20)));

    CHECK(h.session.playlist().empty());
    CHECK(h.session.playlists().playlist(PlaylistSet::kFirstId)->size() == 1);
}

TEST_CASE("Last.fm is set up only when the build enables it", "[uicore][session][lastfm]") {
    // Disabled, not removed: the build switch decides whether the session has
    // an account and a scrobbler for it, and with neither the preferences
    // dialogs leave the page out. ListenBrainz is set up either way.
    Harness h;
#if XPCOG_WITH_LASTFM
    CHECK(h.session.lastFm() != nullptr);
    CHECK(h.session.scrobbler() != nullptr);
#else
    CHECK(h.session.lastFm() == nullptr);
    CHECK(h.session.scrobbler() == nullptr);
#endif
    CHECK(h.session.listenBrainz() != nullptr);
}

TEST_CASE("the tab on screen survives a restart", "[uicore][session][playlist]") {
    std::filesystem::path data;
    PlaylistSet::Id       second = 0;
    {
        Harness h;
        data   = h.data;
        second = h.session.newPlaylist();
        PlaylistEntry entry;
        entry.url = Url::fromLocalPath("/music/one.flac");
        h.session.playlists().playlist(PlaylistSet::kFirstId)->add(entry);
        h.session.save();
    }

    Session::Options o;
    o.dataDirectory  = data.string();
    o.cacheDirectory = (data / "cache").string();
    o.makeOutput     = [](RingBuffer& ring) { return makeOfflineOutput(ring, 8.0); };
    Loop     loop;
    auto     store = makeMemorySettingsStore();
    Settings settings(*store);
    settings.setShownPlaylist(static_cast<int>(second));
    Session session(registry(), settings, loop.dispatcher(), o);
    session.start();

    CHECK(session.playlists().size() == 2);
    CHECK(session.playlists().shownId() == second);
}

TEST_CASE("Play starts from the playlist on screen", "[uicore][session][playlist]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto one = makeFlac("play-shown", 1.0, 440.0);
    REQUIRE(one);

    // The first playlist stays empty, which is how a fresh install begins.
    Harness h;
    const PlaylistSet::Id second = h.session.newPlaylist();
    h.add({*one});
    REQUIRE(h.session.playlist().size() == 1);

    h.session.playback().playPause();
    REQUIRE(h.loop.waitFor(h.session, [&] { return h.session.playback().playing(); },
                           std::chrono::seconds(10)));
    CHECK(h.session.playlists().playingId() == second);

    h.session.playback().stop();
    h.loop.waitFor(h.session, [&] { return !h.session.playback().playing(); },
                   std::chrono::seconds(5));
}

TEST_CASE("reloading a track reaches every copy of it", "[uicore][session][playlist]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto one = makeFlac("reload-copies", 0.2, 440.0);
    REQUIRE(one);

    Harness h;
    h.add({*one});
    const TrackId original = h.session.playlist().entries().front().id;
    h.session.newPlaylist({original});
    const TrackId copy = h.session.playlist().entries().front().id;

    Playlist& first = *h.session.playlists().playlist(PlaylistSet::kFirstId);
    first.update(original, [](PlaylistEntry& entry) { entry.year = 1; });
    h.session.playlist().update(copy, [](PlaylistEntry& entry) { entry.year = 1; });

    const int before = h.scansFinished;
    h.session.reloadTracks({copy});
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before && !h.session.scanning(); },
        std::chrono::seconds(20)));

    CHECK(h.session.playlist().find(copy)->year != 1);
    CHECK(first.find(original)->year != 1);
}

TEST_CASE("editing tags rewrites the file and reloads every copy of it",
          "[uicore][session][playlist][tags]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto one = makeFlac("edit-tags", 0.2, 440.0);
    REQUIRE(one);

    Harness h;
    h.add({*one});
    const TrackId original = h.session.playlist().entries().front().id;
    h.session.newPlaylist({original});
    const TrackId copy = h.session.playlist().entries().front().id;

    // One save per file: both rows are the same file, and two writes of the
    // same bytes would leave the mtime+size cache key with nothing new for
    // the reload to notice. Searches go through playlists(), not playlist():
    // the shown tab is the copy's, and the original lives on the first.
    MetadataMap tags = h.session.playlists().find(original)->fullTagMap();
    tags.set("genre", "Synthwave");
    const int beforeReloads = h.scansFinished;
    h.session.editTags({original, copy}, tags);
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > beforeReloads && !h.session.scanning(); },
        std::chrono::seconds(20)));

    CHECK(h.session.playlists().find(original)->genre.view() == "Synthwave");
    CHECK(h.session.playlists().find(copy)->genre.view() == "Synthwave");

    // What the file answers is what the row keeps: a tag written straight to
    // the file, with no session or PlaylistEntry in the way.
    const MetadataMap onDisk = h.session.registry().readMetadata(
        Url::fromLocalPath(*one));
    CHECK(onDisk.first("genre") == "Synthwave");

    // Unchanged by then, so the same map again writes nothing and starts no
    // scan. The dirty check is what makes the command safe to run twice.
    MetadataMap again = h.session.playlists().find(original)->fullTagMap();
    h.session.editTags({original}, again);
    CHECK(h.scansFinished == beforeReloads + 1);
    CHECK(h.statusLines.back() == h.session.statusSummary());
}

TEST_CASE("a merge write leaves the tags the payload does not mention",
          "[uicore][session][playlist][tags]") {
    if (!test::haveTool("flac")) {
        SKIP("flac encoder not on PATH");
    }
    const auto one = makeFlac("merge-tags", 0.2, 440.0);
    REQUIRE(one);

    Harness h;
    h.add({*one});
    const TrackId id = h.session.playlist().entries().front().id;

    // What the dialog would be handed: the file's own answer to a raw read,
    // plus the probe's report of what it can hold.
    const auto sources = h.session.tagEditorSources({id});
    REQUIRE(sources.size() == 1);
    CHECK(sources.front().caps.writable);
    CHECK(sources.front().fileTags.first("artist") == "Session Test");

    // One row added, one cleared: the whole edit is two keys, and the batch
    // path writes only those two.
    TagEditorModel model(sources);
    model.setJoined(TagEditorModel::Field::Genre, "Ambient");
    model.setJoined(TagEditorModel::Field::Album, "");
    const MetadataMap changes = model.buildChanges();
    REQUIRE(changes.size() == 2);

    const int before = h.scansFinished;
    h.session.editTags({id}, changes, Session::TagEditMode::merge);
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before && !h.session.scanning(); },
        std::chrono::seconds(20)));

    // The names the payload never mentioned survived a merge write -- the
    // difference from the replace case above, where the map is the whole
    // truth and the strip takes everything else away.
    const MetadataMap onDisk = h.session.registry().readMetadata(Url::fromLocalPath(*one));
    CHECK(onDisk.first("genre") == "Ambient");
    CHECK(onDisk.first("artist") == "Session Test");
    CHECK(onDisk.first("title") == "merge-tags");

    // A cleared row arrives as an empty value list, which the writer reads as
    // "delete this key" rather than as a tag holding one empty string.
    CHECK_FALSE(onDisk.contains("album"));
    CHECK(h.session.playlists().find(id)->album.view().empty());
    CHECK(h.session.playlists().find(id)->genre.view() == "Ambient");

    // The same edit again changes nothing, so it writes nothing and starts no
    // scan: the dirty check has to apply the payload to know that.
    h.session.editTags({id}, changes, Session::TagEditMode::merge);
    CHECK(h.scansFinished == before + 1);
}

TEST_CASE("an edit behind a parked undo history drops it", "[uicore][session][playlist]") {
    Harness h;
    PlaylistEntry one;
    one.url = Url::fromLocalPath("/music/one.flac");
    PlaylistEntry two;
    two.url = Url::fromLocalPath("/music/two.flac");
    h.session.commands().insert({one, two}, 0);
    const std::vector<TrackId> tracks = {h.session.playlist().at(0).id,
                                         h.session.playlist().at(1).id};
    h.session.commands().randomize();

    h.session.newPlaylist(tracks);
    h.session.addToPlaylist({h.session.playlist().at(0).id}, PlaylistSet::kFirstId);

    h.session.playlists().show(PlaylistSet::kFirstId);
    CHECK_FALSE(h.session.undo().canUndo());
    CHECK(h.session.playlist().size() == 3);
}

TEST_CASE("a chapter row opens the editor on its file; a cue track does not",
          "[uicore][session][tags][chapters]") {
    const auto book = makeMp3("chapter-gate");
    if (!book) {
        SKIP("ffmpeg or libmp3lame not on PATH");
    }
    REQUIRE(putChapters(*book, threeChapters()));

    Harness h;
    h.add({*book});
    REQUIRE(h.session.playlist().size() == 3);
    const TrackId second = h.session.playlist().at(1).id;
    const TrackId third  = h.session.playlist().at(2).id;

    const auto sources = h.session.tagEditorSources({second});
    REQUIRE(sources.size() == 1);
    CHECK(sources.front().entry.url.fragment() == "1");
    CHECK(sources.front().chapterIndex == 1);
    CHECK(sources.front().caps.chapters);
    CHECK(sources.front().fileChapters.size() == 3);

    // Several chapters of one book are one file's editor, not a batch.
    CHECK(h.session.tagEditorSources({second, third}).size() == 1);

    // A cue sheet's tracks -- a .cue's, or an embedded sheet's .flac#NN --
    // have no file of their own to write.
    PlaylistEntry cue;
    cue.url = *Url::parse("file:///music/album.cue#3");
    PlaylistEntry flacCue;
    flacCue.url = *Url::parse("file:///music/album.flac#01");
    h.session.commands().insert({cue, flacCue}, 0);
    const TrackId cueId   = h.session.playlist().at(0).id;
    const TrackId flacId  = h.session.playlist().at(1).id;
    CHECK(h.session.tagEditorSources({cueId, flacId}).empty());
    CHECK_FALSE(app::Session::tagFileUrl(cue.url).has_value());
    CHECK_FALSE(app::Session::tagFileUrl(flacCue.url).has_value());
    CHECK(app::Session::tagFileUrl(h.session.playlist().at(2).url)->fragment().empty());
}

TEST_CASE("a chapter save reports the row change, and rebuild replaces the rows",
          "[uicore][session][playlist][tags][chapters]") {
    const auto book = makeMp3("chapter-save");
    if (!book) {
        SKIP("ffmpeg or libmp3lame not on PATH");
    }

    Harness h;
    h.add({*book});  // no chapters yet: one whole-file row
    REQUIRE(h.session.playlist().size() == 1);
    const TrackId whole = h.session.playlist().at(0).id;

    std::vector<std::vector<Url>> reported;
    h.subscriptions.push_back(h.session.chaptersChanged.connect(
        [&reported](const std::vector<Url>& files) { reported.push_back(files); }));

    const ChapterList chapters = threeChapters();
    const MetadataMap tags     = h.session.playlists().find(whole)->fullTagMap();
    const int         before   = h.scansFinished;
    h.session.editTags({whole}, tags, Session::TagEditMode::replace, &chapters);
    REQUIRE(reported.size() == 1);
    CHECK(reported.front() == std::vector<Url>{Url::fromLocalPath(*book)});
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before && !h.session.scanning(); },
        std::chrono::seconds(20)));
    // The reload matches rows by exact URL: the row set is still the old one.
    CHECK(h.session.playlist().size() == 1);

    h.session.rebuildChapterRows(reported.front());
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before + 1 && !h.session.scanning(); },
        std::chrono::seconds(20)));
    REQUIRE(h.session.playlist().size() == 3);
    CHECK(h.session.playlist().at(0).url.fragment() == "0");
    CHECK(h.session.playlist().at(1).url.fragment() == "1");
    CHECK(h.session.playlist().at(2).url.fragment() == "2");
    // The chapter's own title, which the decoder answers for its span.
    CHECK(h.session.playlist().at(1).title() == "Two");
}

TEST_CASE("a rebuild reaches every playlist at the first old row's position",
          "[uicore][session][playlist][tags][chapters]") {
    const auto book = makeMp3("chapter-rebuild-copies");
    if (!book) {
        SKIP("ffmpeg or libmp3lame not on PATH");
    }

    Harness h;
    h.add({*book});
    const TrackId whole = h.session.playlist().at(0).id;
    PlaylistEntry neighbor;
    neighbor.url = Url::fromLocalPath("/music/neighbor.flac");
    h.session.commands().insert({neighbor}, 1);
    h.session.newPlaylist({whole});  // the copy's playlist is now shown

    std::vector<std::vector<Url>> reported;
    h.subscriptions.push_back(h.session.chaptersChanged.connect(
        [&reported](const std::vector<Url>& files) { reported.push_back(files); }));

    const ChapterList chapters = threeChapters();
    const MetadataMap tags     = h.session.playlists().find(whole)->fullTagMap();
    const int         before   = h.scansFinished;
    h.session.editTags({whole}, tags, Session::TagEditMode::replace, &chapters);
    REQUIRE(reported.size() == 1);
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before && !h.session.scanning(); },
        std::chrono::seconds(20)));

    h.session.rebuildChapterRows(reported.front());
    // One reload scan, then one rebuild per playlist holding the file.
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before + 2 && !h.session.scanning(); },
        std::chrono::seconds(20)));

    Playlist& first = *h.session.playlists().playlist(PlaylistSet::kFirstId);
    REQUIRE(first.size() == 4);
    CHECK(first.at(0).url.fragment() == "0");
    CHECK(first.at(1).url.fragment() == "1");
    CHECK(first.at(2).url.fragment() == "2");
    CHECK(first.at(3).url == neighbor.url);
    REQUIRE(h.session.playlist().size() == 3);
    CHECK(h.session.playlist().at(0).url.fragment() == "0");
}

TEST_CASE("removing chapters rebuilds the file back to one row",
          "[uicore][session][playlist][tags][chapters]") {
    const auto book = makeMp3("chapter-removal");
    if (!book) {
        SKIP("ffmpeg or libmp3lame not on PATH");
    }
    REQUIRE(putChapters(*book, threeChapters()));

    Harness h;
    h.add({*book});
    REQUIRE(h.session.playlist().size() == 3);

    std::vector<std::vector<Url>> reported;
    h.subscriptions.push_back(h.session.chaptersChanged.connect(
        [&reported](const std::vector<Url>& files) { reported.push_back(files); }));

    const ChapterList none;  // empty: removal, not "leave alone"
    const MetadataMap tags;
    const int         before = h.scansFinished;
    h.session.editTags({h.session.playlist().at(0).id}, tags, Session::TagEditMode::replace,
                       &none);
    REQUIRE(reported.size() == 1);
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before && !h.session.scanning(); },
        std::chrono::seconds(20)));

    h.session.rebuildChapterRows(reported.front());
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before + 1 && !h.session.scanning(); },
        std::chrono::seconds(20)));
    REQUIRE(h.session.playlist().size() == 1);
    CHECK(h.session.playlist().at(0).url.fragment().empty());
    CHECK(registry().readChapters(Url::fromLocalPath(*book)).empty());
}

TEST_CASE("an unchanged chapter payload writes nothing",
          "[uicore][session][playlist][tags][chapters]") {
    const auto book = makeMp3("chapter-unchanged");
    if (!book) {
        SKIP("ffmpeg or libmp3lame not on PATH");
    }
    // One chapter: the container does not expand a single one, so the row
    // is the whole file and its map is the file's own.
    REQUIRE(putChapters(*book, ChapterList{chapterAt(0, "Only")}));

    Harness h;
    h.add({*book});
    REQUIRE(h.session.playlist().size() == 1);
    const TrackId whole = h.session.playlist().at(0).id;

    std::vector<std::vector<Url>> reported;
    h.subscriptions.push_back(h.session.chaptersChanged.connect(
        [&reported](const std::vector<Url>& files) { reported.push_back(files); }));

    const MetadataMap tags = h.session.playlists().find(whole)->fullTagMap();
    const ChapterList same = registry().readChapters(Url::fromLocalPath(*book));
    const int         before = h.scansFinished;
    h.session.editTags({whole}, tags, Session::TagEditMode::replace, &same);
    CHECK(h.scansFinished == before);
    CHECK(reported.empty());

    // A renamed chapter is a change even with the tags untouched -- the
    // write and its reload happen. The row set does not change (one chapter
    // is still one whole-file row), so there is nothing to report.
    ChapterList renamed = same;
    renamed[0].title    = "A new name";
    h.session.editTags({whole}, tags, Session::TagEditMode::replace, &renamed);
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before && !h.session.scanning(); },
        std::chrono::seconds(20)));
    CHECK(reported.empty());
    CHECK(registry().readChapters(Url::fromLocalPath(*book)).front().title == "A new name");
}

TEST_CASE("rebuilding under the playing row keeps the playlist's removal semantics",
          "[uicore][session][playlist][tags][chapters]") {
    const auto book = makeMp3("chapter-playing");
    if (!book) {
        SKIP("ffmpeg or libmp3lame not on PATH");
    }

    Harness h;
    h.add({*book});
    const TrackId whole = h.session.playlist().at(0).id;
    h.session.playback().playTrack(whole);
    REQUIRE(h.loop.waitFor(h.session, [&] { return h.session.playback().playing(); },
                           std::chrono::seconds(5)));

    std::vector<std::vector<Url>> reported;
    h.subscriptions.push_back(h.session.chaptersChanged.connect(
        [&reported](const std::vector<Url>& files) { reported.push_back(files); }));

    const ChapterList chapters = threeChapters();
    const MetadataMap tags     = h.session.playlists().find(whole)->fullTagMap();
    const int         before   = h.scansFinished;
    h.session.editTags({whole}, tags, Session::TagEditMode::replace, &chapters);
    REQUIRE(reported.size() == 1);
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before && !h.session.scanning(); },
        std::chrono::seconds(20)));

    h.session.rebuildChapterRows(reported.front());
    REQUIRE(h.loop.waitFor(
        h.session, [&] { return h.scansFinished > before + 1 && !h.session.scanning(); },
        std::chrono::seconds(20)));
    REQUIRE(h.session.playlist().size() == 3);
    CHECK(h.session.playlists().find(whole) == nullptr);

    // Repeat is All by default, as Cog's is: the engine finishes the span it
    // already holds and carries on into one of the file's new rows rather
    // than stopping on the removed one -- the resume rule a listener removing
    // the playing row gets, applied to a rebuild.
    CHECK(h.loop.waitFor(
        h.session,
        [&] {
            const TrackId now = h.session.currentTrack();
            return now != whole && now != kInvalidTrackId && h.session.playback().playing();
        },
        std::chrono::seconds(10)));
    CHECK(h.session.playlist().find(h.session.currentTrack()) != nullptr);
    CHECK(h.session.playlist().size() == 3);
    h.session.playback().stop();
}
