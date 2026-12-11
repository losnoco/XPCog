#include "Json.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace xpcog::remote {

namespace {

/// Unix seconds as an RFC 3339 instant, which is what `format: date-time` is.
///
/// By hand rather than through gmtime: that function's thread-safe spelling
/// differs on every platform this builds for, and the arithmetic is ten lines.
std::string instant(std::int64_t seconds) {
    std::int64_t days = seconds / 86400;
    std::int64_t rest = seconds % 86400;
    if (rest < 0) {
        rest += 86400;
        --days;
    }
    // Days since 1970-01-01 to a civil date, after Howard Hinnant.
    days += 719468;
    const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const std::int64_t doe = days - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp  = (5 * doy + 2) / 153;
    const std::int64_t day = doy - (153 * mp + 2) / 5 + 1;
    const std::int64_t month = mp < 10 ? mp + 3 : mp - 9;
    const std::int64_t year  = yoe + era * 400 + (month <= 2 ? 1 : 0);

    char text[32];
    std::snprintf(text, sizeof text, "%04lld-%02lld-%02lldT%02lld:%02lld:%02lldZ",
                  static_cast<long long>(year), static_cast<long long>(month),
                  static_cast<long long>(day), static_cast<long long>(rest / 3600),
                  static_cast<long long>((rest / 60) % 60),
                  static_cast<long long>(rest % 60));
    return text;
}

/// Stars as Cog counts them: whole, 0 to 5.
int stars(double rating) {
    return static_cast<int>(std::lround(std::clamp(rating, 0.0, 5.0)));
}

void putText(nlohmann::json& out, const char* key, const std::string& value) {
    if (!value.empty()) {
        out[key] = value;
    }
}

}  // namespace

const char* stateName(const Status& status) {
    if (!status.playing) {
        return "stopped";
    }
    return status.paused ? "paused" : "playing";
}

nlohmann::json nowPlayingJson(const Status& status,
                              const std::optional<TrackDetail>& track) {
    nlohmann::json out;
    out["status"] = stateName(status);
    // Cog's rule: stopped is the status and nothing else.
    if (!status.playing || status.currentTrack == kInvalidTrackId) {
        out["status"] = "stopped";
        return out;
    }
    out["id"]       = status.currentTrack;
    out["position"] = status.position;
    out["length"]   = status.duration;
    out["seekable"] = status.seekable;
    if (track) {
        putText(out, "title", track->summary.title);
        putText(out, "artist", track->summary.artist);
        putText(out, "album", track->summary.album);
        out["url"]    = track->summary.url;
        out["rating"] = stars(track->summary.rating);
        if (track->summary.duration > 0.0) {
            out["length"] = track->summary.duration;
        }
    }
    return out;
}

nlohmann::json statusJson(const Status& status,
                          const std::optional<TrackDetail>& track) {
    nlohmann::json out;
    out["now_playing"] = nowPlayingJson(status, track);
    out["volume"]      = status.volume * 100.0;
    out["shuffle"]     = status.shuffle;
    out["repeat"]      = status.repeat;
    if (!status.shownPlaylist.empty()) {
        out["shown_playlist"] = status.shownPlaylist;
    }
    if (!status.playingPlaylist.empty()) {
        out["playing_playlist"] = status.playingPlaylist;
    }
    // Not Cog's: what a client holding track ids needs to know they still mean
    // what they meant, and the one transport switch Cog's routes do not carry.
    out["stop_after_current"] = status.stopAfterCurrent;
    out["playlist_revision"]  = status.playlistRevision;
    out["session_id"]         = status.sessionId;
    return out;
}

nlohmann::json entryJson(const TrackSummary& track) {
    nlohmann::json out;
    out["index"] = track.index;
    putText(out, "title", track.title);
    putText(out, "artist", track.artist);
    putText(out, "album", track.album);
    out["url"]     = track.url;
    out["length"]  = track.duration;
    out["rating"]  = stars(track.rating);
    out["queued"]  = track.queued;
    out["current"] = track.current;
    // Not Cog's. The id is what the routes this player adds take.
    out["id"]          = track.id;
    out["stop_after"]  = track.stopAfter;
    out["error"]       = track.error;
    out["has_artwork"] = track.hasArtwork;
    out["play_count"]  = track.playCount;
    return out;
}

nlohmann::json trackInfoJson(const TrackDetail& track, bool rawTags) {
    const TrackSummary& summary = track.summary;
    nlohmann::json      out;
    putText(out, "title", summary.title);
    putText(out, "artist", summary.artist);
    putText(out, "album_artist", track.albumArtist);
    putText(out, "album", summary.album);
    putText(out, "composer", track.composer);
    putText(out, "genre", track.genre);
    putText(out, "date", track.date);
    if (track.year > 0) {
        out["year"] = track.year;
    }
    if (summary.track > 0) {
        out["track"] = summary.track;
    }
    if (summary.disc > 0) {
        out["disc"] = summary.disc;
    }
    putText(out, "comment", track.comment);
    if (summary.duration > 0.0) {
        out["length"] = summary.duration;
    }
    out["url"] = summary.url;
    putText(out, "filename", track.filename);
    if (track.sampleRate > 0.0) {
        out["sample_rate"] = track.sampleRate;
    }
    if (track.channels > 0) {
        out["channels"] = track.channels;
    }
    if (track.bitrateKbps > 0) {
        out["bitrate"] = track.bitrateKbps;
    }
    if (track.bitsPerSample > 0) {
        out["bits_per_sample"] = track.bitsPerSample;
    }
    putText(out, "codec", track.codec);
    if (track.sampleRate > 0.0) {
        // Known only once the file has been opened, which is what a sample
        // rate says has happened.
        out["encoding"] = track.lossless ? "lossless" : "lossy";
    }
    out["cuesheet"] = track.cuesheet;

    nlohmann::json gain = nlohmann::json::object();
    if (track.trackGain) {
        gain["track_gain"] = *track.trackGain;
    }
    if (track.trackPeak) {
        gain["track_peak"] = *track.trackPeak;
    }
    if (track.albumGain) {
        gain["album_gain"] = *track.albumGain;
    }
    if (track.albumPeak) {
        gain["album_peak"] = *track.albumPeak;
    }
    if (!gain.empty()) {
        out["replaygain"] = std::move(gain);
    }

    out["play_count"] = summary.playCount;
    if (track.firstSeen > 0) {
        out["first_seen"] = instant(track.firstSeen);
    }
    if (track.lastPlayed > 0) {
        out["last_played"] = instant(track.lastPlayed);
    }
    out["rating"] = stars(summary.rating);

    if (rawTags) {
        nlohmann::json tags = nlohmann::json::object();
        for (const auto& [key, values] : track.metadata) {
            tags[key] = values;
        }
        out["tags"] = std::move(tags);
    }

    // Not Cog's, and what the Info pane here shows beside the rest.
    out["id"]          = summary.id;
    out["seekable"]    = track.seekable;
    out["queued"]      = summary.queued;
    out["stop_after"]  = summary.stopAfter;
    out["has_artwork"] = summary.hasArtwork;
    out["error"]       = summary.error;
    putText(out, "error_message", track.errorMessage);
    putText(out, "lyrics", track.lyrics);
    return out;
}

nlohmann::json toJson(const PlaylistInfo& playlist) {
    nlohmann::json out;
    out["id"]      = playlist.id;
    out["name"]    = playlist.name;
    out["count"]   = playlist.count;
    out["shown"]   = playlist.shown;
    out["playing"] = playlist.playing;
    return out;
}

nlohmann::json toJson(const SignalPath& path) {
    nlohmann::json out;
    out["verdict"]     = path.unchanged ? "bit_perfect" : "modified";
    out["summary"]     = path.summary;
    out["description"] = path.description;

    nlohmann::json stages = nlohmann::json::array();
    for (const SignalStageInfo& stage : path.stages) {
        nlohmann::json one;
        one["id"]    = stage.id;
        one["name"]  = stage.name;
        one["state"] = stage.state;
        if (!stage.detail.empty()) {
            one["detail"] = stage.detail;
        }
        stages.push_back(std::move(one));
    }
    out["stages"] = std::move(stages);

    // Cog's `status` is Core Audio's stream descriptions. This engine has no
    // such thing to report, so the object carries what it does know, under
    // names of its own.
    nlohmann::json status;
    status["exclusive"]        = path.exclusive;
    status["latency"]          = path.latencySeconds;
    status["buffered"]         = path.bufferedSeconds;
    status["underruns"]        = path.underruns;
    status["sourceFormat"]     = {{"sample_rate", path.sourceSampleRate},
                                  {"channels", path.sourceChannels}};
    status["renderFormat"]     = {{"sample_rate", path.deviceSampleRate},
                                  {"channels", path.deviceChannels}};
    out["status"] = std::move(status);
    return out;
}

nlohmann::json toJson(const SettingInfo& setting) {
    nlohmann::json out;
    out["key"]         = setting.key;
    out["type"]        = setting.type;
    out["value"]       = setting.value;
    out["default"]      = setting.defaultValue;
    out["writable"]    = setting.writable;
    out["applies_from"] = setting.appliesFrom;
    return out;
}

nlohmann::json toJson(const EqualizerState& equalizer) {
    nlohmann::json out;
    out["enabled"]    = equalizer.enabled;
    out["preamp"]     = equalizer.preamp;
    out["track_genre"] = equalizer.trackGenre;
    out["preset"]     = equalizer.preset.empty() ? nlohmann::json{}
                                                 : nlohmann::json(equalizer.preset);

    nlohmann::json bands = nlohmann::json::array();
    for (const auto& [hz, gain] : equalizer.bands) {
        nlohmann::json band;
        band["hz"]   = hz;
        band["gain"] = gain;
        bands.push_back(std::move(band));
    }
    out["bands"] = std::move(bands);
    // The equaliser is the one DSP control that moves what is already playing;
    // saying so beside every other appliesFrom is what keeps the pair honest.
    out["applies_from"] = "immediately";
    return out;
}

nlohmann::json toJson(const JobStatus& job) {
    nlohmann::json out;
    out["id"]    = job.id;
    out["state"] = job.state;

    nlohmann::json progress;
    progress["done"]  = job.done;
    progress["total"] = job.total;
    out["progress"]   = std::move(progress);

    out["added"] = job.added;
    out["error"] = job.error.empty() ? nlohmann::json{} : nlohmann::json(job.error);
    return out;
}

std::optional<std::vector<TrackId>> readIds(const nlohmann::json& body,
                                            std::string_view      field) {
    const auto found = body.find(field);
    if (found == body.end() || !found->is_array()) {
        return std::nullopt;
    }
    std::vector<TrackId> ids;
    ids.reserve(found->size());
    for (const nlohmann::json& element : *found) {
        if (!element.is_number_unsigned()) {
            return std::nullopt;
        }
        ids.push_back(element.get<TrackId>());
    }
    return ids;
}

std::optional<double> readNumber(const nlohmann::json& body, std::string_view field) {
    const auto found = body.find(field);
    // is_number() is true for a bool in some JSON libraries and not in this one;
    // the guard is here anyway because the answer matters and is easy to assume.
    if (found == body.end() || !found->is_number() || found->is_boolean()) {
        return std::nullopt;
    }
    return found->get<double>();
}

std::optional<bool> readBool(const nlohmann::json& body, std::string_view field) {
    const auto found = body.find(field);
    if (found == body.end() || !found->is_boolean()) {
        return std::nullopt;
    }
    return found->get<bool>();
}

std::optional<std::string> readString(const nlohmann::json& body,
                                      std::string_view      field) {
    const auto found = body.find(field);
    if (found == body.end() || !found->is_string()) {
        return std::nullopt;
    }
    return found->get<std::string>();
}

}  // namespace xpcog::remote
