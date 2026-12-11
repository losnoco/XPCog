// Routing, validation and the shapes of the answers.
//
// Everything here goes through RemoteServer::handle(), which is the whole
// request pipeline with no socket in it. That is what makes this suite possible
// at all, and it is why the one test that binds a port is testing the socket
// rather than the API.
//
// The dispatcher runs inline, so the gate resolves immediately and what is being
// tested is the router rather than the hop. The hop has its own suite.

#include "../FakePlayerControl.hpp"

#include "xpcog/core/remote/RemoteServer.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <vector>
#include <string>
#include <string_view>

using namespace xpcog;
using namespace xpcog::remote;
using xpcog::test::FakePlayerControl;

#ifdef XPCOG_HAS_REST

namespace {

constexpr std::string_view kToken = "0123456789abcdef";

class Harness {
public:
    explicit Harness(bool allowWrite = true) {
        ServerConfig config;
        config.token      = std::string{kToken};
        config.allowWrite = allowWrite;
        server_ = std::make_unique<RemoteServer>(
            control_, [](std::function<void()> job) { job(); }, std::move(config));
    }

    [[nodiscard]] FakePlayerControl& control() { return control_; }

    RawResponse send(std::string method, std::string path, std::string body = {},
                     std::string query = {}) {
        RawRequest request;
        request.method        = std::move(method);
        request.path          = std::move(path);
        request.body          = std::move(body);
        request.query         = std::move(query);
        // What a client sends: the address it dialled, and what its body is.
        request.host          = "localhost:7799";
        if (!request.body.empty()) {
            request.contentType = "application/json";
        }
        request.authorization = std::string{"Bearer "} + std::string{kToken};
        return server_->handle(request);
    }

    /// A GET saying what it can decode, for the docs assets.
    RawResponse sendAccepting(std::string path, std::string encoding) {
        RawRequest request;
        request.method         = "GET";
        request.path           = std::move(path);
        request.host           = "localhost:7799";
        request.acceptEncoding = std::move(encoding);
        return server_->handle(request);
    }

    RawResponse handleRaw(const RawRequest& request) { return server_->handle(request); }

    static nlohmann::json parse(const RawResponse& response) {
        nlohmann::json body = nlohmann::json::parse(response.body, nullptr, false);
        REQUIRE_FALSE(body.is_discarded());
        return body;
    }

    static std::string header(const RawResponse& response, std::string_view name) {
        for (const auto& [key, value] : response.headers) {
            if (key == name) {
                return value;
            }
        }
        return {};
    }

private:
    FakePlayerControl             control_;
    std::unique_ptr<RemoteServer> server_;
};

}  // namespace

TEST_CASE("a path that exists under another method answers 405, not 404", "[remote]") {
    Harness harness;

    const RawResponse response = harness.send("DELETE", "/v1/status");

    REQUIRE(response.status == 405);
    // The distinction is the point: a wrong method and a wrong path are
    // different mistakes, and reporting both as 404 sends the reader looking for
    // a typo in a URL that is correct.
    CHECK(harness.header(response, "Allow") == "GET");
    const nlohmann::json body = Harness::parse(response);
    CHECK(body.at("error").get<std::string>() == "Method not allowed.");
    CHECK(body.at("code").get<std::string>() == "method_not_allowed");
}

TEST_CASE("a path that exists under two methods lists both", "[remote]") {
    Harness           harness;
    const RawResponse response = harness.send("DELETE", "/v1/volume");

    REQUIRE(response.status == 405);
    const std::string allow = harness.header(response, "Allow");
    CHECK(allow.find("GET") != std::string::npos);
    CHECK(allow.find("PUT") != std::string::npos);
}

TEST_CASE("a trailing slash is the same endpoint", "[remote]") {
    Harness harness;
    CHECK(harness.send("GET", "/v1/status/").status == 200);
}

TEST_CASE("an unknown path says so the way Cog does", "[remote]") {
    Harness           harness;
    const RawResponse response = harness.send("GET", "/v1/nope");
    REQUIRE(response.status == 404);
    // `error` is the sentence, as a string: the shape a client written against
    // Cog reads.
    CHECK(Harness::parse(response).at("error").get<std::string>() == "No such endpoint.");
}

TEST_CASE("the old prefix is gone rather than aliased", "[remote]") {
    Harness harness;
    CHECK(harness.send("GET", "/api/v1/status").status == 404);
}

TEST_CASE("HEAD is GET without the body", "[remote]") {
    Harness           harness;
    const RawResponse response = harness.send("HEAD", "/v1/status");
    CHECK(response.status == 200);
    CHECK(response.body.empty());
    // And only where there is a GET.
    CHECK(harness.send("HEAD", "/v1/play").status == 405);
}

// --- status -------------------------------------------------------------------

namespace {

TrackDetail someTrack() {
    TrackDetail detail;
    detail.summary.id       = 7;
    detail.summary.index    = 2;
    detail.summary.title    = "Blue in Green";
    detail.summary.artist   = "Miles Davis";
    detail.summary.album    = "Kind of Blue";
    detail.summary.url      = "file:///music/03.flac";
    detail.summary.duration = 337.0;
    detail.summary.rating   = 4.0;
    detail.albumArtist      = "Miles Davis";
    detail.sampleRate       = 44100.0;
    detail.channels         = 2;
    detail.bitsPerSample    = 16;
    detail.bitrateKbps      = 812;
    detail.codec            = "FLAC";
    detail.lossless         = true;
    detail.metadata         = {{"TITLE", {"Blue in Green"}}, {"PERFORMER", {"a", "b"}}};
    return detail;
}

void playing(Harness& harness) {
    harness.control().statusValue.playing      = true;
    harness.control().statusValue.currentTrack = 7;
    harness.control().statusValue.position     = 12.5;
    harness.control().statusValue.duration     = 337.0;
    harness.control().statusValue.seekable     = true;
    harness.control().trackDetail              = someTrack();
}

}  // namespace

TEST_CASE("status is Cog's object, with this player's fields beside it", "[remote]") {
    Harness harness;
    playing(harness);
    harness.control().statusValue.volume          = 0.4;
    harness.control().statusValue.shuffle         = "albums";
    harness.control().statusValue.repeat          = "all";
    harness.control().statusValue.shownPlaylist   = "1";
    harness.control().statusValue.playingPlaylist = "2";
    harness.control().statusValue.sessionId       = "abc";

    const nlohmann::json body = Harness::parse(harness.send("GET", "/v1/status"));

    CHECK(body.at("volume").get<double>() == 40.0);
    CHECK(body.at("shuffle").get<std::string>() == "albums");
    CHECK(body.at("repeat").get<std::string>() == "all");
    CHECK(body.at("shown_playlist").get<std::string>() == "1");
    CHECK(body.at("playing_playlist").get<std::string>() == "2");

    const nlohmann::json& now = body.at("now_playing");
    CHECK(now.at("status").get<std::string>() == "playing");
    CHECK(now.at("title").get<std::string>() == "Blue in Green");
    CHECK(now.at("artist").get<std::string>() == "Miles Davis");
    CHECK(now.at("album").get<std::string>() == "Kind of Blue");
    CHECK(now.at("url").get<std::string>() == "file:///music/03.flac");
    CHECK(now.at("length").get<double>() == 337.0);
    CHECK(now.at("position").get<double>() == 12.5);
    CHECK(now.at("seekable").get<bool>());
    CHECK(now.at("rating").get<int>() == 4);

    // Not Cog's, and there for a client that knows this player.
    CHECK(body.at("session_id").get<std::string>() == "abc");
    CHECK(body.contains("playlist_revision"));
}

TEST_CASE("status is served without asking the player twice", "[remote]") {
    Harness harness;
    playing(harness);

    REQUIRE(harness.send("GET", "/v1/status").status == 200);
    // One hop: the transport and the track it names are read together, so a
    // track change cannot land between them.
    CHECK(harness.control().countOf("status") == 1);
    CHECK(harness.control().countOf("track") == 1);
}

TEST_CASE("nothing playing is a stopped status and nothing else", "[remote]") {
    Harness harness;

    const RawResponse response = harness.send("GET", "/v1/now-playing");
    // 200: "nothing is playing" is an answer, not a missing resource.
    REQUIRE(response.status == 200);
    const nlohmann::json body = Harness::parse(response);
    CHECK(body.at("status").get<std::string>() == "stopped");
    CHECK(body.size() == 1);
}

TEST_CASE("a paused track says paused", "[remote]") {
    Harness harness;
    playing(harness);
    harness.control().statusValue.paused = true;
    CHECK(Harness::parse(harness.send("GET", "/v1/now-playing"))
              .at("status")
              .get<std::string>() == "paused");
}

TEST_CASE("the current track's information is Cog's, and 409 with none", "[remote]") {
    Harness harness;
    CHECK(harness.send("GET", "/v1/now-playing/info").status == 409);

    playing(harness);
    const nlohmann::json body = Harness::parse(harness.send("GET", "/v1/now-playing/info"));
    CHECK(body.at("album_artist").get<std::string>() == "Miles Davis");
    CHECK(body.at("sample_rate").get<double>() == 44100.0);
    CHECK(body.at("bits_per_sample").get<int>() == 16);
    CHECK(body.at("bitrate").get<int>() == 812);
    CHECK(body.at("codec").get<std::string>() == "FLAC");
    CHECK(body.at("encoding").get<std::string>() == "lossless");
    // Only when asked for.
    CHECK_FALSE(body.contains("tags"));

    const nlohmann::json raw = Harness::parse(
        harness.send("GET", "/v1/now-playing/info", {}, "raw_tags=true"));
    REQUIRE(raw.contains("tags"));
    // Every value an array, a repeated field kept as several.
    CHECK(raw.at("tags").at("PERFORMER").size() == 2);

    // A bare flag is true, as Cog reads it.
    CHECK(Harness::parse(harness.send("GET", "/v1/now-playing/info", {}, "raw_tags"))
              .contains("tags"));
    CHECK(harness.send("GET", "/v1/now-playing/info", {}, "raw_tags=perhaps").status == 400);
}

TEST_CASE("the current artwork is served with a sniffed type", "[remote]") {
    Harness harness;
    // Nothing playing.
    CHECK(harness.send("GET", "/v1/now-playing/artwork").status == 404);

    playing(harness);
    // Playing, and no cover.
    CHECK(harness.send("GET", "/v1/now-playing/artwork").status == 404);

    harness.control().artworkValue = std::make_shared<const std::vector<std::byte>>(
        std::vector<std::byte>{std::byte{0xFF}, std::byte{0xD8}, std::byte{0xFF}});
    const RawResponse response = harness.send("GET", "/v1/now-playing/artwork");
    REQUIRE(response.status == 200);
    CHECK(response.contentType == "image/jpeg");
    CHECK(response.body.size() == 3);
}

TEST_CASE("a host that keeps no artwork answers 501, not 404", "[remote]") {
    Harness harness;
    playing(harness);
    harness.control().artworkSupported = false;

    const RawResponse response = harness.send("GET", "/v1/now-playing/artwork");
    REQUIRE(response.status == 501);
    CHECK(Harness::parse(response).at("code").get<std::string>() == "not_implemented");
    CHECK(harness.send("GET", "/v1/tracks/7/artwork").status == 501);
}

TEST_CASE("rating the current track takes whole stars", "[remote]") {
    Harness harness;
    CHECK(harness.send("PUT", "/v1/now-playing/rating", R"({"rating":3})").status == 409);

    playing(harness);
    const RawResponse response =
        harness.send("PUT", "/v1/now-playing/rating", R"({"rating":3})");
    REQUIRE(response.status == 200);
    CHECK(Harness::parse(response).at("rating").get<int>() == 3);

    // 0 removes it, and reaches the player as "no rating".
    CHECK(harness.send("PUT", "/v1/now-playing/rating", R"({"rating":0})").status == 200);
    const auto calls = harness.control().calls();
    CHECK(calls.back().name == "setRating");
    CHECK(calls.back().number == -1.0);

    for (const char* bad : {R"({"rating":6})", R"({"rating":-1})", R"({"rating":2.5})",
                            R"({"rating":"lots"})", "{}"}) {
        INFO("body: " << bad);
        CHECK(harness.send("PUT", "/v1/now-playing/rating", bad).status == 400);
    }

    // In the query, as Cog also takes it.
    CHECK(harness.send("PUT", "/v1/now-playing/rating", {}, "rating=5").status == 200);
}

TEST_CASE("a host that keeps no ratings answers 501", "[remote]") {
    Harness harness;
    playing(harness);
    harness.control().trackList     = {someTrack().summary};
    harness.control().ratingOutcome = Outcome::Unsupported;

    CHECK(harness.send("PUT", "/v1/now-playing/rating", R"({"rating":3})").status == 501);
    CHECK(harness.send("PUT", "/v1/playlist/entries/0/rating", R"({"rating":3})").status ==
          501);
}

TEST_CASE("the signal path is Cog's shape", "[remote]") {
    Harness harness;
    harness.control().signalValue.unchanged = true;
    harness.control().signalValue.summary   = "Unchanged";
    harness.control().signalValue.stages    = {
        {"decoder", "Decoder", "passes", "FLAC"},
        {"equalizer", "Equalizer", "bypassed", "Off or flat"},
    };

    const nlohmann::json body = Harness::parse(harness.send("GET", "/v1/signal"));
    CHECK(body.at("verdict").get<std::string>() == "bit_perfect");
    CHECK(body.at("summary").get<std::string>() == "Unchanged");
    REQUIRE(body.at("stages").size() == 2);
    CHECK(body.at("stages")[0].at("id").get<std::string>() == "decoder");
    CHECK(body.at("stages")[1].at("state").get<std::string>() == "bypassed");
    CHECK(body.at("status").is_object());

    harness.control().signalValue.unchanged = false;
    CHECK(Harness::parse(harness.send("GET", "/v1/signal")).at("verdict").get<std::string>() ==
          "modified");

    // Nothing playing.
    harness.control().signalOutcome = Outcome::Rejected;
    CHECK(harness.send("GET", "/v1/signal").status == 409);
    // A host with no words for it.
    harness.control().signalOutcome = Outcome::Unsupported;
    CHECK(harness.send("GET", "/v1/signal").status == 501);
}

// --- transport ----------------------------------------------------------------

TEST_CASE("a transport command answers 204 and no body", "[remote]") {
    Harness harness;

    for (const char* path : {"/v1/play", "/v1/pause", "/v1/stop", "/v1/next", "/v1/previous"}) {
        INFO("path: " << path);
        const RawResponse response = harness.send("POST", path);
        CHECK(response.status == 204);
        CHECK(response.body.empty());
    }
    CHECK(harness.control().countOf("play") == 1);
    // Pause toggles, as Cog's does.
    CHECK(harness.control().countOf("playPause") == 1);
    CHECK(harness.control().countOf("stop") == 1);
    CHECK(harness.control().countOf("next") == 1);
    CHECK(harness.control().countOf("previous") == 1);
}

TEST_CASE("resume resumes only what is paused", "[remote]") {
    Harness harness;

    CHECK(harness.send("POST", "/v1/resume").status == 204);
    CHECK(harness.control().countOf("playPause") == 0);

    harness.control().statusValue.playing = true;
    CHECK(harness.send("POST", "/v1/resume").status == 204);
    CHECK(harness.control().countOf("playPause") == 0);

    harness.control().statusValue.paused = true;
    CHECK(harness.send("POST", "/v1/resume").status == 204);
    CHECK(harness.control().countOf("playPause") == 1);
}

TEST_CASE("a declined command is 409, not 204", "[remote]") {
    Harness harness;
    // What the player reports while a track is starting or stopping. The
    // interface ignores a click in that state; an API that answered 204 for the
    // same no-op would be lying about what happened.
    harness.control().outcome = Outcome::Busy;

    const RawResponse response = harness.send("POST", "/v1/next");
    REQUIRE(response.status == 409);
    CHECK(Harness::parse(response).at("code").get<std::string>() == "busy");
}

TEST_CASE("play with nothing to play is a conflict, not a missing endpoint", "[remote]") {
    Harness harness;
    harness.control().outcome = Outcome::NotFound;
    CHECK(harness.send("POST", "/v1/play").status == 409);
}

TEST_CASE("what a host cannot do is 501", "[remote]") {
    Harness harness;
    harness.control().outcome = Outcome::Unsupported;

    const RawResponse response = harness.send("POST", "/v1/playlist/undo");
    REQUIRE(response.status == 501);
    CHECK(Harness::parse(response).at("code").get<std::string>() == "not_implemented");
}

TEST_CASE("what Cog has and this player does not is 501", "[remote]") {
    Harness harness;

    const RawResponse events = harness.send("GET", "/v1/events");
    REQUIRE(events.status == 501);
    CHECK(Harness::parse(events).at("code").get<std::string>() == "not_implemented");

    // The web remote, which needs no token in Cog and so needs none to be told
    // it is not here.
    for (const char* path : {"/", "/web/app.js"}) {
        RawRequest anonymous;
        anonymous.method = "GET";
        anonymous.path   = path;
        anonymous.host   = "localhost";
        INFO("path: " << path);
        CHECK(harness.handleRaw(anonymous).status == 501);
    }
}

TEST_CASE("a body that is not a JSON object is 400 rather than an exception",
          "[remote]") {
    Harness harness;

    for (const char* bad : {"{not json", "[1,2]", "\"text\"", "3"}) {
        INFO("body: " << bad);
        const RawResponse response = harness.send("PUT", "/v1/volume", bad);
        REQUIRE(response.status == 400);
        CHECK(Harness::parse(response).at("code").get<std::string>() == "bad_request");
    }
    // Bytes off a socket reaching the player would be the failure.
    CHECK(harness.control().countOf("setVolume") == 0);
}

TEST_CASE("a body has to say it is JSON", "[remote]") {
    Harness harness;

    RawRequest request;
    request.method        = "PUT";
    request.path          = "/v1/volume";
    request.host          = "localhost";
    request.body          = R"({"volume":40})";
    request.authorization = std::string{"Bearer "} + std::string{kToken};

    // What a form on somebody else's page can send without a preflight.
    request.contentType = "text/plain";
    CHECK(harness.handleRaw(request).status == 415);
    request.contentType.clear();
    CHECK(harness.handleRaw(request).status == 415);

    request.contentType = "Application/JSON; charset=utf-8";
    CHECK(harness.handleRaw(request).status == 200);

    // No body is no arguments, whatever it claims to be.
    request.body.clear();
    request.contentType = "text/plain";
    request.query       = "volume=30";
    CHECK(harness.handleRaw(request).status == 200);
}

TEST_CASE("volume is percent, and clamped the way Cog clamps it", "[remote]") {
    Harness harness;
    harness.control().statusValue.volume = 0.25;

    CHECK(Harness::parse(harness.send("GET", "/v1/volume")).at("volume").get<double>() ==
          25.0);

    const RawResponse set = harness.send("PUT", "/v1/volume", R"({"volume":40})");
    REQUIRE(set.status == 200);
    CHECK(Harness::parse(set).at("volume").get<double>() == 40.0);
    CHECK(harness.control().calls().back().number == 0.4);

    // Out of range is clamped, and the answer says to what.
    CHECK(Harness::parse(harness.send("PUT", "/v1/volume", R"({"volume":250})"))
              .at("volume")
              .get<double>() == 100.0);
    CHECK(harness.control().calls().back().number == 1.0);
    CHECK(Harness::parse(harness.send("PUT", "/v1/volume", R"({"volume":-5})"))
              .at("volume")
              .get<double>() == 0.0);

    // A number in a string, and a number in the query: Cog takes both.
    CHECK(harness.send("PUT", "/v1/volume", R"({"volume":"55"})").status == 200);
    CHECK(harness.send("PUT", "/v1/volume", {}, "volume=60").status == 200);
    CHECK(harness.control().calls().back().number == 0.6);

    const RawResponse missing = harness.send("PUT", "/v1/volume", "{}");
    REQUIRE(missing.status == 400);
    CHECK(Harness::parse(missing).at("field").get<std::string>() == "volume");
    CHECK(harness.send("PUT", "/v1/volume", R"({"volume":"loud"})").status == 400);
    CHECK(harness.send("PUT", "/v1/volume", R"({"volume":true})").status == 400);
}

TEST_CASE("position is seconds, and a conflict when there is nothing to seek",
          "[remote]") {
    Harness harness;

    // Nothing playing: 409 whatever was sent, as Cog answers.
    CHECK(harness.send("GET", "/v1/position").status == 409);
    CHECK(harness.send("PUT", "/v1/position", R"({"position":30})").status == 409);
    CHECK(harness.send("PUT", "/v1/position", "{}").status == 409);

    playing(harness);
    CHECK(Harness::parse(harness.send("GET", "/v1/position")).at("position").get<double>() ==
          12.5);

    const RawResponse set = harness.send("PUT", "/v1/position", R"({"position":30})");
    REQUIRE(set.status == 200);
    CHECK(Harness::parse(set).at("position").get<double>() == 30.0);
    CHECK(harness.control().calls().back().name == "seek");
    CHECK(harness.control().calls().back().number == 30.0);

    CHECK(harness.send("PUT", "/v1/position", "{}").status == 400);
    CHECK(harness.send("PUT", "/v1/position", R"({"position":-1})").status == 400);

    harness.control().statusValue.seekable = false;
    CHECK(harness.send("PUT", "/v1/position", R"({"position":30})").status == 409);
    CHECK(harness.control().countOf("seek") == 1);
}

TEST_CASE("shuffle and repeat are a mode each", "[remote]") {
    Harness harness;
    harness.control().statusValue.shuffle = "albums";
    harness.control().statusValue.repeat  = "one";

    CHECK(Harness::parse(harness.send("GET", "/v1/shuffle")).at("mode").get<std::string>() ==
          "albums");
    CHECK(Harness::parse(harness.send("GET", "/v1/repeat")).at("mode").get<std::string>() ==
          "one");

    const RawResponse shuffle = harness.send("PUT", "/v1/shuffle", R"({"mode":"all"})");
    REQUIRE(shuffle.status == 200);
    CHECK(Harness::parse(shuffle).at("mode").get<std::string>() == "all");
    CHECK(harness.control().calls().back().text == "-/all/-");

    CHECK(harness.send("PUT", "/v1/repeat", R"({"mode":"album"})").status == 200);
    CHECK(harness.control().calls().back().text == "album/-/-");

    // Each has its own words: "all" is both, "none" and "off" are not.
    CHECK(harness.send("PUT", "/v1/shuffle", R"({"mode":"none"})").status == 400);
    CHECK(harness.send("PUT", "/v1/repeat", R"({"mode":"off"})").status == 400);
    CHECK(harness.send("PUT", "/v1/repeat", "{}").status == 400);
    CHECK(harness.control().countOf("setOrder") == 2);
}

TEST_CASE("a read-only server refuses writes and still serves reads", "[remote]") {
    Harness harness(/*allowWrite=*/false);

    CHECK(harness.send("GET", "/v1/status").status == 200);

    const RawResponse response = harness.send("POST", "/v1/play");
    REQUIRE(response.status == 403);
    CHECK(Harness::parse(response).at("code").get<std::string>() == "read_only");
    // Refused before the player was asked.
    CHECK(harness.control().countOf("play") == 0);
}

TEST_CASE("every response carries the sniffing and caching headers", "[remote]") {
    Harness harness;

    for (const RawResponse& response :
         {harness.send("GET", "/v1/status"), harness.send("POST", "/v1/play"),
          harness.send("GET", "/v1/nope")}) {
        CHECK(Harness::header(response, "X-Content-Type-Options") == "nosniff");
        CHECK(Harness::header(response, "Cache-Control") == "no-store");
        // No CORS at all: a page on another origin has nothing to preflight past.
        CHECK(Harness::header(response, "Access-Control-Allow-Origin").empty());
    }
}

// --- playlists ------------------------------------------------------------------

namespace {

std::vector<TrackSummary> threeTracks() {
    std::vector<TrackSummary> tracks(3);
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        tracks[i].id    = 10 + i;
        tracks[i].index = i;
        tracks[i].title = "Track " + std::to_string(i);
    }
    return tracks;
}

}  // namespace

TEST_CASE("the playlists are listed, and one can be shown", "[remote]") {
    Harness harness;
    harness.control().playlistList = {{"1", "Playlist", 12, true, false},
                                      {"4", "Jazz", 3, false, true}};

    const nlohmann::json body = Harness::parse(harness.send("GET", "/v1/playlists"));
    REQUIRE(body.at("playlists").size() == 2);
    CHECK(body.at("playlists")[1].at("id").get<std::string>() == "4");
    CHECK(body.at("playlists")[1].at("name").get<std::string>() == "Jazz");
    CHECK(body.at("playlists")[1].at("count").get<int>() == 3);
    CHECK_FALSE(body.at("playlists")[1].at("shown").get<bool>());
    CHECK(body.at("playlists")[1].at("playing").get<bool>());

    CHECK(harness.send("POST", "/v1/playlists/4/show").status == 204);
    CHECK(harness.control().calls().back().text == "4");

    const RawResponse missing = harness.send("POST", "/v1/playlists/9/show");
    REQUIRE(missing.status == 404);
    CHECK(Harness::parse(missing).at("error").get<std::string>() ==
          "No playlist with ID 9.");
}

TEST_CASE("the shown playlist is paged, and says how many matched", "[remote]") {
    Harness harness;
    harness.control().trackList = threeTracks();

    const nlohmann::json body =
        Harness::parse(harness.send("GET", "/v1/playlist", {}, "offset=1&limit=1"));

    CHECK(body.at("total").get<int>() == 3);
    CHECK(body.at("offset").get<int>() == 1);
    CHECK(body.at("count").get<int>() == 1);
    // More to come, and where it starts.
    CHECK(body.at("next_offset").get<int>() == 2);
    REQUIRE(body.at("entries").size() == 1);
    CHECK(body.at("entries")[0].at("index").get<int>() == 1);
    CHECK(body.at("entries")[0].at("title").get<std::string>() == "Track 1");
    // The id the routes this player adds take.
    CHECK(body.at("entries")[0].at("id").get<int>() == 11);

    // The last page has no next.
    CHECK_FALSE(Harness::parse(harness.send("GET", "/v1/playlist", {}, "offset=2"))
                    .contains("next_offset"));
}

TEST_CASE("the playlist says where the playing track is", "[remote]") {
    Harness harness;
    harness.control().trackList       = threeTracks();
    harness.control().currentRowValue = 2;

    // Counted over the whole result and present on a page that does not hold
    // the track, which is the case `current` on an entry cannot answer.
    const nlohmann::json body =
        Harness::parse(harness.send("GET", "/v1/playlist", {}, "limit=1"));
    CHECK(body.at("current_offset").get<int>() == 2);

    harness.control().currentRowValue.reset();
    CHECK_FALSE(Harness::parse(harness.send("GET", "/v1/playlist")).contains("current_offset"));
}

TEST_CASE("the page size is Cog's default, and capped", "[remote]") {
    Harness harness;
    harness.control().trackList.resize(1500);

    CHECK(Harness::parse(harness.send("GET", "/v1/playlist")).at("count").get<int>() == 200);
    // A client asking for everything on a hundred-thousand-row playlist would
    // hold the interface thread for the whole serialisation.
    CHECK(Harness::parse(harness.send("GET", "/v1/playlist", {}, "limit=100000"))
              .at("count")
              .get<int>() == 1000);
}

TEST_CASE("a page that is not numbers is 400", "[remote]") {
    Harness harness;
    CHECK(harness.send("GET", "/v1/playlist", {}, "offset=abc").status == 400);
    CHECK(harness.send("GET", "/v1/playlist", {}, "limit=-1").status == 400);
}

TEST_CASE("the filter is percent-decoded and passed through", "[remote]") {
    Harness harness;

    REQUIRE(harness.send("GET", "/v1/playlist", {}, "query=Miles%20Davis").status == 200);
    CHECK(harness.control().calls().back().text == "Miles Davis");

    // A plus is a space in a query string, and a client that built its URL with
    // a form encoder sends one.
    REQUIRE(harness.send("GET", "/v1/playlist", {}, "query=Miles+Davis").status == 200);
    CHECK(harness.control().calls().back().text == "Miles Davis");
}

TEST_CASE("another playlist's entries are listed by its id", "[remote]") {
    Harness harness;
    harness.control().playlistList = {{"4", "Jazz", 3, false, false}};
    harness.control().trackList    = threeTracks();

    const nlohmann::json body =
        Harness::parse(harness.send("GET", "/v1/playlists/4/entries", {}, "query=x"));
    CHECK(body.at("total").get<int>() == 3);
    CHECK(harness.control().calls().back().text == "4:x");

    CHECK(harness.send("GET", "/v1/playlists/9/entries").status == 404);
}

TEST_CASE("adding entries answers 202 and how many were taken", "[remote]") {
    Harness harness;

    const RawResponse response = harness.send(
        "POST", "/v1/playlist/entries", R"({"urls":["file:///a.flac","file:///b.flac"]})");

    REQUIRE(response.status == 202);
    const nlohmann::json body = Harness::parse(response);
    CHECK(body.at("added").get<int>() == 2);
    // This player's way to follow the scan, beside Cog's count.
    CHECK(body.at("job_id").get<std::string>() == "job-1");
    CHECK(Harness::header(response, "Location") == "/v1/jobs/job-1");
    // At the end, which is what Cog does.
    CHECK(harness.control().calls().back().number == -1.0);

    REQUIRE(harness.send("POST", "/v1/playlist/entries",
                         R"({"urls":["file:///a.flac"],"at":0})").status == 202);
    CHECK(harness.control().calls().back().number == 0.0);
}

TEST_CASE("adding nothing is a client error", "[remote]") {
    Harness harness;
    CHECK(harness.send("POST", "/v1/playlist/entries", R"({"urls":[]})").status == 400);
    CHECK(harness.send("POST", "/v1/playlist/entries", "{}").status == 400);
    CHECK(harness.send("POST", "/v1/playlist/entries", R"({"urls":[1]})").status == 400);
    CHECK(harness.send("POST", "/v1/playlist/entries", R"({"urls":"a"})").status == 400);
    CHECK(harness.control().countOf("addUrls") == 0);
}

TEST_CASE("a host that cannot scan says so rather than pretending", "[remote]") {
    Harness harness;
    harness.control().jobId.clear();

    CHECK(harness.send("POST", "/v1/playlist/entries",
                       R"({"urls":["file:///a.flac"]})").status == 501);
}

TEST_CASE("an entry is acted on by its row, in one hop", "[remote]") {
    Harness harness;
    harness.control().trackList = threeTracks();

    CHECK(harness.send("POST", "/v1/playlist/entries/1/play").status == 204);
    REQUIRE(harness.control().calls().back().name == "play");
    // The row was resolved to the track that held it.
    CHECK(harness.control().calls().back().ids == std::vector<TrackId>{11});

    CHECK(harness.send("DELETE", "/v1/playlist/entries/2").status == 204);
    CHECK(harness.control().calls().back().name == "removeTracks");
    CHECK(harness.control().calls().back().ids == std::vector<TrackId>{12});

    const RawResponse missing = harness.send("POST", "/v1/playlist/entries/3/play");
    REQUIRE(missing.status == 404);
    CHECK(Harness::parse(missing).at("error").get<std::string>() ==
          "No playlist entry at index 3.");
    CHECK(harness.send("DELETE", "/v1/playlist/entries/-1").status == 404);
    CHECK(harness.send("DELETE", "/v1/playlist/entries/two").status == 400);
}

TEST_CASE("queueing an entry toggles it and says which way", "[remote]") {
    Harness harness;
    harness.control().trackList   = threeTracks();
    harness.control().trackDetail = someTrack();

    const RawResponse on = harness.send("POST", "/v1/playlist/entries/0/queue");
    REQUIRE(on.status == 200);
    CHECK(Harness::parse(on).at("index").get<int>() == 0);
    CHECK(Harness::parse(on).at("queued").get<bool>());
    CHECK(harness.control().calls().back().number == 1.0);

    harness.control().trackDetail->summary.queued = true;
    CHECK_FALSE(Harness::parse(harness.send("POST", "/v1/playlist/entries/0/queue"))
                    .at("queued")
                    .get<bool>());

    CHECK(harness.send("POST", "/v1/playlist/entries/7/queue").status == 404);
}

TEST_CASE("an entry is rated and described by its row", "[remote]") {
    Harness harness;
    harness.control().trackList   = threeTracks();
    harness.control().trackDetail = someTrack();

    const RawResponse rated =
        harness.send("PUT", "/v1/playlist/entries/1/rating", R"({"rating":5})");
    REQUIRE(rated.status == 200);
    CHECK(Harness::parse(rated).at("index").get<int>() == 1);
    CHECK(Harness::parse(rated).at("rating").get<int>() == 5);
    CHECK(harness.control().calls().back().ids == std::vector<TrackId>{11});

    CHECK(harness.send("PUT", "/v1/playlist/entries/1/rating", "{}").status == 400);
    CHECK(harness.send("PUT", "/v1/playlist/entries/9/rating", R"({"rating":5})").status ==
          404);

    const nlohmann::json info =
        Harness::parse(harness.send("GET", "/v1/playlist/entries/1/info"));
    CHECK(info.at("title").get<std::string>() == "Blue in Green");
    CHECK(harness.send("GET", "/v1/playlist/entries/9/info").status == 404);
}

// --- this player's own: by track id --------------------------------------------

TEST_CASE("one track is served by id, and a missing one is 404", "[remote]") {
    Harness harness;
    harness.control().trackDetail = someTrack();

    const nlohmann::json body = Harness::parse(harness.send("GET", "/v1/tracks/7"));
    CHECK(body.at("id").get<int>() == 7);
    CHECK(body.at("title").get<std::string>() == "Blue in Green");

    harness.control().trackDetail.reset();
    CHECK(harness.send("GET", "/v1/tracks/7").status == 404);
    CHECK(harness.send("GET", "/v1/tracks/seven").status == 400);
}

TEST_CASE("a track's artwork is served by id with a sniffed type, or 404", "[remote]") {
    Harness harness;
    CHECK(harness.send("GET", "/v1/tracks/7/artwork").status == 404);

    harness.control().artworkValue = std::make_shared<const std::vector<std::byte>>(
        std::vector<std::byte>{std::byte{0x89}, std::byte{'P'}, std::byte{'N'},
                               std::byte{'G'}});
    const RawResponse response = harness.send("GET", "/v1/tracks/7/artwork");
    REQUIRE(response.status == 200);
    CHECK(response.contentType == "image/png");
}

TEST_CASE("removing tracks by id needs a non-empty id list", "[remote]") {
    Harness harness;

    CHECK(harness.send("DELETE", "/v1/playlist/entries", R"({"ids":[1,2]})").status == 204);
    CHECK(harness.control().calls().back().ids == std::vector<TrackId>{1, 2});

    CHECK(harness.send("DELETE", "/v1/playlist/entries", R"({"ids":[]})").status == 400);
    CHECK(harness.send("DELETE", "/v1/playlist/entries", "{}").status == 400);
    CHECK(harness.send("DELETE", "/v1/playlist/entries", R"({"ids":["a"]})").status == 400);
    CHECK(harness.control().countOf("removeTracks") == 1);
}

TEST_CASE("clearing the playlist is its own route", "[remote]") {
    Harness harness;
    CHECK(harness.send("DELETE", "/v1/playlist").status == 204);
    CHECK(harness.control().countOf("clearPlaylist") == 1);
}

TEST_CASE("moving before null means the end", "[remote]") {
    Harness harness;

    REQUIRE(harness.send("POST", "/v1/playlist/move",
                         R"({"ids":[3],"before":9})").status == 204);
    CHECK(harness.control().calls().back().number == 9.0);

    REQUIRE(harness.send("POST", "/v1/playlist/move",
                         R"({"ids":[3],"before":null})").status == 204);
    // kInvalidTrackId, which is what a drop below the last row is.
    CHECK(harness.control().calls().back().number == 0.0);

    REQUIRE(harness.send("POST", "/v1/playlist/move", R"({"ids":[3]})").status == 204);
    CHECK(harness.control().calls().back().number == 0.0);

    CHECK(harness.send("POST", "/v1/playlist/move",
                       R"({"ids":[3],"before":"top"})").status == 400);
}

TEST_CASE("queueing by id defaults to queueing", "[remote]") {
    Harness harness;

    REQUIRE(harness.send("POST", "/v1/playlist/queue", R"({"ids":[4]})").status == 204);
    CHECK(harness.control().calls().back().number == 1.0);

    REQUIRE(harness.send("POST", "/v1/playlist/queue",
                         R"({"ids":[4],"queued":false})").status == 204);
    CHECK(harness.control().calls().back().number == 0.0);

    CHECK(harness.send("DELETE", "/v1/playlist/queue").status == 204);
    CHECK(harness.control().countOf("clearQueue") == 1);
    CHECK(harness.send("POST", "/v1/playlist/randomize").status == 204);
    CHECK(harness.control().countOf("randomize") == 1);
}

TEST_CASE("patching a track takes one flag at a time or several", "[remote]") {
    Harness harness;
    harness.control().trackDetail = someTrack();

    CHECK(harness.send("PATCH", "/v1/tracks/7", R"({"stop_after":true})").status == 200);
    CHECK(harness.control().countOf("setStopAfter") == 1);

    CHECK(harness.send("PATCH", "/v1/tracks/7",
                       R"({"rating":4,"play_count":0})").status == 200);
    CHECK(harness.control().countOf("setRating") == 1);
    CHECK(harness.control().countOf("resetPlayCount") == 1);

    // Inventing listening history is not what this is for.
    CHECK(harness.send("PATCH", "/v1/tracks/7", R"({"play_count":40})").status == 400);
    CHECK(harness.send("PATCH", "/v1/tracks/7", R"({"rating":9})").status == 400);
    CHECK(harness.send("PATCH", "/v1/tracks/7", "{}").status == 400);
}

TEST_CASE("a job is reported, and an unknown one is 404", "[remote]") {
    Harness harness;

    JobStatus job;
    job.id    = "job-1";
    job.state = "running";
    job.done  = 41;
    job.total = 900;
    harness.control().jobValue = job;

    const nlohmann::json body = Harness::parse(harness.send("GET", "/v1/jobs/job-1"));
    CHECK(body.at("state").get<std::string>() == "running");
    CHECK(body.at("progress").at("done").get<int>() == 41);
    CHECK(body.at("error").is_null());

    harness.control().jobValue.reset();
    CHECK(harness.send("GET", "/v1/jobs/nope").status == 404);
}

TEST_CASE("undo and redo are reachable from the API", "[remote]") {
    Harness harness;
    // The same stack the Edit menu drives -- which is the point of routing edits
    // through PlaylistCommands rather than mutating the playlist directly.
    CHECK(harness.send("POST", "/v1/playlist/undo").status == 204);
    CHECK(harness.send("POST", "/v1/playlist/redo").status == 204);
    CHECK(harness.control().countOf("undo") == 1);
    CHECK(harness.control().countOf("redo") == 1);
}

// --- settings and DSP -------------------------------------------------------

TEST_CASE("settings are listed with their timing", "[remote]") {
    Harness harness;

    SettingInfo eq;
    eq.key         = "eq1kHz";
    eq.type        = "double";
    eq.value       = "0";
    eq.appliesFrom = "immediately";

    SettingInfo gain;
    gain.key         = "volumeScaling";
    gain.type        = "std::string";
    gain.value       = "albumGainWithPeak";
    gain.appliesFrom = "nextTrack";

    harness.control().settingList = {eq, gain};

    const nlohmann::json body = Harness::parse(harness.send("GET", "/v1/settings"));
    REQUIRE(body.at("items").size() == 2);
    // The pair that must not be reported alike: an equaliser band moves what is
    // playing and a ReplayGain mode cannot.
    CHECK(body.at("items")[0].at("applies_from").get<std::string>() == "immediately");
    CHECK(body.at("items")[1].at("applies_from").get<std::string>() == "nextTrack");
}

TEST_CASE("one setting is served, and an unknown key is 404", "[remote]") {
    Harness harness;

    SettingInfo info;
    info.key   = "enableFading";
    info.value = "true";
    harness.control().settingValue = info;

    CHECK(Harness::parse(harness.send("GET", "/v1/settings/enableFading"))
              .at("value")
              .get<std::string>() == "true");

    harness.control().settingValue.reset();
    CHECK(harness.send("GET", "/v1/settings/nosuchkey").status == 404);
}

TEST_CASE("a setting is written as text whatever its type", "[remote]") {
    Harness harness;
    harness.control().settingWrite = {Outcome::Ok, "immediately", {}};

    const RawResponse response =
        harness.send("PUT", "/v1/settings/enableFading", R"({"value":"true"})");
    REQUIRE(response.status == 200);
    CHECK(Harness::parse(response).at("applies_from").get<std::string>() == "immediately");

    // A JSON boolean for a bool setting would make the wire shape depend on a
    // type the client has to look up first.
    CHECK(harness.send("PUT", "/v1/settings/enableFading",
                       R"({"value":true})").status == 400);
    CHECK(harness.send("PUT", "/v1/settings/enableFading", "{}").status == 400);
}

TEST_CASE("session state is readable and not writable", "[remote]") {
    Harness harness;
    harness.control().settingWrite = {Outcome::ReadOnly, {},
                                      "That is session state."};

    const RawResponse response =
        harness.send("PUT", "/v1/settings/lastPlaybackStatus", R"({"value":"2"})");

    REQUIRE(response.status == 403);
    const nlohmann::json body = Harness::parse(response);
    CHECK(body.at("code").get<std::string>() == "read_only");
    // The reason the player gave, rather than the generic one.
    CHECK(body.at("error").get<std::string>() == "That is session state.");
}

TEST_CASE("a batch of settings is one hop and reports per key", "[remote]") {
    Harness harness;
    harness.control().settingWrite = {Outcome::Ok, "immediately", {}};

    const RawResponse response = harness.send(
        "PATCH", "/v1/settings", R"({"enableFading":"true","eqPreamp":"-3"})");

    REQUIRE(response.status == 200);
    CHECK(Harness::parse(response).at("results").size() == 2);
    CHECK(harness.control().countOf("setSetting") == 2);
}

TEST_CASE("a batch where one key was refused is 207, not 200 or 400", "[remote]") {
    Harness harness;
    harness.control().settingWrite = {Outcome::ReadOnly, {}, "no"};

    const RawResponse response =
        harness.send("PATCH", "/v1/settings", R"({"miniMode":"1"})");

    // Neither a success nor a failure: some keys took and some did not, and
    // flattening that either way loses which.
    CHECK(response.status == 207);
}

TEST_CASE("a batch with a non-string value names the key", "[remote]") {
    Harness harness;
    const RawResponse response =
        harness.send("PATCH", "/v1/settings", R"({"eqPreamp":-3})");
    REQUIRE(response.status == 400);
    CHECK(Harness::parse(response).at("field").get<std::string>() == "eqPreamp");
}

TEST_CASE("the equaliser reports its bands and says it applies at once", "[remote]") {
    Harness harness;
    harness.control().equalizerState.enabled = true;
    harness.control().equalizerState.preamp  = -3.0;
    harness.control().equalizerState.bands   = {{32.0, -1.5}, {64.0, 0.5}};

    const nlohmann::json body =
        Harness::parse(harness.send("GET", "/v1/dsp/equalizer"));

    CHECK(body.at("enabled").get<bool>());
    CHECK(body.at("preamp").get<double>() == -3.0);
    REQUIRE(body.at("bands").size() == 2);
    CHECK(body.at("bands")[0].at("hz").get<double>() == 32.0);
    CHECK(body.at("applies_from").get<std::string>() == "immediately");
}

TEST_CASE("the equaliser takes any of its three, and needs one", "[remote]") {
    Harness harness;

    CHECK(harness.send("PUT", "/v1/dsp/equalizer", R"({"enabled":true})").status == 200);
    CHECK(harness.send("PUT", "/v1/dsp/equalizer", R"({"preamp":-3})").status == 200);
    // 31.5, not 32. The bands are a fixed table and this is the first one that
    // is not a round number, so it is the one a client is most likely to guess
    // wrong.
    CHECK(harness.send("PUT", "/v1/dsp/equalizer",
                       R"({"bands":[{"hz":31.5,"gain":-1.5}]})").status == 200);

    CHECK(harness.send("PUT", "/v1/dsp/equalizer", "{}").status == 400);
    CHECK(harness.send("PUT", "/v1/dsp/equalizer", R"({"bands":"loud"})").status == 400);
    // A band missing half of itself is not a band.
    CHECK(harness.send("PUT", "/v1/dsp/equalizer",
                       R"({"bands":[{"hz":31.5}]})").status == 400);
}

TEST_CASE("a frequency that is not a band says so, and says where to look",
          "[remote]") {
    Harness harness;

    // 32 is the plausible guess for the band that is actually at 31.5. Answering
    // "the player refused that value" and stopping there leaves a client author
    // with nothing to go on, so the route checks the frequency itself and names
    // it.
    const RawResponse response = harness.send(
        "PUT", "/v1/dsp/equalizer", R"({"bands":[{"hz":32,"gain":6}]})");

    REQUIRE(response.status == 400);
    const nlohmann::json body = Harness::parse(response);
    CHECK(body.at("code").get<std::string>() == "unknown_band");
    CHECK(body.at("field").get<std::string>() == "bands");
    CHECK(body.at("error").get<std::string>().find("32") !=
          std::string::npos);

    // Refused before it reached the player, so a request naming one good band
    // and one bad one leaves the curve alone rather than half-applied.
    CHECK(harness.control().countOf("setEqualizer") == 0);
}

TEST_CASE("presets are listed and applied", "[remote]") {
    Harness harness;
    harness.control().presetList = {"Flat", "Rock"};

    CHECK(Harness::parse(harness.send("GET", "/v1/dsp/equalizer/presets"))
              .at("items")
              .size() == 2);

    CHECK(harness.send("POST", "/v1/dsp/equalizer/preset",
                       R"({"name":"Rock"})").status == 200);
    CHECK(harness.send("POST", "/v1/dsp/equalizer/preset", R"({"name":""})").status == 400);

    harness.control().outcome = Outcome::NotFound;
    CHECK(harness.send("POST", "/v1/dsp/equalizer/preset",
                       R"({"name":"Nope"})").status == 404);
}

// --- the docs assets --------------------------------------------------------

TEST_CASE("the reference page and its document need no token", "[remote]") {
    Harness harness;

    // Forced rather than chosen for the page: a browser cannot put an
    // Authorization header on a top-level navigation, so a token-gated reference
    // is a page nobody can open. The page and everything it loads, or the
    // browser gets a page it cannot run. The document is open because Cog's is.
    for (const char* path :
         {"/v1/docs", "/v1/docs/scalar.js", "/v1/docs/api-docs.js", "/v1/openapi.yaml",
          "/v1/openapi.json"}) {
        RawRequest anonymous;
        anonymous.method = "GET";
        anonymous.path   = path;
        anonymous.host   = "127.0.0.1:7799";
        INFO("path: " << path);
        CHECK(harness.handleRaw(anonymous).status == 200);
    }

    // What it describes is still behind the token.
    RawRequest status;
    status.method = "GET";
    status.path   = "/v1/status";
    status.host   = "127.0.0.1:7799";
    CHECK(harness.handleRaw(status).status == 401);
}

TEST_CASE("the document is the same under both of its names", "[remote]") {
    Harness harness;

    const RawResponse yaml = harness.send("GET", "/v1/openapi.yaml");
    const RawResponse json = harness.send("GET", "/v1/openapi.json");
    REQUIRE(yaml.status == 200);
    // JSON, which is also YAML: one generated document, not two to keep in step.
    CHECK(yaml.body == json.body);
    CHECK(yaml.contentType.find("yaml") != std::string::npos);
    CHECK(Harness::parse(yaml).at("openapi").get<std::string>().starts_with("3.1"));
}

TEST_CASE("the docs assets are gzipped only for a client that said so",
          "[remote]") {
    Harness harness;

    const RawResponse compressed =
        harness.sendAccepting("/v1/docs/scalar.js", "gzip, deflate");
    CHECK(compressed.status == 200);
    CHECK(Harness::header(compressed, "Content-Encoding") == "gzip");

    // No Accept-Encoding at all. Sending gzip anyway is a body the client cannot
    // read -- cpp-httplib's own client, built without zlib, fails such a
    // response outright -- so it is expanded instead.
    const RawResponse plain = harness.sendAccepting("/v1/docs/scalar.js", "");
    CHECK(plain.status == 200);
    CHECK(Harness::header(plain, "Content-Encoding").empty());
    CHECK(plain.body.size() > compressed.body.size());
    // Really the script, not merely bigger.
    CHECK(plain.body.find("createApiReference") != std::string::npos);
}

TEST_CASE("the docs page carries a policy that pins it to this server",
          "[remote]") {
    Harness           harness;
    const RawResponse response = harness.sendAccepting("/v1/docs", "gzip");

    const std::string policy = Harness::header(response, "Content-Security-Policy");
    CHECK(policy.find("default-src 'none'") != std::string::npos);
    CHECK(policy.find("connect-src 'self'") != std::string::npos);
    // What limits the damage if the vendored bundle were ever compromised: it
    // can reach nothing but this server.
    CHECK(policy.find("form-action 'none'") != std::string::npos);
    CHECK(policy.find("frame-ancestors 'none'") != std::string::npos);
    CHECK(Harness::header(response, "Referrer-Policy") == "no-referrer");
}

#endif  // XPCOG_HAS_REST
