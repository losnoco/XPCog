#include "Routes.hpp"

#include "Gzip.hpp"
#include "Json.hpp"

#include "xpcog/core/audio/Equalizer.hpp"

#include "scalar_resources.hpp"

#include "xpcog/core/Version.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace xpcog::remote {
namespace {

// --- the shape of it ---------------------------------------------------------
//
// The routes are Cog's: the same methods and paths under /v1, the same JSON in
// and out, the same status codes, so a client written against Cog's remote
// control drives this player unchanged (Cog's openapi.yaml is the reference
// this was written from). Three things follow from that and are worth knowing
// before reading on:
//
//   * A command answers 204 and nothing else, as Cog's do.
//   * An entry is named by its row in the shown playlist. This player's own
//     interface names a track by id, so each of those routes resolves the row
//     and acts on the id inside one call through the gate -- one hop, so the
//     row cannot come to mean another track in between.
//   * What Cog has and this player does not answers 501 rather than 404: the
//     route is real, and it is the feature that is missing.
//
// What this player has and Cog does not -- edits by track id, undo, jobs, the
// settings and the equaliser -- sits beside Cog's routes under the same prefix,
// and is marked as an extension in the generated document.

/// Runs `job` through the gate and turns "no answer" into 503 once, here,
/// rather than at every call site.
template <typename F>
auto gated(const Ctx& ctx, F job) {
    return ctx.gate.call(std::move(job));
}

RawResponse noContent() {
    RawResponse response;
    response.status = 204;
    response.contentType.clear();
    return response;
}

RawResponse notImplemented(std::string_view message) {
    return jsonError(501, "not_implemented", message);
}

RawResponse conflict(std::string_view message) {
    return jsonError(409, "conflict", message);
}

RawResponse badRequest(std::string_view message, std::string_view field = {}) {
    return jsonError(400, "bad_request", message, field);
}

/// 204 for a command that happened, and the reason for one that did not.
RawResponse done(const std::optional<Outcome>& outcome) {
    if (!outcome) {
        return interfaceBusy();
    }
    return outcomeResponse(*outcome, {});
}

/// A command with no arguments, which is most of the transport.
template <Outcome (IPlayerControl::*Command)()>
RawResponse simpleCommand(const Ctx& ctx) {
    return done(gated(ctx, [](IPlayerControl& player) { return (player.*Command)(); }));
}

// --- arguments ---------------------------------------------------------------

/// One request's arguments, wherever they arrived.
///
/// Cog reads the JSON body, then the query string for anything the body did not
/// name, and lets a path parameter win over both -- so `PUT /v1/volume?volume=40`
/// works as well as a body does, and a client written that way against Cog has
/// to work here. Path and query values are text, so numbers are read out of
/// strings as well as out of JSON numbers.
class Args {
public:
    explicit Args(const Ctx& ctx) : ctx_(ctx) {}

    [[nodiscard]] bool has(std::string_view key) const {
        return text(key).has_value() || ctx_.body.contains(key);
    }

    [[nodiscard]] std::optional<double> number(std::string_view key) const {
        if (const nlohmann::json* value = fromBody(key)) {
            if (value->is_number()) {
                return value->get<double>();
            }
            if (!value->is_string()) {
                return std::nullopt;
            }
            return parseNumber(value->get<std::string>());
        }
        if (const std::optional<std::string> value = text(key)) {
            return parseNumber(*value);
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<long long> integer(std::string_view key) const {
        const std::optional<double> value = number(key);
        if (!value || std::floor(*value) != *value || std::fabs(*value) >= 1e15) {
            return std::nullopt;
        }
        return static_cast<long long>(*value);
    }

    [[nodiscard]] std::optional<std::string> string(std::string_view key) const {
        if (const nlohmann::json* value = fromBody(key)) {
            return value->is_string() ? std::optional{value->get<std::string>()}
                                      : std::nullopt;
        }
        return text(key);
    }

    /// Cog's reading of a flag: a bare `?raw_tags` is true.
    [[nodiscard]] std::optional<bool> boolean(std::string_view key) const {
        if (const nlohmann::json* value = fromBody(key)) {
            if (value->is_boolean()) {
                return value->get<bool>();
            }
            if (!value->is_string()) {
                return std::nullopt;
            }
            return parseBool(value->get<std::string>());
        }
        if (const std::optional<std::string> value = text(key)) {
            return parseBool(*value);
        }
        return std::nullopt;
    }

    /// Nothing when missing, or when any element is not a string.
    [[nodiscard]] std::optional<std::vector<std::string>> strings(
        std::string_view key) const {
        const auto found = ctx_.body.find(key);
        if (found == ctx_.body.end() || !found->is_array()) {
            return std::nullopt;
        }
        std::vector<std::string> values;
        values.reserve(found->size());
        for (const nlohmann::json& element : *found) {
            if (!element.is_string()) {
                return std::nullopt;
            }
            values.push_back(element.get<std::string>());
        }
        return values;
    }

private:
    /// The path first, then the query. Empty for a key in neither.
    [[nodiscard]] std::optional<std::string> text(std::string_view key) const {
        for (const auto& [name, value] : ctx_.path) {
            if (name == key) {
                return value;
            }
        }
        return ctx_.query.get(key);
    }

    /// The body's value, unless the path names the same key.
    [[nodiscard]] const nlohmann::json* fromBody(std::string_view key) const {
        for (const auto& [name, value] : ctx_.path) {
            if (name == key) {
                return nullptr;
            }
        }
        const auto found = ctx_.body.find(key);
        return found == ctx_.body.end() ? nullptr : &*found;
    }

    static std::optional<double> parseNumber(const std::string& value) {
        if (value.empty()) {
            return std::nullopt;
        }
        char*        end    = nullptr;
        const double parsed = std::strtod(value.c_str(), &end);
        if (end != value.c_str() + value.size() || !std::isfinite(parsed)) {
            return std::nullopt;
        }
        return parsed;
    }

    static std::optional<bool> parseBool(std::string value) {
        for (char& c : value) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (value == "true" || value == "1" || value == "yes" || value.empty()) {
            return true;
        }
        if (value == "false" || value == "0" || value == "no") {
            return false;
        }
        return std::nullopt;
    }

    const Ctx& ctx_;
};

// --- handlers ----------------------------------------------------------------

RawResponse getVersion(const Ctx& /*ctx*/) {
    nlohmann::json body;
    body["version"]     = kVersionString;
    body["api_version"] = 1;
    return jsonResponse(body);
}

// --- the docs page ---------------------------------------------------------
//
// The page, its files and the document it renders need no token, as Cog's do
// not. For the page that is forced rather than chosen: a browser cannot put an
// Authorization header on a top-level navigation, so a token-gated reference is
// a page nobody can open. For the document it is Cog's choice, taken here for
// the same reason Cog took it -- it describes an open-source player's routes
// and nothing about this one. Every endpoint still needs the token, and the
// page's authentication panel is where one is typed.
//
// They are still behind the Host and Origin checks, which is what keeps a
// hostile page from fetching them through DNS rebinding.
/// Does this request say it can read gzip?
///
/// Asked rather than assumed. The two big assets are committed compressed, and
/// sending Content-Encoding: gzip to a client that never offered to accept it is
/// a body it cannot read -- which is not hypothetical: cpp-httplib's own client
/// is built without zlib in some configurations, offers no Accept-Encoding, and
/// fails the response outright.
bool acceptsGzip(const RawRequest& request) {
    return request.acceptEncoding.find("gzip") != std::string::npos;
}

RawResponse serveDocsAsset(const Ctx& ctx, std::string_view name,
                           std::string_view type, bool compressed) {
    const std::span<const std::byte> bytes = resources::scalar(name);
    if (bytes.empty()) {
        // The embedder answers empty for a path it does not have, which is the
        // cue that a file was renamed without the CMake list following.
        return jsonError(404, "not_found", "That asset is not in this build.");
    }

    RawResponse response;
    response.contentType = std::string{type};

    if (compressed && !acceptsGzip(ctx.request)) {
        // Expanded here rather than refused. Every browser accepts gzip, so this
        // path is for the occasional script or client library that does not, and
        // answering 406 would make those the one kind of client that cannot read
        // the documentation.
        std::string plain;
        if (!inflateGzip(bytes, plain)) {
            return jsonError(500, "internal", "That asset could not be expanded.");
        }
        response.body = std::move(plain);
    } else {
        response.body.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (compressed) {
            response.headers.emplace_back("Content-Encoding", "gzip");
        }
    }
    // Cog's policy for the same page: it may load its own two scripts and talk
    // to this server, and nothing else at all, so nothing in Scalar can reach
    // anywhere else. 'unsafe-inline' is for styles only, because Scalar injects
    // them at run time and there is no nonce to give it.
    response.headers.emplace_back(
        "Content-Security-Policy",
        "default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; "
        "img-src 'self' data: blob:; font-src 'self' data:; connect-src 'self'; "
        "base-uri 'none'; form-action 'none'; frame-ancestors 'none'");
    response.headers.emplace_back("Referrer-Policy", "no-referrer");
    return response;
}

RawResponse getDocs(const Ctx& ctx) {
    return serveDocsAsset(ctx, "index.html", "text/html; charset=utf-8", false);
}

RawResponse getDocsApp(const Ctx& ctx) {
    // Ours, not upstream's, and uncompressed because it is a kilobyte and stays
    // readable in the tree.
    return serveDocsAsset(ctx, "api-docs.js", "text/javascript; charset=utf-8", false);
}

RawResponse getDocsScript(const Ctx& ctx) {
    return serveDocsAsset(ctx, "standalone.js.gz",
                          "text/javascript; charset=utf-8", true);
}

RawResponse getOpenApi(const Ctx& /*ctx*/) {
    RawResponse response;
    response.body        = RemoteServer::openApiDocument();
    response.contentType = "application/json; charset=utf-8";
    return response;
}

/// The same document at the name Cog serves its own under.
///
/// Cog's is hand-written YAML; this one is generated from the route table and
/// comes out as JSON. Every JSON document is a YAML document, so it is served
/// as it is under both names rather than re-serialised for the sake of a file
/// extension -- a YAML parser reads it, and so does anything that fetches
/// /v1/openapi.yaml because that is where Cog keeps it.
RawResponse getOpenApiYaml(const Ctx& ctx) {
    RawResponse response = getOpenApi(ctx);
    response.contentType = "application/yaml; charset=utf-8";
    return response;
}

// --- status ------------------------------------------------------------------

/// The transport and the playing track, read in one hop.
///
/// One hop, deliberately: asking the gate twice would let a track change land
/// between the two, and the id from the first answer would then miss in the
/// second. The client would see "playing, no track", which is not a state the
/// player is ever in.
struct Snapshot {
    Status                     status;
    std::optional<TrackDetail> track;
};

std::optional<Snapshot> snapshot(const Ctx& ctx) {
    return ctx.gate.call([](IPlayerControl& player) {
        Snapshot taken;
        taken.status = player.status();
        if (taken.status.currentTrack != kInvalidTrackId) {
            taken.track = player.track(taken.status.currentTrack);
        }
        return taken;
    });
}

RawResponse getStatus(const Ctx& ctx) {
    const auto taken = snapshot(ctx);
    if (!taken) {
        return interfaceBusy();
    }
    return jsonResponse(statusJson(taken->status, taken->track));
}

/// 200 and `{"status":"stopped"}` rather than 404 when nothing plays. "Nothing
/// is playing" is a real answer to this question, not a missing resource, and a
/// display polling it should not have to treat the ordinary idle case as an
/// error.
RawResponse getNowPlaying(const Ctx& ctx) {
    const auto taken = snapshot(ctx);
    if (!taken) {
        return interfaceBusy();
    }
    return jsonResponse(nowPlayingJson(taken->status, taken->track));
}

/// The cover art, as the file carried it.
RawResponse artworkResponse(const std::vector<std::byte>& data) {
    RawResponse response;
    response.body.assign(reinterpret_cast<const char*>(data.data()), data.size());

    // Sniffed rather than stored: the library keeps the bytes the file carried
    // and not what they were called.
    const auto byte = [&data](std::size_t at) {
        return at < data.size() ? static_cast<unsigned char>(data[at]) : 0U;
    };
    response.contentType = "application/octet-stream";
    if (byte(0) == 0xFF && byte(1) == 0xD8) {
        response.contentType = "image/jpeg";
    } else if (byte(0) == 0x89 && byte(1) == 'P' && byte(2) == 'N' && byte(3) == 'G') {
        response.contentType = "image/png";
    } else if (byte(0) == 'G' && byte(1) == 'I' && byte(2) == 'F') {
        response.contentType = "image/gif";
    } else if (byte(0) == 'R' && byte(1) == 'I' && byte(2) == 'F' && byte(3) == 'F' &&
               byte(8) == 'W' && byte(9) == 'E' && byte(10) == 'B' && byte(11) == 'P') {
        response.contentType = "image/webp";
    } else if (byte(0) == 'B' && byte(1) == 'M') {
        response.contentType = "image/bmp";
    }
    return response;
}

RawResponse getNowPlayingArtwork(const Ctx& ctx) {
    struct Found {
        bool                                          supported = false;
        bool                                          playing   = false;
        std::shared_ptr<const std::vector<std::byte>> bytes;
    };
    const auto found = ctx.gate.call([](IPlayerControl& player) {
        Found answer;
        answer.supported = player.servesArtwork();
        if (!answer.supported) {
            return answer;
        }
        const Status status = player.status();
        answer.playing = status.playing && status.currentTrack != kInvalidTrackId;
        if (answer.playing) {
            answer.bytes = player.artwork(status.currentTrack);
        }
        return answer;
    });
    if (!found) {
        return interfaceBusy();
    }
    if (!found->supported) {
        return notImplemented("This player keeps no artwork.");
    }
    if (found->bytes == nullptr || found->bytes->empty()) {
        return jsonError(404, "not_found",
                         found->playing ? "The current track has no artwork."
                                        : "No track is playing.");
    }
    return artworkResponse(*found->bytes);
}

/// `raw_tags`, which is false when absent. Nothing when it is not a boolean.
std::optional<bool> wantsRawTags(const Args& args) {
    if (!args.has("raw_tags")) {
        return false;
    }
    return args.boolean("raw_tags");
}

RawResponse getNowPlayingInfo(const Ctx& ctx) {
    const std::optional<bool> rawTags = wantsRawTags(Args{ctx});
    if (!rawTags) {
        return badRequest("raw_tags must be a boolean", "raw_tags");
    }
    const auto taken = snapshot(ctx);
    if (!taken) {
        return interfaceBusy();
    }
    if (!taken->track) {
        return conflict("No track is playing.");
    }
    return jsonResponse(trackInfoJson(*taken->track, *rawTags));
}

/// Stars, 0 to 5, or nothing when the request did not carry them.
std::optional<int> readRating(const Args& args) {
    const std::optional<long long> rating = args.integer("rating");
    if (!rating || *rating < 0 || *rating > 5) {
        return std::nullopt;
    }
    return static_cast<int>(*rating);
}

constexpr std::string_view kRatingRequired =
    "rating (integer, 0-5; 0 removes it) is required";

/// What a rating write came to, when it did not simply work.
std::optional<RawResponse> ratingFailure(Outcome outcome) {
    switch (outcome) {
        case Outcome::Ok:
            return std::nullopt;
        case Outcome::Unsupported:
            return notImplemented("This player keeps no ratings.");
        default:
            return outcomeResponse(outcome, {});
    }
}

RawResponse putNowPlayingRating(const Ctx& ctx) {
    const std::optional<int> rating = readRating(Args{ctx});
    if (!rating) {
        return badRequest(kRatingRequired, "rating");
    }
    struct Answer {
        bool    playing = false;
        Outcome outcome = Outcome::Ok;
    };
    const auto answer = ctx.gate.call([stars = *rating](IPlayerControl& player) {
        Answer       result;
        const Status status = player.status();
        result.playing = status.currentTrack != kInvalidTrackId;
        if (result.playing) {
            result.outcome = player.setRating(
                {status.currentTrack},
                stars == 0 ? std::nullopt : std::optional<double>{stars});
        }
        return result;
    });
    if (!answer) {
        return interfaceBusy();
    }
    if (!answer->playing) {
        return conflict("No track is playing.");
    }
    // Removing a rating that was not there is not a failure.
    if (answer->outcome != Outcome::NotFound) {
        if (const auto failure = ratingFailure(answer->outcome)) {
            return *failure;
        }
    }
    nlohmann::json body;
    body["rating"] = *rating;
    return jsonResponse(body);
}

RawResponse getSignal(const Ctx& ctx) {
    struct Answer {
        Outcome    outcome = Outcome::Ok;
        SignalPath path;
    };
    const auto answer = ctx.gate.call([](IPlayerControl& player) {
        Answer result;
        result.outcome = player.signalPath(result.path);
        return result;
    });
    if (!answer) {
        return interfaceBusy();
    }
    switch (answer->outcome) {
        case Outcome::Ok:
            return jsonResponse(toJson(answer->path));
        case Outcome::Unsupported:
            return notImplemented("This player cannot describe its signal path.");
        default:
            return conflict("Nothing is playing.");
    }
}

// --- transport ---------------------------------------------------------------

/// Resumes if paused; otherwise starts the selected or first track.
RawResponse postPlay(const Ctx& ctx) {
    const auto outcome =
        gated(ctx, [](IPlayerControl& player) { return player.play(std::nullopt); });
    if (outcome && *outcome == Outcome::NotFound) {
        // Nothing to start is not a missing endpoint.
        return conflict("The playlist is empty.");
    }
    return done(outcome);
}

/// Resumes if paused, and does nothing otherwise.
RawResponse postResume(const Ctx& ctx) {
    return done(gated(ctx, [](IPlayerControl& player) {
        const Status status = player.status();
        return status.playing && status.paused ? player.playPause() : Outcome::Ok;
    }));
}

RawResponse getVolume(const Ctx& ctx) {
    const auto status = gated(ctx, [](IPlayerControl& player) { return player.status(); });
    if (!status) {
        return interfaceBusy();
    }
    nlohmann::json body;
    body["volume"] = status->volume * 100.0;
    return jsonResponse(body);
}

RawResponse putVolume(const Ctx& ctx) {
    const std::optional<double> volume = Args{ctx}.number("volume");
    if (!volume) {
        return badRequest("volume (number, 0-100) is required", "volume");
    }
    // Clamped, as Cog clamps it, and the answer says what it was clamped to.
    const double percent = std::clamp(*volume, 0.0, 100.0);
    const auto outcome = gated(ctx, [percent](IPlayerControl& player) {
        return player.setVolume(percent / 100.0);
    });
    if (!outcome) {
        return interfaceBusy();
    }
    if (*outcome != Outcome::Ok) {
        return outcomeResponse(*outcome, {});
    }
    nlohmann::json body;
    body["volume"] = percent;
    return jsonResponse(body);
}

RawResponse getPosition(const Ctx& ctx) {
    const auto status = gated(ctx, [](IPlayerControl& player) { return player.status(); });
    if (!status) {
        return interfaceBusy();
    }
    if (!status->playing) {
        return conflict("No track is playing.");
    }
    nlohmann::json body;
    body["position"] = status->position;
    return jsonResponse(body);
}

RawResponse putPosition(const Ctx& ctx) {
    const std::optional<double> position = Args{ctx}.number("position");

    struct Answer {
        bool    playing  = false;
        bool    seekable = false;
        Outcome outcome  = Outcome::Ok;
    };
    // The state is asked before the argument is judged, as Cog asks it: with
    // nothing playing the answer is 409 whatever was sent.
    const auto answer = ctx.gate.call([position](IPlayerControl& player) {
        Answer       result;
        const Status status = player.status();
        result.playing  = status.playing;
        result.seekable = status.seekable;
        if (result.playing && result.seekable && position && *position >= 0.0) {
            result.outcome = player.seek(*position);
        }
        return result;
    });
    if (!answer) {
        return interfaceBusy();
    }
    if (!answer->playing) {
        return conflict("No track is playing.");
    }
    if (!answer->seekable) {
        return conflict("The current track is not seekable.");
    }
    if (!position || *position < 0.0) {
        return badRequest("position (number of seconds, >= 0) is required", "position");
    }
    if (answer->outcome != Outcome::Ok) {
        return outcomeResponse(answer->outcome, {});
    }
    nlohmann::json body;
    body["position"] = *position;
    return jsonResponse(body);
}

constexpr std::array<std::string_view, 3> kShuffleModes{"off", "albums", "all"};
constexpr std::array<std::string_view, 4> kRepeatModes{"none", "one", "album", "all"};

template <std::size_t N>
bool isOneOf(const std::array<std::string_view, N>& names, std::string_view name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

RawResponse modeResponse(const std::string& mode) {
    nlohmann::json body;
    body["mode"] = mode;
    return jsonResponse(body);
}

RawResponse getShuffle(const Ctx& ctx) {
    const auto status = gated(ctx, [](IPlayerControl& player) { return player.status(); });
    return status ? modeResponse(status->shuffle) : interfaceBusy();
}

RawResponse getRepeat(const Ctx& ctx) {
    const auto status = gated(ctx, [](IPlayerControl& player) { return player.status(); });
    return status ? modeResponse(status->repeat) : interfaceBusy();
}

RawResponse putShuffle(const Ctx& ctx) {
    const std::optional<std::string> mode = Args{ctx}.string("mode");
    if (!mode || !isOneOf(kShuffleModes, *mode)) {
        return badRequest("mode must be one of: off, albums, all", "mode");
    }
    const auto outcome = gated(ctx, [&](IPlayerControl& player) {
        return player.setOrder(std::nullopt, *mode, std::nullopt);
    });
    if (!outcome) {
        return interfaceBusy();
    }
    return *outcome == Outcome::Ok ? modeResponse(*mode) : outcomeResponse(*outcome, {});
}

RawResponse putRepeat(const Ctx& ctx) {
    const std::optional<std::string> mode = Args{ctx}.string("mode");
    if (!mode || !isOneOf(kRepeatModes, *mode)) {
        return badRequest("mode must be one of: none, one, album, all", "mode");
    }
    const auto outcome = gated(ctx, [&](IPlayerControl& player) {
        return player.setOrder(*mode, std::nullopt, std::nullopt);
    });
    if (!outcome) {
        return interfaceBusy();
    }
    return *outcome == Outcome::Ok ? modeResponse(*mode) : outcomeResponse(*outcome, {});
}

// --- playlists ---------------------------------------------------------------

RawResponse getPlaylists(const Ctx& ctx) {
    const auto all =
        gated(ctx, [](IPlayerControl& player) { return player.playlists(); });
    if (!all) {
        return interfaceBusy();
    }
    nlohmann::json playlists = nlohmann::json::array();
    for (const PlaylistInfo& playlist : *all) {
        playlists.push_back(toJson(playlist));
    }
    nlohmann::json body;
    body["playlists"] = std::move(playlists);
    return jsonResponse(body);
}

RawResponse noSuchPlaylist(const std::string& id) {
    return jsonError(404, "not_found", "No playlist with ID " + id + ".");
}

RawResponse postShowPlaylist(const Ctx& ctx) {
    const std::string id = ctx.pathParam("id");
    const auto outcome =
        gated(ctx, [&](IPlayerControl& player) { return player.showPlaylist(id); });
    if (outcome && *outcome == Outcome::NotFound) {
        return noSuchPlaylist(id);
    }
    return done(outcome);
}

/// A page of a playlist. Capped, because a client that asks for everything on a
/// hundred-thousand-row playlist would hold the interface thread for the whole
/// serialisation and then send it all. The numbers are Cog's.
constexpr long long kDefaultLimit = 200;
constexpr long long kMaxLimit     = 1000;

/// `/v1/playlist` and `/v1/playlists/{id}/entries`, which differ in whose
/// entries they are.
RawResponse listEntries(const Ctx& ctx, const std::string& playlist) {
    const Args args{ctx};
    if ((args.has("offset") && !args.integer("offset")) ||
        (args.has("limit") && !args.integer("limit"))) {
        return badRequest("offset and limit must be whole numbers");
    }
    const long long offset = args.integer("offset").value_or(0);
    const long long limit  = args.integer("limit").value_or(kDefaultLimit);
    if (offset < 0 || limit < 0) {
        return badRequest("offset and limit must be non-negative");
    }
    const auto        count  = static_cast<std::size_t>(std::clamp(limit, 1LL, kMaxLimit));
    const auto        start  = static_cast<std::size_t>(offset);
    // A read that filters, and never the player's own filter box: a remote
    // request that changed what the listener is looking at would be a bug.
    const std::string needle = args.string("query").value_or(std::string{});

    const auto page = ctx.gate.call([&](IPlayerControl& player) {
        return player.tracks(start, count, needle, playlist);
    });
    if (!page) {
        return interfaceBusy();
    }
    if (!page->found) {
        return noSuchPlaylist(playlist);
    }

    nlohmann::json entries = nlohmann::json::array();
    for (const TrackSummary& track : page->items) {
        entries.push_back(entryJson(track));
    }

    nlohmann::json body;
    body["total"]  = page->total;
    body["offset"] = start;
    body["count"]  = page->items.size();
    if (start + page->items.size() < page->total) {
        body["next_offset"] = start + page->items.size();
    }
    // Not Cog's. Where the playing track sits in the whole filtered result,
    // which is what says which page to ask for: `current` on an entry is false
    // on every row of a page that does not hold it, and that reads exactly like
    // nothing playing at all.
    if (page->currentRow) {
        body["current_offset"] = *page->currentRow;
    }
    body["entries"] = std::move(entries);
    return jsonResponse(body);
}

RawResponse getShownEntries(const Ctx& ctx) { return listEntries(ctx, {}); }

RawResponse getPlaylistEntries(const Ctx& ctx) {
    return listEntries(ctx, ctx.pathParam("id"));
}

RawResponse postEntries(const Ctx& ctx) {
    const Args args{ctx};
    const std::optional<std::vector<std::string>> urls = args.strings("urls");
    if (!urls || urls->empty()) {
        return badRequest("urls must be a non-empty array of strings", "urls");
    }

    // Not Cog's: where to put them. Absent means the end, which is what Cog
    // does.
    std::optional<std::size_t> at;
    const auto                 where = ctx.body.find("at");
    if (where != ctx.body.end() && !where->is_null()) {
        if (!where->is_number_unsigned()) {
            return badRequest("at must be a position", "at");
        }
        at = where->get<std::size_t>();
    }

    const auto job = ctx.gate.call([&](IPlayerControl& player) {
        return player.addUrls(*urls, at);
    });
    if (!job) {
        return interfaceBusy();
    }
    if (job->empty()) {
        return notImplemented("This player cannot add tracks.");
    }

    // 202, as Cog answers it, and for the reason Cog gives: loading happens in
    // the background. `added` is how many paths were taken, not how many tracks
    // they will turn out to hold; the job is this player's way to follow that.
    nlohmann::json body;
    body["added"]  = urls->size();
    body["job_id"] = *job;
    RawResponse response = jsonResponse(body, 202);
    response.headers.emplace_back("Location", "/v1/jobs/" + *job);
    return response;
}

/// The `{index}` of an entry route, or the answer for one that is not a row.
std::optional<std::size_t> requireIndex(const Ctx& ctx, RawResponse& error) {
    const std::optional<long long> index = Args{ctx}.integer("index");
    if (!index) {
        error = badRequest("index (integer) is required", "index");
        return std::nullopt;
    }
    if (*index < 0) {
        error = jsonError(404, "not_found",
                          "No playlist entry at index " + std::to_string(*index) + ".");
        return std::nullopt;
    }
    return static_cast<std::size_t>(*index);
}

RawResponse noSuchEntry(std::size_t index) {
    return jsonError(404, "not_found",
                     "No playlist entry at index " + std::to_string(index) + ".");
}

/// What an entry route did: whether the row held a track, and how the command
/// on it came out.
struct EntryAnswer {
    bool    found   = false;
    Outcome outcome = Outcome::Ok;
    bool    queued  = false;
    std::optional<TrackDetail> detail;
};

RawResponse deleteEntry(const Ctx& ctx) {
    RawResponse error;
    const auto  index = requireIndex(ctx, error);
    if (!index) {
        return error;
    }
    const auto answer = ctx.gate.call([row = *index](IPlayerControl& player) {
        EntryAnswer result;
        if (const std::optional<TrackId> id = player.trackAt(row)) {
            result.found   = true;
            result.outcome = player.removeTracks({*id});
        }
        return result;
    });
    if (!answer) {
        return interfaceBusy();
    }
    if (!answer->found || answer->outcome == Outcome::NotFound) {
        return noSuchEntry(*index);
    }
    return outcomeResponse(answer->outcome, {});
}

RawResponse postPlayEntry(const Ctx& ctx) {
    RawResponse error;
    const auto  index = requireIndex(ctx, error);
    if (!index) {
        return error;
    }
    const auto answer = ctx.gate.call([row = *index](IPlayerControl& player) {
        EntryAnswer result;
        if (const std::optional<TrackId> id = player.trackAt(row)) {
            result.found   = true;
            result.outcome = player.play(*id);
        }
        return result;
    });
    if (!answer) {
        return interfaceBusy();
    }
    if (!answer->found || answer->outcome == Outcome::NotFound) {
        return noSuchEntry(*index);
    }
    return outcomeResponse(answer->outcome, {});
}

RawResponse postToggleQueued(const Ctx& ctx) {
    RawResponse error;
    const auto  index = requireIndex(ctx, error);
    if (!index) {
        return error;
    }
    const auto answer = ctx.gate.call([row = *index](IPlayerControl& player) {
        EntryAnswer result;
        const std::optional<TrackId> id = player.trackAt(row);
        if (!id) {
            return result;
        }
        const std::optional<TrackDetail> detail = player.track(*id);
        if (!detail) {
            return result;
        }
        result.found   = true;
        result.queued  = !detail->summary.queued;
        result.outcome = player.setQueued({*id}, result.queued);
        return result;
    });
    if (!answer) {
        return interfaceBusy();
    }
    if (!answer->found || answer->outcome == Outcome::NotFound) {
        return noSuchEntry(*index);
    }
    if (answer->outcome != Outcome::Ok) {
        return outcomeResponse(answer->outcome, {});
    }
    nlohmann::json body;
    body["index"]  = *index;
    body["queued"] = answer->queued;
    return jsonResponse(body);
}

RawResponse putEntryRating(const Ctx& ctx) {
    const std::optional<int> rating = readRating(Args{ctx});
    if (!rating) {
        return badRequest(kRatingRequired, "rating");
    }
    RawResponse error;
    const auto  index = requireIndex(ctx, error);
    if (!index) {
        return error;
    }
    const auto answer =
        ctx.gate.call([row = *index, stars = *rating](IPlayerControl& player) {
            EntryAnswer result;
            if (const std::optional<TrackId> id = player.trackAt(row)) {
                result.found   = true;
                result.outcome = player.setRating(
                    {*id}, stars == 0 ? std::nullopt : std::optional<double>{stars});
            }
            return result;
        });
    if (!answer) {
        return interfaceBusy();
    }
    if (!answer->found) {
        return noSuchEntry(*index);
    }
    // Removing a rating that was not there is not a failure.
    if (answer->outcome != Outcome::NotFound) {
        if (const auto failure = ratingFailure(answer->outcome)) {
            return *failure;
        }
    }
    nlohmann::json body;
    body["index"]  = *index;
    body["rating"] = *rating;
    return jsonResponse(body);
}

RawResponse getEntryInfo(const Ctx& ctx) {
    const std::optional<bool> rawTags = wantsRawTags(Args{ctx});
    if (!rawTags) {
        return badRequest("raw_tags must be a boolean", "raw_tags");
    }
    RawResponse error;
    const auto  index = requireIndex(ctx, error);
    if (!index) {
        return error;
    }
    const auto answer = ctx.gate.call([row = *index](IPlayerControl& player) {
        EntryAnswer result;
        if (const std::optional<TrackId> id = player.trackAt(row)) {
            result.detail = player.track(*id);
            result.found  = result.detail.has_value();
        }
        return result;
    });
    if (!answer) {
        return interfaceBusy();
    }
    if (!answer->found) {
        return noSuchEntry(*index);
    }
    return jsonResponse(trackInfoJson(*answer->detail, *rawTags));
}

// --- what Cog has and this player does not -----------------------------------
//
// 501, each of them, and each a route in the table rather than a hole in it: a
// client that asks is told the feature is missing here instead of being left to
// wonder whether it mistyped the path.

/// Cog streams changes as Server-Sent Events. Everything this server does is a
/// request answered through the gate and closed; a connection held open and
/// written to as the player changes is a different kind of server, and it has
/// not been built.
RawResponse getEvents(const Ctx& /*ctx*/) {
    return notImplemented(
        "This player has no event stream. Poll GET /v1/status instead.");
}

/// Cog serves a web remote at the root. There is none here.
RawResponse getWebRemote(const Ctx& /*ctx*/) {
    return notImplemented(
        "This player has no web remote. The API reference is at /v1/docs.");
}

// --- this player's own: edits by track id ------------------------------------

/// The `{id}` segment as a track id, or nothing when it is not one.
std::optional<TrackId> readTrackId(const Ctx& ctx) {
    const std::string text = ctx.pathParam("id");
    if (text.empty()) {
        return std::nullopt;
    }
    try {
        std::size_t consumed = 0;
        const unsigned long long value = std::stoull(text, &consumed);
        if (consumed != text.size()) {
            return std::nullopt;
        }
        return static_cast<TrackId>(value);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

RawResponse getTrack(const Ctx& ctx) {
    const std::optional<TrackId> id = readTrackId(ctx);
    if (!id) {
        return badRequest("The track id is not a number.", "id");
    }
    const std::optional<bool> rawTags = wantsRawTags(Args{ctx});
    if (!rawTags) {
        return badRequest("raw_tags must be a boolean", "raw_tags");
    }
    const auto detail =
        ctx.gate.call([id](IPlayerControl& player) { return player.track(*id); });
    if (!detail) {
        return interfaceBusy();
    }
    if (!detail->has_value()) {
        return jsonError(404, "not_found", "No track with that id.");
    }
    return jsonResponse(trackInfoJson(**detail, *rawTags));
}

/// Any track's cover, in any playlist -- Cog's route serves the playing one's.
RawResponse getTrackArtwork(const Ctx& ctx) {
    const std::optional<TrackId> id = readTrackId(ctx);
    if (!id) {
        return badRequest("The track id is not a number.", "id");
    }
    struct Found {
        bool                                          supported = false;
        std::shared_ptr<const std::vector<std::byte>> bytes;
    };
    const auto found = ctx.gate.call([id](IPlayerControl& player) {
        Found answer;
        answer.supported = player.servesArtwork();
        if (answer.supported) {
            answer.bytes = player.artwork(*id);
        }
        return answer;
    });
    if (!found) {
        return interfaceBusy();
    }
    if (!found->supported) {
        return notImplemented("This player keeps no artwork.");
    }
    if (found->bytes == nullptr || found->bytes->empty()) {
        return jsonError(404, "not_found", "That track has no cover art.");
    }
    return artworkResponse(*found->bytes);
}

/// The body shape shared by everything that names a set of tracks.
std::optional<std::vector<TrackId>> requireIds(const Ctx& ctx, RawResponse& error) {
    std::optional<std::vector<TrackId>> ids = readIds(ctx.body, "ids");
    if (!ids) {
        error = badRequest("ids must be an array of track ids.", "ids");
        return std::nullopt;
    }
    if (ids->empty()) {
        error = badRequest("ids is empty.", "ids");
        return std::nullopt;
    }
    return ids;
}

RawResponse deleteTracks(const Ctx& ctx) {
    RawResponse error;
    const auto  ids = requireIds(ctx, error);
    if (!ids) {
        return error;
    }
    return done(ctx.gate.call(
        [&](IPlayerControl& player) { return player.removeTracks(*ids); }));
}

RawResponse postMove(const Ctx& ctx) {
    RawResponse error;
    const auto  ids = requireIds(ctx, error);
    if (!ids) {
        return error;
    }
    // null means the end, which is what a drop below the last row is.
    TrackId    anchor = kInvalidTrackId;
    const auto before = ctx.body.find("before");
    if (before != ctx.body.end() && !before->is_null()) {
        if (!before->is_number_unsigned()) {
            return badRequest("before must be a track id or null.", "before");
        }
        anchor = before->get<TrackId>();
    }
    return done(ctx.gate.call(
        [&](IPlayerControl& player) { return player.moveTracks(*ids, anchor); }));
}

RawResponse postQueue(const Ctx& ctx) {
    RawResponse error;
    const auto  ids = requireIds(ctx, error);
    if (!ids) {
        return error;
    }
    const bool queued = readBool(ctx.body, "queued").value_or(true);
    return done(ctx.gate.call(
        [&](IPlayerControl& player) { return player.setQueued(*ids, queued); }));
}

RawResponse patchTrack(const Ctx& ctx) {
    const std::optional<TrackId> id = readTrackId(ctx);
    if (!id) {
        return badRequest("The track id is not a number.", "id");
    }
    const std::vector<TrackId> ids{*id};

    // Per-entry flags, and deliberately not undoable -- none of them is undoable
    // from the window either, and widening that here would be a behaviour change
    // smuggled in through the API.
    bool touched = false;
    if (const std::optional<bool> stopAfter = readBool(ctx.body, "stop_after")) {
        touched = true;
        const auto outcome = ctx.gate.call([&](IPlayerControl& player) {
            return player.setStopAfter(ids, *stopAfter);
        });
        if (!outcome) {
            return interfaceBusy();
        }
        if (*outcome != Outcome::Ok) {
            return outcomeResponse(*outcome, {});
        }
    }
    if (ctx.body.contains("rating")) {
        touched = true;
        const std::optional<int> rating = readRating(Args{ctx});
        if (!rating) {
            return badRequest(kRatingRequired, "rating");
        }
        const auto outcome = ctx.gate.call([&](IPlayerControl& player) {
            return player.setRating(
                ids, *rating == 0 ? std::nullopt : std::optional<double>{*rating});
        });
        if (!outcome) {
            return interfaceBusy();
        }
        if (*outcome != Outcome::NotFound) {
            if (const auto failure = ratingFailure(*outcome)) {
                return *failure;
            }
        }
    }
    if (const std::optional<double> playCount = readNumber(ctx.body, "play_count")) {
        if (*playCount != 0.0) {
            // Setting a play count to an arbitrary number is not something the
            // window can do either, and inventing listening history is not what
            // this endpoint is for.
            return badRequest("play_count can only be set to 0.", "play_count");
        }
        touched = true;
        const auto outcome = ctx.gate.call(
            [&](IPlayerControl& player) { return player.resetPlayCount(ids); });
        if (!outcome) {
            return interfaceBusy();
        }
        if (*outcome != Outcome::Ok) {
            return outcomeResponse(*outcome, {});
        }
    }

    if (!touched) {
        return badRequest("Give at least one of stop_after, rating or play_count.");
    }
    return getTrack(ctx);
}

RawResponse getJob(const Ctx& ctx) {
    const std::string id = ctx.pathParam("id");
    const auto        job =
        ctx.gate.call([&](IPlayerControl& player) { return player.job(id); });
    if (!job) {
        return interfaceBusy();
    }
    if (!job->has_value()) {
        return jsonError(404, "not_found", "No such job.");
    }
    return jsonResponse(toJson(**job));
}


// --- settings and DSP ------------------------------------------------------

RawResponse getSettings(const Ctx& ctx) {
    const auto all =
        ctx.gate.call([](IPlayerControl& player) { return player.settings(); });
    if (!all) {
        return interfaceBusy();
    }
    nlohmann::json items = nlohmann::json::array();
    for (const SettingInfo& setting : *all) {
        items.push_back(toJson(setting));
    }
    nlohmann::json body;
    body["items"] = std::move(items);
    return jsonResponse(body);
}

RawResponse getSetting(const Ctx& ctx) {
    const std::string key = ctx.pathParam("key");
    const auto        found =
        ctx.gate.call([&](IPlayerControl& player) { return player.setting(key); });
    if (!found) {
        return interfaceBusy();
    }
    if (!found->has_value()) {
        return jsonError(404, "not_found", "No setting with that key.");
    }
    return jsonResponse(toJson(**found));
}

RawResponse putSetting(const Ctx& ctx) {
    const std::string key = ctx.pathParam("key");

    // A string, whatever the setting's type. settings.def has four scalar types
    // and Settings stores every one of them as text; taking a JSON number for an
    // int and a JSON string for a string would make the wire shape depend on a
    // type the client has to look up first.
    const std::optional<std::string> value = readString(ctx.body, "value");
    if (!value) {
        return jsonError(400, "bad_request",
                         "value must be a string; every setting is stored as text.",
                         "value");
    }

    const auto write = ctx.gate.call(
        [&](IPlayerControl& player) { return player.setSetting(key, *value); });
    if (!write) {
        return interfaceBusy();
    }
    if (write->outcome != Outcome::Ok) {
        // ReadOnly is the interesting one: session state is readable and not
        // writable, which is the rule the Advanced pane already applies.
        RawResponse response = outcomeResponse(write->outcome, {});
        if (!write->message.empty()) {
            nlohmann::json body = nlohmann::json::parse(response.body, nullptr, false);
            if (!body.is_discarded()) {
                body["error"] = write->message;
                response.body            = body.dump();
            }
        }
        return response;
    }

    nlohmann::json body;
    body["key"]   = key;
    body["value"] = *value;
    // Never omitted, and never guessed at the call site: an equaliser band moves
    // what is playing and a ReplayGain mode does not, and an API that reported
    // both as done would be wrong about one of them.
    body["applies_from"] = write->appliesFrom;
    return jsonResponse(body);
}

RawResponse patchSettings(const Ctx& ctx) {
    if (ctx.body.empty()) {
        return jsonError(400, "bad_request", "No settings given.");
    }
    // One hop for the lot. Twenty separate writes would be twenty round trips
    // and twenty fan-outs, and a preferences screen saving itself is exactly the
    // caller this is for.
    struct Write {
        std::string key;
        std::string value;
    };
    std::vector<Write> writes;
    for (const auto& [key, value] : ctx.body.items()) {
        if (!value.is_string()) {
            return jsonError(400, "bad_request",
                             "Every value must be a string.", key);
        }
        writes.push_back({key, value.get<std::string>()});
    }

    const auto results = ctx.gate.call([&](IPlayerControl& player) {
        std::vector<std::pair<std::string, SettingWrite>> answers;
        answers.reserve(writes.size());
        for (const Write& write : writes) {
            answers.emplace_back(write.key, player.setSetting(write.key, write.value));
        }
        return answers;
    });
    if (!results) {
        return interfaceBusy();
    }

    // Reported per key rather than as one verdict: a batch where one key was
    // read-only and the rest took is not a failure, and it is not a success
    // either.
    nlohmann::json items = nlohmann::json::array();
    bool           anyFailed = false;
    for (const auto& [key, write] : *results) {
        nlohmann::json item;
        item["key"]         = key;
        item["ok"]          = write.outcome == Outcome::Ok;
        item["applies_from"] = write.appliesFrom;
        if (write.outcome != Outcome::Ok) {
            anyFailed = true;
            item["message"] = write.message;
        }
        items.push_back(std::move(item));
    }

    nlohmann::json body;
    body["results"] = std::move(items);
    return jsonResponse(body, anyFailed ? 207 : 200);
}

RawResponse getEqualizer(const Ctx& ctx) {
    const auto state =
        ctx.gate.call([](IPlayerControl& player) { return player.equalizer(); });
    if (!state) {
        return interfaceBusy();
    }
    return jsonResponse(toJson(*state));
}

RawResponse putEqualizer(const Ctx& ctx) {
    const std::optional<bool>   enabled = readBool(ctx.body, "enabled");
    const std::optional<double> preamp  = readNumber(ctx.body, "preamp");

    std::vector<std::pair<double, double>> bands;
    const auto                             found = ctx.body.find("bands");
    if (found != ctx.body.end()) {
        if (!found->is_array()) {
            return jsonError(400, "bad_request", "bands must be an array.", "bands");
        }
        const std::span<const double> frequencies = Equalizer::bandFrequencies();
        for (const nlohmann::json& band : *found) {
            const std::optional<double> hz   = readNumber(band, "hz");
            const std::optional<double> gain = readNumber(band, "gain");
            if (!hz || !gain) {
                return jsonError(400, "bad_request",
                                 "Every band needs hz and gain.", "bands");
            }
            // Checked here rather than only in the player, so the answer can say
            // which value was wrong and what the alternatives are. The bands are
            // a fixed table, and a client that guessed 32 for 31.5 otherwise gets
            // "the player refused that value" and no way to find out why.
            if (std::find(frequencies.begin(), frequencies.end(), *hz) ==
                frequencies.end()) {
                // Trimmed, because std::to_string on a double gives six decimal
                // places and "No band at 32.000000 Hz" reads as a rounding
                // problem rather than a wrong number.
                std::string shown = std::to_string(*hz);
                if (shown.find('.') != std::string::npos) {
                    shown.erase(shown.find_last_not_of('0') + 1);
                    if (shown.back() == '.') {
                        shown.pop_back();
                    }
                }
                const std::string message =
                    "No band at " + shown + " Hz. GET this endpoint for the " +
                    std::to_string(frequencies.size()) + " frequencies there are.";
                return jsonError(400, "unknown_band", message, "bands");
            }
            bands.emplace_back(*hz, *gain);
        }
    }

    if (!enabled && !preamp && bands.empty()) {
        return jsonError(400, "bad_request",
                         "Give at least one of enabled, preamp or bands.");
    }

    const auto outcome = ctx.gate.call([&](IPlayerControl& player) {
        return player.setEqualizer(enabled, preamp, bands);
    });
    if (!outcome) {
        return interfaceBusy();
    }
    if (*outcome != Outcome::Ok) {
        return outcomeResponse(*outcome, {});
    }
    return getEqualizer(ctx);
}

RawResponse getPresets(const Ctx& ctx) {
    const auto names =
        ctx.gate.call([](IPlayerControl& player) { return player.equalizerPresets(); });
    if (!names) {
        return interfaceBusy();
    }
    nlohmann::json body;
    body["items"] = *names;
    return jsonResponse(body);
}

RawResponse postPreset(const Ctx& ctx) {
    const std::optional<std::string> name = readString(ctx.body, "name");
    if (!name || name->empty()) {
        return jsonError(400, "bad_request", "name must be a preset name.", "name");
    }
    const auto outcome = ctx.gate.call([&](IPlayerControl& player) {
        return player.applyEqualizerPreset(*name);
    });
    if (!outcome) {
        return interfaceBusy();
    }
    if (*outcome != Outcome::Ok) {
        return outcomeResponse(*outcome, {});
    }
    return getEqualizer(ctx);
}

// --- parameter and schema tables -------------------------------------------

constexpr std::array<Param, 0> kNoParams{};

constexpr std::array kRawTagsParams = std::to_array<Param>({
    {"raw_tags", In::Query, "boolean", false,
     "Also return `tags`, every tag as read from the file."},
});

constexpr std::array kPageParams = std::to_array<Param>({
    {"offset", In::Query, "integer", false, "Index of the first entry to return."},
    {"limit", In::Query, "integer", false,
     "Most entries to return. Default 200, at most 1000."},
    {"query", In::Query, "string", false,
     "Only entries whose title, artist or album contains this text, ignoring "
     "case. Does not change what the player's own filter box is showing."},
});

constexpr std::array kPlaylistPageParams = std::to_array<Param>({
    {"id", In::Path, "string", true, "A playlist's ID, from GET /v1/playlists."},
    {"offset", In::Query, "integer", false, "Index of the first entry to return."},
    {"limit", In::Query, "integer", false,
     "Most entries to return. Default 200, at most 1000."},
    {"query", In::Query, "string", false,
     "Only entries whose title, artist or album contains this text, ignoring case."},
});

constexpr std::array kPlaylistParams = std::to_array<Param>({
    {"id", In::Path, "string", true, "A playlist's ID, from GET /v1/playlists."},
});

constexpr std::array kIndexParams = std::to_array<Param>({
    {"index", In::Path, "integer", true, "Zero-based position in the shown playlist."},
});

constexpr std::array kIndexInfoParams = std::to_array<Param>({
    {"index", In::Path, "integer", true, "Zero-based position in the shown playlist."},
    {"raw_tags", In::Query, "boolean", false,
     "Also return `tags`, every tag as read from the file."},
});

constexpr std::array kWebParams = std::to_array<Param>({
    {"file", In::Path, "string", true, "A file of Cog's web remote."},
});

constexpr std::array kTrackParams = std::to_array<Param>({
    {"id", In::Path, "integer", true,
     "A track id, from an entry's `id`. Scoped to the session."},
});

constexpr std::array kTrackInfoParams = std::to_array<Param>({
    {"id", In::Path, "integer", true,
     "A track id, from an entry's `id`. Scoped to the session."},
    {"raw_tags", In::Query, "boolean", false,
     "Also return `tags`, every tag as read from the file."},
});

constexpr std::array kJobParams = std::to_array<Param>({
    {"id", In::Path, "string", true, "A job id from POST /v1/playlist/entries."},
});

constexpr std::array kSettingParams = std::to_array<Param>({
    {"key", In::Path, "string", true, "A settings key, as GET /v1/settings lists them."},
});

using Json = nlohmann::json;

Json object(std::initializer_list<const char*> required, Json properties) {
    Json schema;
    schema["type"] = "object";
    if (required.size() > 0) {
        schema["required"] = Json::array();
        for (const char* name : required) {
            schema["required"].push_back(name);
        }
    }
    schema["properties"] = std::move(properties);
    return schema;
}

Json refTo(const char* name) {
    return {{"$ref", std::string{"#/components/schemas/"} + name}};
}

Json stars() { return {{"type", "integer"}, {"minimum", 0}, {"maximum", 5}}; }

Json shuffleNames() {
    return {{"type", "string"}, {"enum", Json::array({"off", "albums", "all"})}};
}

Json repeatNames() {
    return {{"type", "string"}, {"enum", Json::array({"none", "one", "album", "all"})}};
}

Json schemaError() {
    return object({"error"},
                  {{"error", {{"type", "string"},
                              {"description", "What went wrong, in English."}}},
                   {"code", {{"type", "string"},
                             {"description",
                              "Not Cog's. A stable machine-readable name."}}},
                   {"field", {{"type", "string"},
                              {"description",
                               "Not Cog's. The argument at fault, when there is one."}}}});
}

Json schemaNowPlaying() {
    Json schema = object(
        {"status"},
        {{"status", {{"type", "string"},
                     {"enum", Json::array({"playing", "paused", "stopped"})}}},
         {"title", {{"type", "string"}}},
         {"artist", {{"type", "string"}}},
         {"album", {{"type", "string"}}},
         {"url", {{"type", "string"}, {"description", "The track's file or stream URL."}}},
         {"length", {{"type", "number"}, {"description", "Seconds."}}},
         {"position", {{"type", "number"}, {"description", "Seconds into the track."}}},
         {"seekable", {{"type", "boolean"}}},
         {"rating", stars()},
         {"id", {{"type", "integer"},
                 {"description", "Not Cog's. The track's id, scoped to the session."}}}});
    schema["description"] = "When stopped, only `status` is present.";
    return schema;
}

Json schemaStatus() {
    return object(
        {"now_playing", "volume", "shuffle", "repeat"},
        {{"now_playing", refTo("NowPlaying")},
         {"volume", {{"type", "number"}, {"minimum", 0}, {"maximum", 100}}},
         {"shuffle", shuffleNames()},
         {"repeat", repeatNames()},
         {"shown_playlist", {{"type", "string"},
                             {"description", "ID of the playlist in the main window."}}},
         {"playing_playlist", {{"type", "string"},
                               {"description", "ID of the playlist playback is in."}}},
         {"stop_after_current", {{"type", "boolean"}, {"description", "Not Cog's."}}},
         {"playlist_revision",
          {{"type", "integer"},
           {"description",
            "Not Cog's. Bumped on every playlist change. Track ids are scoped to "
            "a session: when this or session_id moves, anything cached is stale."}}},
         {"session_id", {{"type", "string"}, {"description", "Not Cog's."}}}});
}

Json schemaVersion() {
    return object({}, {{"version", {{"type", "string"}}},
                       {"api_version", {{"type", "integer"}}}});
}

Json schemaVolume() {
    return object({"volume"},
                  {{"volume", {{"type", "number"},
                               {"minimum", 0},
                               {"maximum", 100},
                               {"description",
                                "Percent, on the volume slider's scale."}}}});
}

Json schemaPosition() {
    return object({"position"},
                  {{"position", {{"type", "number"},
                                 {"minimum", 0},
                                 {"description", "Seconds into the current track."}}}});
}

Json schemaShuffleMode() { return object({"mode"}, {{"mode", shuffleNames()}}); }
Json schemaRepeatMode() { return object({"mode"}, {{"mode", repeatNames()}}); }

Json schemaRatingRequest() {
    Json rating           = stars();
    rating["description"] = "Stars, 1-5; 0 removes the rating.";
    return object({"rating"}, {{"rating", std::move(rating)}});
}

Json schemaRating() { return object({"rating"}, {{"rating", stars()}}); }

Json schemaEntryRating() {
    return object({"index", "rating"},
                  {{"index", {{"type", "integer"}}}, {"rating", stars()}});
}

Json schemaQueued() {
    return object({"index", "queued"},
                  {{"index", {{"type", "integer"}}}, {"queued", {{"type", "boolean"}}}});
}

Json schemaPlaylist() {
    return object(
        {"id", "name", "count", "shown", "playing"},
        {{"id", {{"type", "string"}}},
         {"name", {{"type", "string"}}},
         {"count", {{"type", "integer"}, {"description", "Number of entries."}}},
         {"shown", {{"type", "boolean"},
                    {"description", "Whether the main window shows it."}}},
         {"playing", {{"type", "boolean"},
                      {"description", "Whether playback is in it."}}}});
}

Json schemaPlaylistList() {
    return object({"playlists"},
                  {{"playlists", {{"type", "array"}, {"items", refTo("Playlist")}}}});
}

Json schemaEntry() {
    return object(
        {"index", "queued", "current"},
        {{"index", {{"type", "integer"}}},
         {"title", {{"type", "string"}}},
         {"artist", {{"type", "string"}}},
         {"album", {{"type", "string"}}},
         {"url", {{"type", "string"}}},
         {"length", {{"type", "number"}, {"description", "Seconds."}}},
         {"rating", stars()},
         {"queued", {{"type", "boolean"}}},
         {"current", {{"type", "boolean"},
                      {"description", "Whether it is the track playing."}}},
         {"id", {{"type", "integer"},
                 {"description",
                  "Not Cog's. The track's id, which the routes this player adds "
                  "take. Scoped to the session; see Status.playlist_revision."}}},
         {"stop_after", {{"type", "boolean"}, {"description", "Not Cog's."}}},
         {"error", {{"type", "boolean"}, {"description", "Not Cog's."}}},
         {"has_artwork", {{"type", "boolean"}, {"description", "Not Cog's."}}},
         {"play_count", {{"type", "integer"}, {"description", "Not Cog's."}}}});
}

Json schemaEntryPage() {
    return object(
        {"total", "offset", "count", "entries"},
        {{"total", {{"type", "integer"},
                    {"description", "Entries matching, over all pages."}}},
         {"offset", {{"type", "integer"}}},
         {"count", {{"type", "integer"}, {"description", "Entries in this page."}}},
         {"next_offset",
          {{"type", "integer"},
           {"description", "Present when there are more; the offset of the next page."}}},
         {"current_offset",
          {{"type", "integer"},
           {"description",
            "Not Cog's. Where the playing track sits among the matches, counted "
            "over the whole result rather than over this page -- so it says "
            "which page to ask for. Absent when nothing is playing or the query "
            "excludes it."}}},
         {"entries", {{"type", "array"}, {"items", refTo("Entry")}}}});
}

Json schemaTrackInfo() {
    Json schema = object(
        {},
        {{"title", {{"type", "string"}}},
         {"artist", {{"type", "string"}}},
         {"album_artist", {{"type", "string"}}},
         {"album", {{"type", "string"}}},
         {"composer", {{"type", "string"}}},
         {"genre", {{"type", "string"}}},
         {"date", {{"type", "string"}}},
         {"year", {{"type", "integer"}}},
         {"track", {{"type", "integer"}}},
         {"disc", {{"type", "integer"}}},
         {"comment", {{"type", "string"}}},
         {"length", {{"type", "number"}, {"description", "Seconds."}}},
         {"url", {{"type", "string"}}},
         {"filename", {{"type", "string"}}},
         {"sample_rate", {{"type", "number"}, {"description", "Hz."}}},
         {"channels", {{"type", "integer"}}},
         {"bitrate", {{"type", "integer"}, {"description", "kbit/s."}}},
         {"bits_per_sample", {{"type", "integer"}}},
         {"codec", {{"type", "string"}}},
         {"encoding", {{"type", "string"},
                       {"description", "\"lossless\" or \"lossy\"."}}},
         {"cuesheet", {{"type", "boolean"},
                       {"description", "Whether the track comes with a cue sheet."}}},
         {"replaygain",
          object({}, {{"track_gain", {{"type", "number"}, {"description", "dB."}}},
                      {"track_peak", {{"type", "number"}}},
                      {"album_gain", {{"type", "number"}, {"description", "dB."}}},
                      {"album_peak", {{"type", "number"}}}})},
         {"play_count", {{"type", "integer"}}},
         {"first_seen", {{"type", "string"}, {"format", "date-time"}}},
         {"last_played", {{"type", "string"}, {"format", "date-time"}}},
         {"rating", stars()},
         {"tags", {{"type", "object"},
                   {"description",
                    "With `raw_tags` only. Every tag under the name its reader "
                    "gave it."},
                   {"additionalProperties",
                    {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
         {"id", {{"type", "integer"}, {"description", "Not Cog's."}}},
         {"seekable", {{"type", "boolean"}, {"description", "Not Cog's."}}},
         {"queued", {{"type", "boolean"}, {"description", "Not Cog's."}}},
         {"stop_after", {{"type", "boolean"}, {"description", "Not Cog's."}}},
         {"has_artwork", {{"type", "boolean"}, {"description", "Not Cog's."}}},
         {"error", {{"type", "boolean"}, {"description", "Not Cog's."}}},
         {"error_message", {{"type", "string"}, {"description", "Not Cog's."}}},
         {"lyrics", {{"type", "string"}, {"description", "Not Cog's."}}}});
    schema["description"] = "Fields are missing when the track doesn't have them.";
    return schema;
}

Json schemaSignalStage() {
    return object(
        {"id", "name", "state"},
        {{"id", {{"type", "string"},
                 {"description",
                  "Stable, such as `decoder`, `resampler`, `equalizer` or `output`."}}},
         {"name", {{"type", "string"}}},
         {"state", {{"type", "string"},
                    {"enum", Json::array({"passes", "modifies", "bypassed"})}}},
         {"detail", {{"type", "string"},
                     {"description", "Its settings, or why it is bypassed."}}}});
}

Json schemaSignalPath() {
    Json status = object(
        {}, {{"exclusive", {{"type", "boolean"}}},
             {"latency", {{"type", "number"}, {"description", "Seconds."}}},
             {"buffered", {{"type", "number"}, {"description", "Seconds queued."}}},
             {"underruns", {{"type", "integer"}}},
             {"sourceFormat", {{"type", "object"}}},
             {"renderFormat", {{"type", "object"}}}});
    status["description"] =
        "The engine's own account of the output. Cog's carries Core Audio's "
        "stream descriptions here; this one carries what this engine knows.";
    status["additionalProperties"] = true;
    return object(
        {"verdict", "summary", "description", "stages", "status"},
        {{"verdict", {{"type", "string"},
                      {"enum", Json::array({"bit_perfect", "modified", "unknown"})},
                      {"description",
                       "Whether the decoded samples are passed on unchanged."}}},
         {"summary", {{"type", "string"}}},
         {"description", {{"type", "string"}, {"description", "Several lines."}}},
         {"stages", {{"type", "array"}, {"items", refTo("SignalStage")}}},
         {"status", std::move(status)}});
}

Json schemaAddEntries() {
    return object(
        {"urls"},
        {{"urls", {{"type", "array"},
                   {"minItems", 1},
                   {"items", {{"type", "string"}}},
                   {"description", "Absolute file paths or URLs."}}},
         {"at", {{"type", Json::array({"integer", "null"})},
                 {"description",
                  "Not Cog's. Row to insert before; null or absent means the end."}}}});
}

Json schemaAdded() {
    return object(
        {"added"},
        {{"added", {{"type", "integer"},
                    {"description", "How many paths or URLs were accepted."}}},
         {"job_id", {{"type", "string"},
                     {"description",
                      "Not Cog's. The scan, to follow at GET /v1/jobs/{id}."}}}});
}

Json schemaIds() {
    return object({"ids"},
                  {{"ids", {{"type", "array"}, {"items", {{"type", "integer"}}}}}});
}

Json schemaMove() {
    return object(
        {"ids"},
        {{"ids", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
         {"before", {{"type", Json::array({"integer", "null"})},
                     {"description", "Track to move in front of. Null means the end."}}}});
}

Json schemaQueue() {
    return object(
        {"ids"},
        {{"ids", {{"type", "array"}, {"items", {{"type", "integer"}}}}},
         {"queued", {{"type", "boolean"}, {"description", "Default true."}}}});
}

Json schemaTrackPatch() {
    Json schema = object(
        {}, {{"stop_after", {{"type", "boolean"}}},
             {"rating", stars()},
             {"play_count", {{"type", "integer"},
                             {"description", "Only 0, which resets it."}}}});
    schema["description"] =
        "Per-entry flags. Not undoable, as they are not in the player's own window.";
    return schema;
}

Json schemaJob() {
    return object(
        {}, {{"id", {{"type", "string"}}},
             {"state", {{"type", "string"},
                        {"enum", Json::array({"queued", "running", "done", "failed"})}}},
             {"progress", {{"type", "object"}}},
             {"added", {{"type", "integer"}}},
             {"error", {{"type", Json::array({"string", "null"})}}}});
}

Json appliesFrom() {
    return {{"type", "string"},
            {"enum", Json::array({"immediately", "nextTrack", "nextDeviceOpen",
                                  "nextScan", "nextLaunch"})}};
}

Json schemaSetting() {
    return object(
        {}, {{"key", {{"type", "string"}}},
             {"type", {{"type", "string"},
                       {"enum", Json::array({"bool", "int", "double", "std::string"})}}},
             {"value", {{"type", "string"},
                        {"description", "Every setting is stored and given as text."}}},
             {"default", {{"type", "string"}}},
             {"writable", {{"type", "boolean"},
                           {"description",
                            "False for session state, which is readable but not a "
                            "preference."}}},
             {"applies_from", appliesFrom()}});
}

Json schemaSettingList() {
    return object({}, {{"items", {{"type", "array"}, {"items", refTo("Setting")}}}});
}

Json schemaSettingWrite() {
    return object({"value"},
                  {{"value", {{"type", "string"},
                              {"description", "Text, whatever the setting's type."}}}});
}

Json schemaSettingWritten() {
    return object({}, {{"key", {{"type", "string"}}},
                       {"value", {{"type", "string"}}},
                       {"applies_from", appliesFrom()}});
}

Json schemaSettingBatch() {
    Json schema;
    schema["type"]        = "object";
    schema["description"] = "Keys to values, all text. Answers 207 when some key "
                            "was refused and the rest took.";
    schema["additionalProperties"] = {{"type", "string"}};
    return schema;
}

Json schemaSettingBatchResult() {
    return object({}, {{"results", {{"type", "array"}, {"items", {{"type", "object"}}}}}});
}

Json schemaEqualizer() {
    return object(
        {}, {{"enabled", {{"type", "boolean"}}},
             {"preamp", {{"type", "number"}, {"description", "dB."}}},
             {"track_genre", {{"type", "boolean"}}},
             {"preset", {{"type", Json::array({"string", "null"})},
                         {"description",
                          "The preset this curve is, or null when it is not one of "
                          "them. Applying a preset also switches the equaliser on, "
                          "unless it is Flat."}}},
             {"bands", {{"type", "array"},
                        {"items", {{"type", "object"}}},
                        {"description", "31 bands, each with hz and a gain in dB."}}},
             {"applies_from", {{"type", "string"},
                               {"description",
                                "Always immediately: the equaliser moves what is "
                                "already playing, unlike volumeScaling."}}}});
}

Json schemaPreset() { return object({"name"}, {{"name", {{"type", "string"}}}}); }

Json schemaPresetList() {
    return object({}, {{"items", {{"type", "array"}, {"items", {{"type", "string"}}}}}});
}

constexpr std::array kSchemas = std::to_array<Schema>({
    {"Error", schemaError},
    {"Status", schemaStatus},
    {"NowPlaying", schemaNowPlaying},
    {"Volume", schemaVolume},
    {"Position", schemaPosition},
    {"ShuffleMode", schemaShuffleMode},
    {"RepeatMode", schemaRepeatMode},
    {"RatingRequest", schemaRatingRequest},
    {"Rating", schemaRating},
    {"EntryRating", schemaEntryRating},
    {"Queued", schemaQueued},
    {"Playlist", schemaPlaylist},
    {"PlaylistList", schemaPlaylistList},
    {"Entry", schemaEntry},
    {"EntryPage", schemaEntryPage},
    {"TrackInfo", schemaTrackInfo},
    {"SignalStage", schemaSignalStage},
    {"SignalPath", schemaSignalPath},
    {"AddEntries", schemaAddEntries},
    {"Added", schemaAdded},
    {"Version", schemaVersion},
    {"Ids", schemaIds},
    {"Move", schemaMove},
    {"Queue", schemaQueue},
    {"TrackPatch", schemaTrackPatch},
    {"Job", schemaJob},
    {"Setting", schemaSetting},
    {"SettingList", schemaSettingList},
    {"SettingWrite", schemaSettingWrite},
    {"SettingWritten", schemaSettingWritten},
    {"SettingBatch", schemaSettingBatch},
    {"SettingBatchResult", schemaSettingBatchResult},
    {"Equalizer", schemaEqualizer},
    {"Preset", schemaPreset},
    {"PresetList", schemaPresetList},
});

// The tags, which are Cog's six and one more for what Cog does not have.
constexpr std::string_view kStatus    = "Status";
constexpr std::string_view kTransport = "Transport";
constexpr std::string_view kPlayback  = "Playback";
constexpr std::string_view kPlaylists = "Playlists";
constexpr std::string_view kEvents    = "Events";
constexpr std::string_view kDocs      = "Documentation";
constexpr std::string_view kOwn       = "XPCog";

constexpr std::string_view kJson = "application/json";

// Cog's routes first and in Cog's order, then this player's own.
constexpr std::array kRoutes = std::to_array<Route>({
    {Method::Get, "/v1/status", "getStatus", "Get the whole player state", kNoParams,
     "", "Status", kJson, false, 200, getStatus, kStatus},

    {Method::Get, "/v1/now-playing", "getNowPlaying", "Get the current track",
     kNoParams, "", "NowPlaying", kJson, false, 200, getNowPlaying, kStatus},

    {Method::Get, "/v1/now-playing/artwork", "getArtwork",
     "Get the current track's artwork", kNoParams, "", "", "image/*", false, 200,
     getNowPlayingArtwork, kStatus},

    {Method::Get, "/v1/now-playing/info", "getTrackInfo",
     "Get the current track's information", kRawTagsParams, "", "TrackInfo", kJson,
     false, 200, getNowPlayingInfo, kStatus},

    {Method::Put, "/v1/now-playing/rating", "rateCurrentTrack",
     "Rate the current track", kNoParams, "RatingRequest", "Rating", kJson, true, 200,
     putNowPlayingRating, kPlayback},

    {Method::Get, "/v1/signal", "getSignalPath", "Get the signal path", kNoParams, "",
     "SignalPath", kJson, false, 200, getSignal, kStatus},

    {Method::Post, "/v1/play", "play",
     "Start playback: resumes if paused, otherwise starts the selected or first track",
     kNoParams, "", "", kJson, true, 204, postPlay, kTransport},

    {Method::Post, "/v1/pause", "pause",
     "Toggle pause: pauses if playing, resumes if paused", kNoParams, "", "", kJson,
     true, 204, simpleCommand<&IPlayerControl::playPause>, kTransport},

    {Method::Post, "/v1/resume", "resume", "Resume playback if paused", kNoParams, "",
     "", kJson, true, 204, postResume, kTransport},

    {Method::Post, "/v1/stop", "stop", "Stop playback", kNoParams, "", "", kJson, true,
     204, simpleCommand<&IPlayerControl::stop>, kTransport},

    {Method::Post, "/v1/next", "next", "Skip to the next track", kNoParams, "", "",
     kJson, true, 204, simpleCommand<&IPlayerControl::next>, kTransport},

    {Method::Post, "/v1/previous", "previous", "Go back to the previous track",
     kNoParams, "", "", kJson, true, 204, simpleCommand<&IPlayerControl::previous>,
     kTransport},

    {Method::Get, "/v1/volume", "getVolume", "Get the volume", kNoParams, "", "Volume",
     kJson, false, 200, getVolume, kPlayback},

    {Method::Put, "/v1/volume", "setVolume",
     "Set the volume. Values outside 0-100 are clamped", kNoParams, "Volume", "Volume",
     kJson, true, 200, putVolume, kPlayback},

    {Method::Get, "/v1/position", "getPosition",
     "Get the position in the current track", kNoParams, "", "Position", kJson, false,
     200, getPosition, kPlayback},

    {Method::Put, "/v1/position", "seek", "Seek in the current track", kNoParams,
     "Position", "Position", kJson, true, 200, putPosition, kPlayback},

    {Method::Get, "/v1/shuffle", "getShuffle", "Get the shuffle mode", kNoParams, "",
     "ShuffleMode", kJson, false, 200, getShuffle, kPlayback},

    {Method::Put, "/v1/shuffle", "setShuffle", "Set the shuffle mode", kNoParams,
     "ShuffleMode", "ShuffleMode", kJson, true, 200, putShuffle, kPlayback},

    {Method::Get, "/v1/repeat", "getRepeat", "Get the repeat mode", kNoParams, "",
     "RepeatMode", kJson, false, 200, getRepeat, kPlayback},

    {Method::Put, "/v1/repeat", "setRepeat", "Set the repeat mode", kNoParams,
     "RepeatMode", "RepeatMode", kJson, true, 200, putRepeat, kPlayback},

    {Method::Get, "/v1/playlists", "listPlaylists", "List the playlists", kNoParams,
     "", "PlaylistList", kJson, false, 200, getPlaylists, kPlaylists},

    {Method::Get, "/v1/playlists/{id}/entries", "listPlaylistEntries",
     "List a playlist's entries", kPlaylistPageParams, "", "EntryPage", kJson, false,
     200, getPlaylistEntries, kPlaylists},

    {Method::Post, "/v1/playlists/{id}/show", "showPlaylist",
     "Show a playlist. Playback goes on where it was", kPlaylistParams, "", "", kJson,
     true, 204, postShowPlaylist, kPlaylists},

    {Method::Get, "/v1/playlist", "listShownPlaylist",
     "List the shown playlist's entries", kPageParams, "", "EntryPage", kJson, false,
     200, getShownEntries, kPlaylists},

    {Method::Post, "/v1/playlist/entries", "addEntries",
     "Add files, folders or URLs to the shown playlist. Loading happens in the "
     "background",
     kNoParams, "AddEntries", "Added", kJson, true, 202, postEntries, kPlaylists},

    {Method::Delete, "/v1/playlist/entries/{index}", "removeEntry", "Remove an entry",
     kIndexParams, "", "", kJson, true, 204, deleteEntry, kPlaylists},

    {Method::Post, "/v1/playlist/entries/{index}/play", "playEntry", "Play an entry",
     kIndexParams, "", "", kJson, true, 204, postPlayEntry, kPlaylists},

    {Method::Post, "/v1/playlist/entries/{index}/queue", "toggleQueued",
     "Add an entry to the play queue, or take it out", kIndexParams, "", "Queued",
     kJson, true, 200, postToggleQueued, kPlaylists},

    {Method::Put, "/v1/playlist/entries/{index}/rating", "rateEntry", "Rate an entry",
     kIndexParams, "RatingRequest", "EntryRating", kJson, true, 200, putEntryRating,
     kPlaylists},

    {Method::Get, "/v1/playlist/entries/{index}/info", "getEntryInfo",
     "Get an entry's information", kIndexInfoParams, "", "TrackInfo", kJson, false,
     200, getEntryInfo, kPlaylists},

    {Method::Get, "/v1/events", "streamEvents",
     "Stream player events. Not implemented by this player: answers 501", kNoParams,
     "", "", "text/event-stream", false, 501, getEvents, kEvents},

    {Method::Get, "/v1/openapi.yaml", "getOpenAPI",
     "Get this document. It is JSON, which is also YAML", kNoParams, "", "",
     "application/yaml", false, 200, getOpenApiYaml, kDocs, true},

    {Method::Get, "/v1/openapi.json", "getOpenAPIJson", "Get this document, as JSON",
     kNoParams, "", "", kJson, false, 200, getOpenApi, kDocs, true},

    {Method::Get, "/v1/docs", "getDocs",
     "Read this document as an interactive reference. Enter the token in its "
     "authentication panel, unless this computer may go without one",
     kNoParams, "", "", "text/html", false, 200, getDocs, kDocs, true},

    {Method::Get, "/v1/docs/api-docs.js", "getDocsScript",
     "The reference page's script", kNoParams, "", "", "text/javascript", false, 200,
     getDocsApp, kDocs, true},

    {Method::Get, "/v1/docs/scalar.js", "getScalar",
     "Scalar, which renders the reference page", kNoParams, "", "",
     "text/javascript", false, 200, getDocsScript, kDocs, true},

    {Method::Get, "/", "getWebRemote",
     "Cog's web remote. Not implemented by this player: answers 501", kNoParams, "",
     "", "text/html", false, 501, getWebRemote, kDocs, true},

    {Method::Get, "/web/{file}", "getWebRemoteFile",
     "A file of Cog's web remote. Not implemented by this player: answers 501",
     kWebParams, "", "", "text/html", false, 501, getWebRemote, kDocs, true},

    // --- what this player adds -----------------------------------------------

    {Method::Get, "/v1/version", "getVersion", "The player's version", kNoParams, "",
     "Version", kJson, false, 200, getVersion, kOwn},

    {Method::Delete, "/v1/playlist", "clearPlaylist",
     "Remove every entry. Undoable in the player's own window", kNoParams, "", "",
     kJson, true, 204, simpleCommand<&IPlayerControl::clearPlaylist>, kOwn},

    {Method::Delete, "/v1/playlist/entries", "removeTracks",
     "Remove tracks by id. Undoable in the player's own window", kNoParams, "Ids", "",
     kJson, true, 204, deleteTracks, kOwn},

    {Method::Post, "/v1/playlist/move", "moveTracks",
     "Move tracks before another, or to the end", kNoParams, "Move", "", kJson, true,
     204, postMove, kOwn},

    {Method::Post, "/v1/playlist/randomize", "randomize",
     "Shuffle the playlist for real. Undoable in the player's own window", kNoParams,
     "", "", kJson, true, 204, simpleCommand<&IPlayerControl::randomize>, kOwn},

    {Method::Post, "/v1/playlist/queue", "setQueued",
     "Add tracks to the play queue by id, or take them out", kNoParams, "Queue", "",
     kJson, true, 204, postQueue, kOwn},

    {Method::Delete, "/v1/playlist/queue", "clearQueue", "Empty the queue", kNoParams,
     "", "", kJson, true, 204, simpleCommand<&IPlayerControl::clearQueue>, kOwn},

    {Method::Post, "/v1/playlist/undo", "undo",
     "Undo the last playlist edit, whoever made it", kNoParams, "", "", kJson, true,
     204, simpleCommand<&IPlayerControl::undo>, kOwn},

    {Method::Post, "/v1/playlist/redo", "redo", "Redo the last undone edit", kNoParams,
     "", "", kJson, true, 204, simpleCommand<&IPlayerControl::redo>, kOwn},

    {Method::Get, "/v1/tracks/{id}", "getTrack",
     "One track by id, in whichever playlist it is", kTrackInfoParams, "", "TrackInfo",
     kJson, false, 200, getTrack, kOwn},

    {Method::Patch, "/v1/tracks/{id}", "patchTrack",
     "Set stop-after, rating or play count on one track", kTrackParams, "TrackPatch",
     "TrackInfo", kJson, true, 200, patchTrack, kOwn},

    {Method::Get, "/v1/tracks/{id}/artwork", "getTrackArtwork",
     "A track's cover art as the file carried it", kTrackParams, "", "", "image/*",
     false, 200, getTrackArtwork, kOwn},

    {Method::Get, "/v1/jobs/{id}", "getJob",
     "How a scan started by POST /v1/playlist/entries is getting on", kJobParams, "",
     "Job", kJson, false, 200, getJob, kOwn},

    {Method::Get, "/v1/settings", "getSettings",
     "Every setting, with its value, default and when a write takes effect",
     kNoParams, "", "SettingList", kJson, false, 200, getSettings, kOwn},

    {Method::Patch, "/v1/settings", "patchSettings", "Write several settings in one hop",
     kNoParams, "SettingBatch", "SettingBatchResult", kJson, true, 200, patchSettings,
     kOwn},

    {Method::Get, "/v1/settings/{key}", "getSetting", "One setting", kSettingParams,
     "", "Setting", kJson, false, 200, getSetting, kOwn},

    {Method::Put, "/v1/settings/{key}", "setSetting", "Write one setting",
     kSettingParams, "SettingWrite", "SettingWritten", kJson, true, 200, putSetting,
     kOwn},

    {Method::Get, "/v1/dsp/equalizer", "getEqualizer",
     "The 31 bands, the preamp and the switch", kNoParams, "", "Equalizer", kJson,
     false, 200, getEqualizer, kOwn},

    {Method::Put, "/v1/dsp/equalizer", "setEqualizer",
     "Set any of enabled, preamp and the bands", kNoParams, "Equalizer", "Equalizer",
     kJson, true, 200, putEqualizer, kOwn},

    {Method::Get, "/v1/dsp/equalizer/presets", "getEqualizerPresets",
     "The preset names this build ships", kNoParams, "", "PresetList", kJson, false,
     200, getPresets, kOwn},

    {Method::Post, "/v1/dsp/equalizer/preset", "applyEqualizerPreset",
     "Apply a preset to the bands", kNoParams, "Preset", "Equalizer", kJson, true, 200,
     postPreset, kOwn},
});

}  // namespace

std::string Ctx::pathParam(std::string_view name) const {
    for (const auto& [key, value] : path) {
        if (key == name) {
            return value;
        }
    }
    return {};
}

std::span<const Route>  routes() { return kRoutes; }
std::span<const Schema> schemas() { return kSchemas; }

std::string_view methodName(Method method) {
    switch (method) {
        case Method::Get:    return "GET";
        case Method::Post:   return "POST";
        case Method::Put:    return "PUT";
        case Method::Patch:  return "PATCH";
        case Method::Delete: return "DELETE";
    }
    return "GET";
}

}  // namespace xpcog::remote
