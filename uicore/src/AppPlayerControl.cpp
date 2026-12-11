#include "AppPlayerControl.hpp"

#include "PlaybackController.hpp"
#include "SettingEffect.hpp"
#include "SignalChain.hpp"
#include "Translations.hpp"

#include "xpcog/core/Settings.hpp"
#include "xpcog/core/audio/Equalizer.hpp"
#include "xpcog/core/audio/EqualizerPresets.hpp"
#include "xpcog/core/library/Library.hpp"
#include "xpcog/core/library/Playlist.hpp"
#include "xpcog/core/library/PlaylistView.hpp"
#include "xpcog/core/remote/Token.hpp"

#include <algorithm>
#include <charconv>
#include <variant>
#include <cmath>
#include <exception>
#include <span>
#include <string>
#include <array>
#include <utility>

namespace xpcog::app {
namespace {

using remote::Outcome;

/// Repeat and shuffle as names rather than as Cog's enum values.
///
/// The numbers are stored, because settings.def keeps Cog's keys and Cog's
/// values so a plist imports verbatim. They are not the API's to expose: a
/// client should not have to learn that shuffle 1 means albums.
constexpr std::array<std::pair<const char*, RepeatMode>, 4> kRepeatNames{{
    {"none", RepeatMode::None},
    {"one", RepeatMode::One},
    {"album", RepeatMode::Album},
    {"all", RepeatMode::All},
}};

constexpr std::array<std::pair<const char*, ShuffleMode>, 3> kShuffleNames{{
    {"off", ShuffleMode::Off},
    {"albums", ShuffleMode::Albums},
    {"all", ShuffleMode::All},
}};

std::string nameOf(RepeatMode mode) {
    for (const auto& [name, value] : kRepeatNames) {
        if (value == mode) {
            return name;
        }
    }
    return "none";
}

std::string nameOf(ShuffleMode mode) {
    for (const auto& [name, value] : kShuffleNames) {
        if (value == mode) {
            return name;
        }
    }
    return "off";
}

std::optional<RepeatMode> repeatFrom(std::string_view name) {
    for (const auto& [text, value] : kRepeatNames) {
        if (name == text) {
            return value;
        }
    }
    return std::nullopt;
}

std::optional<ShuffleMode> shuffleFrom(std::string_view name) {
    for (const auto& [text, value] : kShuffleNames) {
        if (name == text) {
            return value;
        }
    }
    return std::nullopt;
}

remote::TrackSummary baseSummary(const PlaylistEntry& entry) {
    remote::TrackSummary track;
    track.id         = entry.id;
    track.url        = entry.url.toString();
    track.title      = entry.title();
    track.artist     = entry.artist.str();
    track.album      = entry.album.str();
    track.duration   = entry.duration();
    track.track      = entry.track;
    track.disc       = entry.disc;
    track.playCount  = entry.playCount;
    track.queued     = entry.queued();
    track.stopAfter  = entry.stopAfter;
    track.error      = entry.error;
    track.hasArtwork = !entry.artHash.empty();
    return track;
}

/// A playlist's id as the API spells it. Text, because Cog's are, and a client
/// written against Cog treats them as opaque.
std::string idText(PlaylistSet::Id id) { return std::to_string(id); }

std::optional<PlaylistSet::Id> idFrom(std::string_view text) {
    PlaylistSet::Id id = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
    if (error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return id;
}

std::string_view stateName(SignalStage::State state) {
    switch (state) {
        case SignalStage::State::Passing:
            return "passes";
        case SignalStage::State::Changing:
            return "modifies";
        case SignalStage::State::Off:
            return "bypassed";
    }
    return "passes";
}

}  // namespace

AppPlayerControl::AppPlayerControl(PlaybackController& playback, PlaylistSet& playlists,
                                   PlaylistView& view, AppCommands& commands,
                                   Settings& settings, RemoteJobs& jobs,
                                   Library* library, ScanStarter startScan)
    : playback_(playback),
      playlists_(playlists),
      view_(view),
      commands_(commands),
      settings_(settings),
      jobs_(jobs),
      library_(library),
      startScan_(std::move(startScan)),
      // The same generator the access token uses. It is not a secret -- it is
      // published in every status -- but it does need to differ between two runs
      // that happen to start in the same second, which a clock does not
      // guarantee.
      sessionId_(remote::generateRemoteToken().substr(0, 16)) {
    playlistWatch_ = playlists_.observeContent(
        [this](PlaylistSet::Id, const Playlist::Change&) { ++revision_; });
    playlistsWatch_ = playlists_.observe([this](const PlaylistSet::Change&) { ++revision_; });
}

remote::Status AppPlayerControl::status() {
    remote::Status status;
    status.playing          = playback_.playing();
    status.paused           = playback_.paused();
    status.currentTrack     = playback_.currentTrack();
    status.position         = playback_.position();
    status.duration         = playback_.duration();
    status.volume           = playback_.volume();
    if (const PlaylistEntry* entry = playlists_.find(status.currentTrack)) {
        status.seekable = entry->properties.seekable;
    }
    status.shownPlaylist    = idText(playlists_.shownId());
    status.playingPlaylist  = idText(playlists_.playingId());
    status.repeat           = nameOf(playlists_.shown().repeat());
    status.shuffle          = nameOf(playlists_.shown().shuffle());
    status.stopAfterCurrent = playlists_.shown().stopAfterCurrent();
    status.playlistSize     = playlists_.shown().size();
    status.playlistRevision = revision_;
    status.sessionId        = sessionId_;
    return status;
}

// Every command below asks busy() first. PlaybackController declines silently
// while a start is in flight, and answering 200 for a command that did nothing
// is the first place this API would lie.
remote::Outcome AppPlayerControl::play(std::optional<TrackId> id) {
    if (playback_.busy()) {
        return Outcome::Busy;
    }
    if (id) {
        if (playlists_.find(*id) == nullptr) {
            return Outcome::NotFound;
        }
        playback_.playTrack(*id);
        return Outcome::Ok;
    }
    if (playback_.paused()) {
        playback_.playPause();
        return Outcome::Ok;
    }
    if (playback_.playing()) {
        return Outcome::Ok;
    }
    // Nothing loaded and nothing named: start at the playlist's current entry,
    // which is what pressing Play in the window does.
    if (const std::optional<TrackId> current = playlists_.shown().current()) {
        playback_.playTrack(*current);
        return Outcome::Ok;
    }
    if (playlists_.shown().size() == 0) {
        return Outcome::NotFound;
    }
    playback_.playTrack(playlists_.shown().at(0).id);
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::pause() {
    if (playback_.busy()) {
        return Outcome::Busy;
    }
    if (playback_.playing() && !playback_.paused()) {
        playback_.playPause();
    }
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::playPause() {
    if (playback_.busy()) {
        return Outcome::Busy;
    }
    playback_.playPause();
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::stop() {
    if (playback_.busy()) {
        return Outcome::Busy;
    }
    playback_.stop();
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::next() {
    if (playback_.busy()) {
        return Outcome::Busy;
    }
    playback_.next();
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::previous() {
    if (playback_.busy()) {
        return Outcome::Busy;
    }
    playback_.previous();
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::seek(double seconds) {
    if (playback_.busy()) {
        return Outcome::Busy;
    }
    if (!playback_.playing()) {
        return Outcome::Rejected;
    }
    playback_.seek(seconds);
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::setVolume(double linear) {
    playback_.setVolume(linear);
    // Through the settings key as well, so the slider and the OS's now-playing
    // entry follow -- that fan-out is Effect::Volume's job and it is reached the
    // same way the preferences pane reaches it.
    settings_.setRawValue("volume", std::to_string(linear));
    settingChanged.publish("volume");
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::setOrder(std::optional<std::string> repeat,
                                           std::optional<std::string> shuffle,
                                           std::optional<bool> stopAfterCurrent) {
    // Validated before anything is written, so a request naming one good mode
    // and one bad one changes neither.
    std::optional<RepeatMode>  repeatMode;
    std::optional<ShuffleMode> shuffleMode;
    if (repeat) {
        repeatMode = repeatFrom(*repeat);
        if (!repeatMode) {
            return Outcome::Rejected;
        }
    }
    if (shuffle) {
        shuffleMode = shuffleFrom(*shuffle);
        if (!shuffleMode) {
            return Outcome::Rejected;
        }
    }

    if (repeatMode) {
        settings_.setRawValue("repeat", std::to_string(static_cast<int>(*repeatMode)));
        settingChanged.publish("repeat");
    }
    if (shuffleMode) {
        settings_.setRawValue("shuffle", std::to_string(static_cast<int>(*shuffleMode)));
        settingChanged.publish("shuffle");
    }
    if (stopAfterCurrent) {
        settings_.setRawValue("alwaysStopAfterCurrent",
                              *stopAfterCurrent ? "true" : "false");
        settingChanged.publish("alwaysStopAfterCurrent");
    }
    return Outcome::Ok;
}

remote::TrackSummary AppPlayerControl::summarise(const PlaylistEntry& entry,
                                                 std::size_t          index) const {
    remote::TrackSummary track = baseSummary(entry);
    track.index   = index;
    track.current = entry.id != kInvalidTrackId && entry.id == playback_.currentTrack();
    // The rating is the library's and not the entry's, so it costs a lookup. A
    // page is at most a thousand of them, each by index.
    if (library_ != nullptr) {
        if (const auto record =
                library_->playCount(entry.artist, entry.album, entry.title())) {
            track.rating = static_cast<double>(record->rating);
        }
    }
    return track;
}

std::vector<remote::PlaylistInfo> AppPlayerControl::playlists() {
    std::vector<remote::PlaylistInfo> all;
    all.reserve(playlists_.size());
    for (std::size_t at = 0; at < playlists_.size(); ++at) {
        const PlaylistSet::Item& item = playlists_.at(at);
        remote::PlaylistInfo     info;
        info.id      = idText(item.id);
        // An unnamed playlist is "Playlist" in the window, in the window's
        // language. Here it is the same word untranslated: the API's text does
        // not change with the listener's language.
        info.name    = item.name.empty() ? std::string{"Playlist"} : item.name;
        info.count   = item.playlist->size();
        info.shown   = item.id == playlists_.shownId();
        info.playing = item.id == playlists_.playingId();
        all.push_back(std::move(info));
    }
    return all;
}

remote::Outcome AppPlayerControl::showPlaylist(std::string_view id) {
    const std::optional<PlaylistSet::Id> which = idFrom(id);
    if (!which || playlists_.playlist(*which) == nullptr) {
        return Outcome::NotFound;
    }
    // Playback goes on where it was: showing is not playing.
    playlists_.show(*which);
    return Outcome::Ok;
}

remote::TrackPage AppPlayerControl::tracks(std::size_t offset, std::size_t limit,
                                           std::string_view query,
                                           std::string_view playlist) {
    remote::TrackPage page;

    // Counted against the filtered result rather than the rows, because that is
    // what offset and limit index into. `index` on each entry is the row itself,
    // which is what the entry routes take.
    const auto consider = [&](const PlaylistEntry& entry, std::size_t row) {
        if (!playlistEntryMatches(entry, query)) {
            return;
        }
        const std::size_t matched = page.total++;
        if (entry.id != kInvalidTrackId && entry.id == playback_.currentTrack()) {
            page.currentRow = matched;
        }
        if (matched >= offset && page.items.size() < limit) {
            page.items.push_back(summarise(entry, row));
        }
    };

    const std::optional<PlaylistSet::Id> which =
        playlist.empty() ? std::optional{playlists_.shownId()} : idFrom(playlist);
    if (!which || playlists_.playlist(*which) == nullptr) {
        page.found = false;
        return page;
    }

    if (*which == playlists_.shownId()) {
        // Over the playlist itself rather than through PlaylistView's filter: a
        // remote read must not change what the user is looking at, so the
        // matcher is used without the view's state. The sort is the view's,
        // though, so a client and the window agree on what "row 10" is.
        const std::size_t rows = view_.rowCount();
        for (std::size_t row = 0; row < rows; ++row) {
            if (const PlaylistEntry* entry = view_.entryAt(row)) {
                consider(*entry, row);
            }
        }
        return page;
    }

    // A playlist that is not shown has no view, and so no sort: its own order.
    const Playlist& other = *playlists_.playlist(*which);
    for (std::size_t row = 0; row < other.size(); ++row) {
        consider(other.at(row), row);
    }
    return page;
}

std::optional<TrackId> AppPlayerControl::trackAt(std::size_t index) {
    const PlaylistEntry* entry = index < view_.rowCount() ? view_.entryAt(index) : nullptr;
    return entry == nullptr ? std::nullopt : std::optional{entry->id};
}

remote::Outcome AppPlayerControl::signalPath(remote::SignalPath& path) {
    const SignalReport report = playback_.signalReport();
    if (!report.active) {
        return Outcome::Rejected;
    }

    // The same description the Signal Inspector shows, with the catalogue set
    // aside for as long as it takes to write it.
    const UntranslatedScope english;
    const SignalChain       chain = describeSignal(report);

    path.unchanged = chain.unchanged;
    path.summary   = chain.summary;
    for (const SignalStage& stage : chain.stages) {
        path.stages.push_back(
            {stage.id, stage.name, std::string{stateName(stage.state)}, stage.detail});
        path.description += stage.name;
        path.description += ": ";
        path.description += stage.detail;
        path.description += '\n';
    }
    for (const std::string& line : chain.live) {
        path.description += line;
        path.description += '\n';
    }
    if (!path.description.empty()) {
        path.description.pop_back();
    }

    path.latencySeconds   = report.latencySeconds;
    path.bufferedSeconds  = report.bufferedSeconds;
    path.underruns        = report.underruns;
    path.exclusive        = report.exclusive;
    path.sourceSampleRate = report.source.format.sampleRate;
    path.sourceChannels   = static_cast<int>(report.source.format.channels);
    path.deviceSampleRate = report.device.sampleRate;
    path.deviceChannels   = static_cast<int>(report.device.channels);
    return Outcome::Ok;
}

std::optional<remote::TrackDetail> AppPlayerControl::track(TrackId id) {
    const PlaylistEntry* entry = playlists_.find(id);
    if (entry == nullptr) {
        return std::nullopt;
    }

    remote::TrackDetail detail;
    // The row, when the track is in the shown playlist; a track in another one
    // has no row there and keeps 0, which nothing reads for it.
    std::size_t row = 0;
    for (std::size_t at = 0; at < view_.rowCount(); ++at) {
        if (view_.entryAt(at) == entry) {
            row = at;
            break;
        }
    }
    detail.summary      = summarise(*entry, row);
    detail.filename     = entry->filename();
    detail.year         = entry->year;
    detail.errorMessage = entry->errorMessage;
    detail.lyrics       = entry->unsyncedLyrics.str();
    detail.genre        = entry->genre.str();
    detail.composer     = entry->composer.str();
    detail.date         = entry->date.str();
    detail.comment      = entry->comment.str();
    detail.albumArtist  = entry->albumArtist.str();

    const TrackProperties& properties = entry->properties;
    detail.sampleRate    = properties.format.sampleRate;
    detail.channels      = static_cast<int>(properties.format.channels);
    detail.bitsPerSample = static_cast<int>(properties.format.bitsPerSample);
    detail.bitrateKbps   = properties.bitrateKbps;
    detail.seekable      = properties.seekable;
    detail.lossless      = properties.lossless;
    detail.cuesheet      = properties.cuesheet.has_value();
    detail.codec         = properties.codec.str();

    const auto widen = [](const std::optional<float>& value) {
        return value ? std::optional<double>{*value} : std::nullopt;
    };
    detail.trackGain = widen(properties.replayGain.trackGain);
    detail.trackPeak = widen(properties.replayGain.trackPeak);
    detail.albumGain = widen(properties.replayGain.albumGain);
    detail.albumPeak = widen(properties.replayGain.albumPeak);

    if (library_ != nullptr) {
        if (const auto record =
                library_->playCount(entry->artist, entry->album, entry->title())) {
            detail.firstSeen  = record->firstSeen;
            detail.lastPlayed = record->lastPlayed;
        }
    }

    // Text only. A metadata value is either a list of strings or raw bytes --
    // cover art travels in the same map -- and a picture is not something to put
    // in a JSON string. The artwork routes are where those go.
    for (const MetadataMap::Entry& tag : entry->metadata) {
        if (const auto* text = std::get_if<std::vector<std::string>>(&tag.value)) {
            detail.metadata.emplace_back(tag.key, *text);
        }
    }
    return detail;
}

std::string AppPlayerControl::addUrls(std::vector<std::string>   urls,
                                      std::optional<std::size_t> at) {
    // Handed back to the window: a scan needs the PluginCache and the
    // one-at-a-time queue MainFrame owns, and neither is this class's to hold.
    return startScan_ ? startScan_(std::move(urls), at) : std::string{};
}

remote::Outcome AppPlayerControl::removeTracks(const std::vector<TrackId>& ids) {
    return commands_.remove(ids, Origin::Remote) > 0 ? Outcome::Ok : Outcome::NotFound;
}

remote::Outcome AppPlayerControl::moveTracks(const std::vector<TrackId>& ids,
                                             TrackId                     anchor) {
    // False means the move would change nothing, which is not a failure worth
    // reporting as one.
    commands_.move(ids, anchor, Origin::Remote);
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::randomize() {
    commands_.randomize(Origin::Remote);
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::clearPlaylist() {
    commands_.clear(Origin::Remote);
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::setQueued(const std::vector<TrackId>& ids,
                                            bool                        queued) {
    return commands_.setQueued(ids, queued) > 0 ? Outcome::Ok : Outcome::NotFound;
}

remote::Outcome AppPlayerControl::clearQueue() {
    commands_.clearQueue();
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::setStopAfter(const std::vector<TrackId>& ids,
                                               bool                        stopAfter) {
    return commands_.setStopAfter(ids, stopAfter) > 0 ? Outcome::Ok : Outcome::NotFound;
}

remote::Outcome AppPlayerControl::resetPlayCount(const std::vector<TrackId>& ids) {
    return commands_.resetPlayCount(ids) > 0 ? Outcome::Ok : Outcome::NotFound;
}

remote::Outcome AppPlayerControl::setRating(const std::vector<TrackId>& ids,
                                            std::optional<double>       rating) {
    if (library_ == nullptr) {
        // Ratings live only in the database. Saying so beats reporting a write
        // that had nowhere to go.
        return Outcome::Unsupported;
    }
    if (rating && *rating != 0.0) {
        for (const TrackId id : ids) {
            if (const PlaylistEntry* entry = playlists_.find(id); entry != nullptr) {
                static_cast<void>(
                    library_->setRating(*entry, static_cast<float>(*rating)));
            }
        }
        return Outcome::Ok;
    }
    return commands_.removeRating(ids) > 0 ? Outcome::Ok : Outcome::NotFound;
}

remote::Outcome AppPlayerControl::undo() {
    commands_.undo();
    return Outcome::Ok;
}

remote::Outcome AppPlayerControl::redo() {
    commands_.redo();
    return Outcome::Ok;
}

remote::SettingInfo AppPlayerControl::describe(std::string_view key) const {
    remote::SettingInfo info;
    info.key          = std::string{key};
    info.value        = settings_.rawValue(key);
    info.defaultValue = Settings::defaultValue(key);

    const SettingEffect effect = effectOf(key);
    info.writable    = effect.effect != Effect::Internal;
    info.appliesFrom = std::string{appliesFromName(effect.applies)};

    for (const Settings::Desc& desc : Settings::all()) {
        if (desc.key == key) {
            info.type = std::string{desc.type};
            break;
        }
    }
    return info;
}

std::vector<remote::SettingInfo> AppPlayerControl::settings() {
    std::vector<remote::SettingInfo> all;
    all.reserve(Settings::all().size());
    for (const Settings::Desc& desc : Settings::all()) {
        all.push_back(describe(desc.key));
    }
    return all;
}

std::optional<remote::SettingInfo> AppPlayerControl::setting(std::string_view key) {
    for (const Settings::Desc& desc : Settings::all()) {
        if (desc.key == key) {
            return describe(key);
        }
    }
    return std::nullopt;
}

remote::SettingWrite AppPlayerControl::setSetting(std::string_view key,
                                                  std::string_view value) {
    const std::optional<remote::SettingInfo> existing = setting(key);
    if (!existing) {
        return {Outcome::NotFound, {}, "No setting with that key."};
    }
    if (!existing->writable) {
        // The rule the Advanced pane already applies to the same keys: what the
        // last session did is not a preference, and a peer does not get to
        // revise it.
        return {Outcome::ReadOnly, existing->appliesFrom,
                "That is session state rather than a setting."};
    }

    settings_.setRawValue(key, value);
    // The fan-out. Without this the value is stored and nothing acts on it until
    // the next launch -- which is exactly the bug alwaysStopAfterCurrent was.
    settingChanged.publish(std::string{key});

    return {Outcome::Ok, existing->appliesFrom, {}};
}

remote::EqualizerState AppPlayerControl::equalizer() {
    remote::EqualizerState state;
    state.enabled    = settings_.GraphicEqEnable();
    state.preamp     = settings_.EqPreamp();
    state.trackGenre = settings_.GraphicEqTrackGenre();
    state.preset     = equalizerPresetName(settings_);

    const std::span<const double>      frequencies = Equalizer::bandFrequencies();
    const std::span<const char* const> keys        = Equalizer::bandSettingsKeys();
    for (std::size_t i = 0; i < frequencies.size() && i < keys.size(); ++i) {
        double      gain = 0.0;
        const std::string raw = settings_.rawValue(keys[i]);
        try {
            gain = raw.empty() ? 0.0 : std::stod(raw);
        } catch (const std::exception&) {
            gain = 0.0;
        }
        state.bands.emplace_back(frequencies[i], gain);
    }
    return state;
}

remote::Outcome AppPlayerControl::setEqualizer(
    std::optional<bool> enabled, std::optional<double> preamp,
    const std::vector<std::pair<double, double>>& bands) {
    const std::span<const double>      frequencies = Equalizer::bandFrequencies();
    const std::span<const char* const> keys        = Equalizer::bandSettingsKeys();

    // Every band is checked against the fixed frequencies before anything is
    // written, so a request naming one band this equaliser does not have leaves
    // the curve alone rather than half-applied.
    std::vector<std::pair<std::size_t, double>> resolved;
    for (const auto& [hz, gain] : bands) {
        const auto found = std::find(frequencies.begin(), frequencies.end(), hz);
        if (found == frequencies.end()) {
            return Outcome::Rejected;
        }
        resolved.emplace_back(
            static_cast<std::size_t>(std::distance(frequencies.begin(), found)), gain);
    }

    if (enabled) {
        settings_.setRawValue("GraphicEQenable", *enabled ? "true" : "false");
    }
    if (preamp) {
        settings_.setRawValue("eqPreamp", std::to_string(*preamp));
    }
    for (const auto& [index, gain] : resolved) {
        settings_.setRawValue(keys[index], std::to_string(gain));
    }

    // A curve set by hand is no longer whichever preset the dropdown still names,
    // which is what EqualizerPanel::markCustom() says when a slider moves.
    if (!resolved.empty() || preamp) {
        markEqualizerCustom(settings_);
    }

    // Once, at the end, rather than per key: every one of them lands on the same
    // reload, and this is the key that refreshes the window's sliders too.
    settingChanged.publish("GraphicEQpreset");
    return Outcome::Ok;
}

std::vector<std::string> AppPlayerControl::equalizerPresets() {
    std::vector<std::string> names;
    for (const EqualizerPreset& preset : shippedEqualizerPresets().presets()) {
        names.push_back(preset.name);
    }
    return names;
}

remote::Outcome AppPlayerControl::applyEqualizerPreset(std::string_view name) {
    // The whole of what choosing a preset means -- the curve, the index, and
    // switching the equaliser on unless it is Flat -- lives beside the presets
    // themselves, because the window does the same thing and a policy kept in
    // two places drifts.
    if (!applyEqualizerPresetByName(settings_, name)) {
        return Outcome::NotFound;
    }

    // One announcement, on the key the panel never publishes itself. It carries
    // the DSP reload and the panel refresh together; publishing a band key would
    // reload the engine and leave the window's sliders showing the old curve.
    settingChanged.publish("GraphicEQpreset");
    return Outcome::Ok;
}

bool AppPlayerControl::servesArtwork() { return library_ != nullptr; }

std::shared_ptr<const std::vector<std::byte>> AppPlayerControl::artwork(TrackId id) {
    if (library_ == nullptr) {
        return nullptr;
    }
    const PlaylistEntry* entry = playlists_.find(id);
    if (entry == nullptr || entry->artHash.empty()) {
        return nullptr;
    }
    // Shared rather than copied: a five-megabyte cover copied while the
    // interface thread is held would block every other request behind it.
    return library_->sharedArtwork(entry->artHash);
}

std::optional<remote::JobStatus> AppPlayerControl::job(std::string_view id) {
    return jobs_.find(id);
}

}  // namespace xpcog::app
